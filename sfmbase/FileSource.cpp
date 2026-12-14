// airspyhf-fmradion
// Software decoder for FM broadcast radio with Airspy HF
//
// Copyright (C) 2015 Edouard Griffiths, F4EXB
// Copyright (C) 2019 Takehiro Sekine
// Copyright (C) 2019-2026 Kenji Rikitake, JJ1BDX
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <fmt/format.h>
#include <iterator>
#include <memory>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "ConfigParser.h"
#include "FileSource.h"
#include "IfResampler.h"
#include "StderrLog.h"
#include "Utility.h"

std::atomic<FileSource *> FileSource::m_this{nullptr};

namespace {

// Return true if the regular file open on fd begins with a signature of a
// container that FileSource accepts: RIFF/RIFX "WAVE" (WAV, WAVEX) or Wave64.
// Without this check, libsndfile runs the header parser of every format it
// knows (IRCAM, AU, MAT4, Ogg, FLAC, ...) on the input. pread() does not move
// the file offset.
bool has_wav_signature(int fd) {
  unsigned char head[16] = {};
  const ssize_t n = ::pread(fd, head, sizeof(head), 0);
  if (n < 12) {
    return false;
  }
  if ((std::memcmp(head, "RIFF", 4) == 0) ||
      (std::memcmp(head, "RIFX", 4) == 0)) {
    return std::memcmp(head + 8, "WAVE", 4) == 0;
  }
  // Wave64: GUID 66666972-912E-11CF-A5D6-28DB04C10000 (little endian).
  static const unsigned char w64_guid[16] = {0x72, 0x69, 0x66, 0x66, 0x2e, 0x91,
                                             0xcf, 0x11, 0xa5, 0xd6, 0x28, 0xdb,
                                             0x04, 0xc1, 0x00, 0x00};
  return (n == static_cast<ssize_t>(sizeof(head))) &&
         (std::memcmp(head, w64_guid, 16) == 0);
}

// Read exactly len bytes at offset off, which must lie within size bytes.
bool read_at(int fd, std::uint64_t off, void *dst, std::size_t len,
             std::uint64_t size) {
  if (off > size || len > size - off) {
    return false;
  }
  unsigned char *p = static_cast<unsigned char *>(dst);
  while (len > 0) {
    const ssize_t n = ::pread(fd, p, len, static_cast<off_t>(off));
    if (n <= 0) {
      return false;
    }
    p += n;
    off += static_cast<std::uint64_t>(n);
    len -= static_cast<std::size_t>(n);
  }
  return true;
}

std::uint32_t get_u16(const unsigned char *p, bool big_endian) {
  return big_endian ? (static_cast<std::uint32_t>(p[0]) << 8) | p[1]
                    : (static_cast<std::uint32_t>(p[1]) << 8) | p[0];
}

std::uint64_t get_uint(const unsigned char *p, int bytes, bool big_endian) {
  std::uint64_t v = 0;
  for (int i = 0; i < bytes; ++i) {
    const unsigned char b = p[big_endian ? i : bytes - 1 - i];
    v = (v << 8) | b;
  }
  return v;
}

constexpr std::uint32_t wave_format_pcm = 0x0001;
constexpr std::uint32_t wave_format_ieee_float = 0x0003;
constexpr std::uint32_t wave_format_extensible = 0xFFFE;

// Return true if all 4 bytes of a RIFF chunk ID are printable ASCII
// (0x20-0x7E). libsndfile treats a chunk with another ID in a special way
// (it steps back 3 bytes and parses again from there), see below.
bool is_printable_id(const unsigned char *id) {
  for (int i = 0; i < 4; ++i) {
    if (id[i] < 0x20 || id[i] > 0x7e) {
      return false;
    }
  }
  return true;
}

// Hash that libsndfile 1.2.2 (w64.c, MAKE_HASH16 and the 'h' format of
// psf_binheader_readf) computes from the 16-byte GUID of a Wave64 chunk and
// compares instead of the GUID. It is a weak hash (XOR of each byte shifted
// by its index), so different GUIDs have the same hash.
std::uint32_t w64_guid_hash(const unsigned char *guid) {
  std::uint32_t h = 0;
  for (int i = 0; i < 16; ++i) {
    h ^= static_cast<std::uint32_t>(guid[i]) << i;
  }
  return h;
}

constexpr int max_chunks = 256;

// Maximum number of sub-chunks of one LIST chunk that is examined.
constexpr int max_sub_chunks = 65536;

// Chunks larger than this are rejected: libsndfile passes the size of a chunk
// to skip through an int, so a larger size is a jump backward.
constexpr std::uint64_t max_skipped_chunk_size = 0x7fffffff;

// A RIFF chunk before the fmt chunk is skipped by size by libsndfile, except
// for the chunks it parses (wav.c, wav_read_header). Return true for IDs that
// libsndfile parses and that this check cannot follow: some of them end at a
// position other than the end of the chunk, or stop the parser.
bool is_parsed_riff_chunk_id(const unsigned char *id) {
  static const char *const parsed[] = {"RIFF", "RIFX", "data", "PEAK", "cue ",
                                       "smpl", "acid", "INFO", "cart"};
  return std::any_of(std::begin(parsed), std::end(parsed), [id](const char *s) {
    return std::memcmp(id, s, 4) == 0;
  });
}

// Return true if the body of a RIFF LIST chunk is a plain INFO list that
// libsndfile (wavlike_subchunk_parse) consumes up to exactly the end of the
// chunk: the form type "INFO", then sub-chunks (ID, size, data padded to
// even) that fill the body exactly. The IDs that libsndfile handles in
// another way (nested lists, 'data', labels, notes, EXIF) are not accepted.
// An empty list (only "INFO") is accepted. A size that is not accepted
// here would make libsndfile read past the end of the chunk or step back.
bool is_plain_info_list(int fd, std::uint64_t body, std::uint64_t len,
                        std::uint64_t size, bool big_endian) {
  unsigned char form[4];
  if (len < 4 || !read_at(fd, body, form, sizeof(form), size) ||
      std::memcmp(form, "INFO", 4) != 0) {
    return false;
  }
  static const char *const special[] = {"adtl", "INFO", "exif", "data",
                                        "labl", "DISP", "ltxt", "note"};
  std::uint64_t off = 4;
  for (int i = 0; off < len; ++i) {
    unsigned char sub[8];
    if (i >= max_sub_chunks || len - off < sizeof(sub) ||
        !read_at(fd, body + off, sub, sizeof(sub), size) ||
        !is_printable_id(sub) ||
        std::any_of(
            std::begin(special), std::end(special),
            [&sub](const char *s) { return std::memcmp(sub, s, 4) == 0; })) {
      return false;
    }
    const std::uint64_t sub_len = get_uint(sub + 4, 4, big_endian);
    const std::uint64_t padded = sub_len + (sub_len & 1);
    if (padded > len - off - sizeof(sub)) {
      return false;
    }
    off += sizeof(sub) + padded;
  }
  return true;
}

// Check the fmt chunk whose body starts at offset body and has len bytes.
// Return an empty string if the format tag is PCM, IEEE float, or
// WAVE_FORMAT_EXTENSIBLE with a PCM or float subformat. libsndfile reads
// the tag at the same offset (wavlike_read_fmt_chunk).
std::string check_fmt_chunk(int fd, std::uint64_t body, std::uint64_t len,
                            std::uint64_t size, bool big_endian) {
  if (len < 16) {
    return "the fmt chunk is too short";
  }
  unsigned char fmt[40] = {};
  const std::size_t n =
      static_cast<std::size_t>(std::min<std::uint64_t>(len, sizeof(fmt)));
  if (!read_at(fd, body, fmt, n, size)) {
    return "the fmt chunk is truncated";
  }
  const std::uint32_t tag = get_u16(fmt, big_endian);
  if (tag == wave_format_extensible) {
    // fmt: 16 bytes, cbSize (2), valid bits (2), channel mask (4), then
    // the 16-byte subformat GUID, whose first 4 bytes are the tag.
    if (len < 40) {
      return "the extensible fmt chunk is too short";
    }
    const std::uint64_t sub = get_uint(fmt + 24, 4, big_endian);
    if (sub != wave_format_pcm && sub != wave_format_ieee_float) {
      return fmt::format("the extensible subformat 0x{:x} is not PCM or "
                         "IEEE float",
                         sub);
    }
    return std::string();
  }
  if (tag != wave_format_pcm && tag != wave_format_ieee_float) {
    return fmt::format("the format tag 0x{:04x} is not PCM or IEEE float", tag);
  }
  return std::string();
}

// Return true if the 4-byte ID is one of the NUL-free strings in list.
template <std::size_t N>
bool is_one_of(const unsigned char *id, const char *const (&list)[N]) {
  return std::any_of(std::begin(list), std::end(list), [id](const char *s) {
    return std::memcmp(id, s, 4) == 0;
  });
}

// Chunks that libsndfile 1.2.2 (wav.c, wav_read_header) skips by size after
// the fmt chunk. PEAK is included: libsndfile either reads exactly the chunk
// or fails to open the file.
constexpr const char *const skipped_chunk_ids[] = {
    "iXML", "strc", "afsp", "clm ", "elmo", "levl", "plst", "minf",
    "elm1", "regn", "ovwf", "inst", "AFAn", "umid", "SyLp", "Cr8r",
    "JUNK", "_PMX", "DISP", "MEXT", "FLLR", "PAD ", "PEAK"};

// Sub-chunk IDs of a LIST chunk that libsndfile reads into a 2048 byte
// buffer (wavlike.c, wavlike_subchunk_parse).
constexpr const char *const info_text_ids[] = {
    "ISFT", "ICOP", "IARL", "IART", "ICMT", "ICRD", "IENG",
    "IGNR", "INAM", "IPRD", "ISBJ", "ISRC", "IAUT", "ITRK"};

constexpr std::uint32_t info_buffer_size = 2048;

// Read the 32-bit size field at offset off.
bool read_size_at(int fd, std::uint64_t off, std::uint64_t size,
                  bool big_endian, std::uint32_t &value) {
  unsigned char b[4];
  if (!read_at(fd, off, b, sizeof(b), size)) {
    return false;
  }
  value = static_cast<std::uint32_t>(get_uint(b, 4, big_endian));
  return true;
}

// Simulate wavlike_subchunk_parse() of libsndfile 1.2.2 for the LIST (or
// INFO) chunk whose body starts at offset body and has the size csize in its
// header. libsndfile keeps two positions: the one where it reads next (l) and
// the file position (f), which is ahead of l after a step back. Return an
// empty string and set l and f to the positions after the parse, or return the
// reason for the rejection.
//
// The sub-chunk loop of libsndfile calculates in 32 bits. A size of
// 2^32 - k in a sub-chunk that has no special treatment passes its test
// (bytesread + size > length) after the wrap around, and its skip is a step
// back by k bytes, which can end up in an endless loop. This simulation
// rejects such a sub-chunk and any other one that is larger than the rest of
// the LIST chunk, with the sum calculated in 64 bits.
std::string check_list_chunk_after_fmt(int fd, std::uint64_t body,
                                       std::uint32_t csize, std::uint64_t size,
                                       bool big_endian, std::uint64_t &l,
                                       std::uint64_t &f) {
  static const char *const reason_truncated =
      "a LIST chunk after the fmt chunk has a truncated sub-chunk header";
  if (csize <= 8) {
    // A short chunk (a broken file written by PEAK): libsndfile reads 4
    // bytes and steps to the end of the chunk by size.
    if (body + 4 > size) {
      return reason_truncated;
    }
    l = body + csize;
    f = std::max(f, std::max(l, body + 4));
    return std::string();
  }
  // The length is clamped to the end of the file.
  std::uint64_t len = csize;
  if (body + len > size) {
    len = size - body;
  }
  if (len > max_skipped_chunk_size) {
    return "a LIST chunk after the fmt chunk is too large";
  }
  std::uint64_t bytesread = 0;
  for (int i = 0; bytesread < len; ++i) {
    unsigned char id[4];
    if (i >= max_sub_chunks) {
      return "a LIST chunk after the fmt chunk has too many sub-chunks";
    }
    if (!read_at(fd, body + bytesread, id, sizeof(id), size)) {
      return reason_truncated;
    }
    bytesread += 4;
    const std::string_view name(reinterpret_cast<const char *>(id), 4);
    if (name == "adtl" || name == "INFO") {
      continue; // no size field
    }
    if (name == "exif") {
      return "a LIST chunk after the fmt chunk has an exif sub-chunk, which is "
             "not supported";
    }
    if (name == "data") {
      // libsndfile steps back 4 bytes and returns to the chunk loop, which
      // reads this sub-chunk as a data chunk.
      l = body + bytesread - 4;
      f = std::max(f, body + bytesread);
      return std::string();
    }
    if (std::memcmp(id, "\0\0\0\0", 4) == 0) {
      break; // the rest of the chunk is skipped
    }
    std::uint32_t sub_size = 0;
    if (!read_size_at(fd, body + bytesread, size, big_endian, sub_size)) {
      return reason_truncated;
    }
    bytesread += 4;
    if (is_one_of(id, info_text_ids)) {
      // 32-bit arithmetic as in libsndfile; a size of 2048 or more ends the
      // parse before anything is skipped.
      const std::uint32_t padded = sub_size + (sub_size & 1);
      if (padded >= info_buffer_size || bytesread + padded > len) {
        break;
      }
      bytesread += padded;
    } else if (name == "labl") {
      // The size is followed by a 4-byte mark ID.
      std::uint32_t mark_id = 0;
      if (!read_size_at(fd, body + bytesread, size, big_endian, mark_id)) {
        return reason_truncated;
      }
      bytesread += 4;
      std::uint32_t text = sub_size - 4;
      text += text & 1;
      if (text < 1 || text >= info_buffer_size || bytesread + text > len) {
        break;
      }
      bytesread += text;
    } else if (name == "DISP" || name == "ltxt" || name == "note") {
      break; // ends the parse in either case
    } else {
      // The sum is calculated in 64 bits (see above).
      const std::uint64_t padded = std::uint64_t{sub_size} + (sub_size & 1);
      if (bytesread > len || padded > len - bytesread) {
        // The ID is not printed: it can be any 4 bytes.
        return "a sub-chunk of a LIST chunk after the fmt chunk is larger "
               "than the rest of the chunk";
      }
      bytesread += padded;
    }
  }
  // cleanup_subchunk_parse: skip to the end of the chunk.
  bytesread = std::max(bytesread, len);
  l = body + bytesread;
  f = std::max(f, l);
  return std::string();
}

// Walk the chunks that follow the fmt chunk (RIFF/RIFX), see
// check_wav_format_tag(). The fmt chunk has the size fmt_len and its body
// starts at fmt_body. Return an empty string if libsndfile stops or fails
// before it reaches anything that this walk cannot follow.
//
// libsndfile 1.2.2 (wav.c) reads chunk headers until the end of the file, and
// for a seekable file it goes on after the data chunk: it clamps the length of
// the data chunk to the file, adds one for an odd length, and continues
// there. This walk keeps the position where libsndfile reads next (l) and the
// file position (f), which is ahead of l after a step back. It stops where
// libsndfile stops:
//   - the chunk size of the last chunk is the file size or more;
//   - f is within 4 bytes of the end of the file;
//   - a marker of zero;
//   - an unknown marker with a size of 0xffff0000 or more, the ID3v1 trailer,
//     or a marker that is not printable at a position that is a multiple of 4.
// An unknown marker that is not printable at another position makes libsndfile
// step back 3 bytes and parse again from there; this walk does the same.
//
// A chunk that libsndfile parses and that does not end at the position where
// a skip by its size would end is followed only if it ends there for a valid
// chunk, and the file is rejected otherwise. LIST and INFO chunks are checked
// by check_list_chunk_after_fmt(). The chunks that libsndfile reads field by
// field (fact, cue, smpl, acid, bext, cart) must lie within the file.
std::string check_riff_chunks_after_fmt(int fd, std::uint64_t size,
                                        bool big_endian, std::uint64_t fmt_body,
                                        std::uint64_t fmt_len) {
  if (fmt_len > max_skipped_chunk_size) {
    return std::string(); // libsndfile fails to open the file
  }
  // RIFF size as libsndfile corrects it (only used for the data chunk).
  std::uint32_t riff_size = 0;
  if (!read_size_at(fd, 4, size, big_endian, riff_size)) {
    return "the header is truncated";
  }
  if (size < static_cast<std::uint32_t>(riff_size + 8)) {
    riff_size = static_cast<std::uint32_t>(size - 8);
  }

  std::uint64_t l = fmt_body + fmt_len;
  std::uint64_t f = l;
  std::uint32_t csize = static_cast<std::uint32_t>(fmt_len);
  for (int i = 0; i < max_chunks; ++i) {
    if (csize >= size || f + 4 >= size) {
      return std::string();
    }
    l += csize & 1;
    f = std::max(f, l);
    unsigned char ch[8];
    if (!read_at(fd, l, ch, sizeof(ch), size)) {
      return "a chunk header after the fmt chunk is truncated";
    }
    const std::string_view name(reinterpret_cast<const char *>(ch), 4);
    csize = static_cast<std::uint32_t>(get_uint(ch + 4, 4, big_endian));
    const std::uint64_t sz = csize;
    l += sizeof(ch);
    f = std::max(f, l);
    const std::uint64_t body = l;
    if (std::memcmp(ch, "\0\0\0\0", 4) == 0) {
      return std::string(); // libsndfile stops at a zero marker
    }

    if (name == "LIST" || name == "INFO") {
      const std::string why =
          check_list_chunk_after_fmt(fd, body, csize, size, big_endian, l, f);
      if (!why.empty()) {
        return why;
      }
      continue;
    }
    if (name == "data") {
      std::uint64_t datalength = sz;
      if (sz == 0 && riff_size == 8 && size > 44) {
        datalength = size - body; // a file that was not closed properly
      }
      datalength = std::min(datalength, size - body);
      datalength += sz & 1;
      csize = 0; // the padding is part of the skip
      l += datalength;
      f = l;
      continue;
    }
    if (name == "RIFF" || name == "RIFX") {
      return fmt::format("a '{}' chunk after the fmt chunk is not supported",
                         name);
    }
    if (name == "fmt ") {
      // libsndfile ignores a second fmt chunk and does not skip its body: it
      // reads the body as chunks.
      continue;
    }

    // Chunks that libsndfile reads (not skips) must be within the file, and
    // their size must be usable as a (signed) 32-bit number.
    const bool is_fact = name == "fact";
    const bool is_cue = name == "cue ";
    const bool is_smpl = name == "smpl";
    const bool is_acid = name == "acid";
    const bool is_bext = name == "bext" && sz >= 602;
    const bool is_cart = name == "cart" && sz >= 2048;
    if (is_fact || is_cue || is_smpl || is_acid || is_bext || is_cart) {
      if (sz > max_skipped_chunk_size || sz > size - body) {
        return fmt::format("a '{}' chunk after the fmt chunk extends past the "
                           "end of the file or is too large",
                           name);
      }
      if ((is_cue || is_cart) && big_endian) {
        // libsndfile switches to little endian when it reads a cue point or
        // a cart chunk, and keeps that for the rest of the file.
        return fmt::format("a '{}' chunk after the fmt chunk in a RIFX file "
                           "is not supported",
                           name);
      }
      if (is_fact) {
        if (sz < 4) {
          return "a fact chunk after the fmt chunk is shorter than 4 bytes";
        }
      } else if (is_cue) {
        // 4 bytes of count, then 24 bytes for each cue point.
        unsigned char c[4];
        if (sz < 4 || !read_at(fd, body, c, sizeof(c), size)) {
          return "a cue chunk after the fmt chunk is shorter than 4 bytes";
        }
        const std::uint64_t count = get_uint(c, 4, big_endian);
        if (count <= 2500 && 4 + 24 * count > sz) {
          return "a cue chunk after the fmt chunk is shorter than its count "
                 "of cue points";
        }
      } else if (is_smpl) {
        // libsndfile reads 36 bytes and the loops, and pads the length.
        const std::uint64_t padded = sz + (sz & 1);
        if (sz < 36 || padded > size - body) {
          return "a smpl chunk after the fmt chunk is shorter than 36 bytes "
                 "or has no pad byte at the end of the file";
        }
        l = body + padded;
        f = std::max(f, l);
        continue;
      } else if (is_acid) {
        const std::uint64_t padded = sz + (sz & 1);
        if (sz < 24) {
          return "an acid chunk after the fmt chunk is shorter than 24 bytes";
        }
        l = body + padded;
        f = std::max(f, l);
        continue;
      }
      l = body + sz;
      f = std::max(f, l);
      continue;
    }

    // A bext chunk of less than 602 bytes and a cart chunk of less than 2048
    // bytes are skipped.
    if (!is_one_of(ch, skipped_chunk_ids) && name != "bext" && name != "cart") {
      // An unknown marker.
      if (csize >= 0xffff0000u) {
        return std::string(); // libsndfile exits the parser
      }
      if (std::memcmp(ch, "TAG", 3) == 0 && l - 8 + 128 == size) {
        return std::string(); // ID3v1 trailer
      }
      if (!is_printable_id(ch)) {
        if ((f & 3) == 0) {
          return std::string(); // libsndfile exits the parser
        }
        l -= 3; // libsndfile resynchronizes
        continue;
      }
    }
    // Skip by size. A size that does not fit in an int is a jump backward in
    // libsndfile, which ends the parse if the size is not less than the file
    // size, and which this walk does not follow otherwise.
    if (sz >= size) {
      return std::string();
    }
    if (sz > max_skipped_chunk_size) {
      return fmt::format("a '{}' chunk after the fmt chunk is too large", name);
    }
    l += sz;
    f = std::max(f, l);
  }
  return "more than 256 chunks after the fmt chunk";
}

// RIFF/RIFX walk, see check_wav_format_tag().
std::string check_riff_format_tag(int fd, std::uint64_t size, bool big_endian) {
  std::uint64_t pos = 12;
  for (int i = 0; i < max_chunks; ++i) {
    unsigned char ch[8];
    if (!read_at(fd, pos, ch, sizeof(ch), size)) {
      return "no fmt chunk found";
    }
    const std::uint64_t len = get_uint(ch + 4, 4, big_endian);
    const std::uint64_t body = pos + sizeof(ch);
    if (std::memcmp(ch, "fmt ", 4) == 0) {
      const std::string why = check_fmt_chunk(fd, body, len, size, big_endian);
      if (!why.empty()) {
        return why;
      }
      return check_riff_chunks_after_fmt(fd, size, big_endian, body, len);
    }
    if (std::memcmp(ch, "data", 4) == 0) {
      return "no fmt chunk before the data chunk";
    }
    if (!is_printable_id(ch)) {
      return "a chunk before the fmt chunk has an ID that is not 4 printable "
             "ASCII characters";
    }
    if (is_parsed_riff_chunk_id(ch)) {
      return fmt::format(
          "a '{}' chunk before the fmt chunk is not supported",
          std::string_view(reinterpret_cast<const char *>(ch), 4));
    }
    if ((len & 1) != 0) {
      return "a chunk before the fmt chunk has an odd size";
    }
    if (len > max_skipped_chunk_size || len > size - body) {
      return "a chunk before the fmt chunk extends past the end of the file "
             "or is too large";
    }
    if (std::memcmp(ch, "fact", 4) == 0) {
      // libsndfile always reads 4 bytes (the frame count) of a fact chunk.
      if (len < 4) {
        return "a fact chunk before the fmt chunk is shorter than 4 bytes";
      }
    } else if (std::memcmp(ch, "LIST", 4) == 0) {
      if (!is_plain_info_list(fd, body, len, size, big_endian)) {
        return "a LIST chunk before the fmt chunk is not a plain INFO list";
      }
    }
    pos = body + len;
  }
  return "no fmt chunk within the first 256 chunks";
}

// Wave64 walk, see check_wav_format_tag().
std::string check_w64_format_tag(int fd, std::uint64_t size) {
  static const unsigned char w64_riff_guid[16] = {
      0x72, 0x69, 0x66, 0x66, 0x2e, 0x91, 0xcf, 0x11,
      0xa5, 0xd6, 0x28, 0xdb, 0x04, 0xc1, 0x00, 0x00};
  static const unsigned char w64_acid_guid[16] = {
      0x6d, 0x07, 0x1c, 0xea, 0xa3, 0xef, 0x78, 0x4c,
      0x90, 0x57, 0x7f, 0x79, 0xee, 0x25, 0x2a, 0xae};
  static const unsigned char w64_fmt_guid[16] = {
      0x66, 0x6d, 0x74, 0x20, 0xf3, 0xac, 0xd3, 0x11,
      0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a};
  static const unsigned char w64_fact_guid[16] = {
      0x66, 0x61, 0x63, 0x74, 0xf3, 0xac, 0xd3, 0x11,
      0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a};
  static const unsigned char w64_data_guid[16] = {
      0x64, 0x61, 0x74, 0x61, 0xf3, 0xac, 0xd3, 0x11,
      0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a};
  constexpr std::size_t header_len = 24;

  bool have_fmt = false;
  std::uint64_t pos = 40;
  for (int i = 0; i < max_chunks; ++i) {
    unsigned char ch[header_len];
    if (!read_at(fd, pos, ch, sizeof(ch), size)) {
      return have_fmt ? "no data chunk after the fmt chunk"
                      : "no fmt chunk found";
    }
    const std::uint64_t raw_len = get_uint(ch + 16, 8, false);
    const std::uint64_t body = pos + header_len;
    if (raw_len < header_len) {
      return "invalid chunk size";
    }
    const std::uint32_t hash = w64_guid_hash(ch);
    const bool is_fmt = std::memcmp(ch, w64_fmt_guid, 16) == 0;
    const bool is_fact = std::memcmp(ch, w64_fact_guid, 16) == 0;
    const bool is_data = std::memcmp(ch, w64_data_guid, 16) == 0;

    if (is_data && have_fmt) {
      // libsndfile skips the data chunk including the padding to 8 bytes,
      // but counts the 24 bytes of the chunk header a second time. It
      // stops parsing if that position is within 16 bytes of the end of
      // the file or beyond it. A chunk that follows is parsed, and a
      // later fmt chunk replaces the format of the first one.
      if (raw_len > size - pos) {
        return "the data chunk extends past the end of the file";
      }
      const std::uint64_t next = body + raw_len + ((8 - (raw_len % 8)) % 8);
      if (size >= 16 && next < size - 16) {
        return "a chunk follows the data chunk";
      }
      return std::string();
    }
    // libsndfile compares the hash of a chunk GUID, not the GUID. Reject
    // a GUID with the hash of a chunk that libsndfile handles in a way
    // that this walk does not follow, unless it is the real GUID of the
    // chunk that this walk handles.
    if (hash == w64_guid_hash(w64_riff_guid) ||
        hash == w64_guid_hash(w64_acid_guid) ||
        hash == w64_guid_hash(w64_data_guid) ||
        hash == w64_guid_hash(w64_fmt_guid) ||
        hash == w64_guid_hash(w64_fact_guid)) {
      if (is_data) {
        return "no fmt chunk before the data chunk";
      }
      if (!is_fmt && !is_fact) {
        return "a chunk GUID has the same hash as a RIFF, ACID, fmt, fact or "
               "data GUID, which libsndfile cannot tell apart";
      }
      if (is_fmt && have_fmt) {
        return "a second fmt chunk";
      }
    }
    // Chunk sizes must be multiples of 8: libsndfile aligns the position
    // by its read index in the header buffer, which differs from the file
    // position after it skips a large chunk without buffering. libsndfile
    // does not skip a chunk of size 0xffff0000 or larger at all.
    if (raw_len > max_skipped_chunk_size || (raw_len % 8) != 0 ||
        raw_len > size - pos) {
      return "a chunk before the data chunk has a size that is not a "
             "multiple of 8, is too large, or extends past the end of the "
             "file";
    }
    if (is_fmt) {
      const std::string why =
          check_fmt_chunk(fd, body, raw_len - header_len, size, false);
      if (!why.empty()) {
        return why;
      }
      have_fmt = true;
    } else if (is_fact && raw_len != 32) {
      // libsndfile reads the 8-byte frame count of a fact chunk and does
      // not skip the rest of it.
      return "a fact chunk has a size other than 32";
    }
    pos += raw_len;
  }
  return "no data chunk within the first 256 chunks";
}

// Walk the chunks of the WAV file open on fd (the signature was already
// checked) up to its fmt chunk, and return an empty string if the format tag
// is PCM, IEEE float, or WAVE_FORMAT_EXTENSIBLE with a PCM or float
// subformat. Otherwise return the reason for the rejection. Codecs such as
// IMA ADPCM would make libsndfile set up a decoder; a file that needs one is
// not I/Q data anyway. A RIFF/RIFX file is also walked after the fmt chunk,
// see below, so that libsndfile is not given a header that makes it loop.
//
// The check must see the same fmt chunk as libsndfile (wav.c, w64.c). The
// rules below follow the source of libsndfile 1.2.2; another version has to
// be reviewed again. A header that has a PCM fmt chunk for this check and
// another one with a codec tag for libsndfile would pass the check, and
// libsndfile would set up the codec. Therefore the walk is stricter than the
// format. A file is rejected if its chunks before the fmt chunk have any of
// these properties:
//   - an odd size (RIFF/RIFX): libsndfile 1.2.2 pads it to even like this
//     walk, but the padding rule differs between readers and versions, and
//     a different rule would put the next chunk one byte away;
//   - an ID that is not 4 printable ASCII characters: libsndfile steps back
//     3 bytes and parses again at an unaligned position;
//   - a chunk that libsndfile parses and that can end at another position
//     than the end of the chunk: RIFF, RIFX, data, PEAK, cue, smpl, acid,
//     INFO, cart; a fact chunk shorter than 4 bytes; a LIST chunk that is
//     not a plain INFO list that fills the chunk exactly;
//   - a size of 2^31 or more, or beyond the end of the file.
// The fmt chunk is the first one with the ID "fmt ". libsndfile ignores any
// later one in a RIFF file, but it does not skip the body of that chunk.
//
// After the fmt chunk (RIFF/RIFX only), the walk goes on to the end of what
// libsndfile 1.2.2 parses, including the chunks after the data chunk
// (check_riff_chunks_after_fmt). It has to be sure of the position of each
// chunk: it models the odd padding, the clamping of the data length to the
// file, the stop at a chunk size that is the file size or more, the zero
// marker, and the rules for an unknown marker. The reason is a bug in
// wavlike_subchunk_parse() of libsndfile 1.2.2 (and of the upstream master
// that was checked): the size of a sub-chunk of a LIST chunk that has no
// special treatment is added to the number of bytes read in 32 bits, and
// skipped as an int, so a size of 2^32 - k makes libsndfile step back k bytes
// and parse the same sub-chunks again without end, inside sf_open_fd(). Every
// LIST or INFO chunk after the fmt chunk is therefore simulated, and the file
// is rejected if a sub-chunk is larger than the rest of its chunk (the sum in
// 64 bits), or if it has an exif sub-chunk (exif_subchunk_parse() was not
// reviewed). The LIST chunk before the fmt chunk has a stricter rule (above).
// The other chunks are accepted only if libsndfile ends at the position where
// this walk ends: a chunk that libsndfile reads field by field (fact, cue,
// smpl, acid, bext and cart of the sizes it reads) must lie in the file, and
// cue and cart (which switch libsndfile to little endian) are rejected in a
// RIFX file. Wave64 has no such parser: w64.c only logs a list chunk.
//
// Wave64 (the same rules apply) has more differences. libsndfile compares a
// weak hash of each GUID, so a chunk with another GUID can be a fmt chunk
// for it. It does not ignore a later fmt chunk: the last one before or after
// the data chunk is used. After the data chunk it skips 24 bytes too many.
// So a Wave64 file is also rejected if a chunk before the data chunk has a
// size that is not a multiple of 8, if a GUID has the hash of a RIFF, ACID,
// fmt, fact or data GUID without being that GUID, if there is a second fmt
// chunk, or if a chunk follows the data chunk (a data chunk must be last).
//
// Every chunk size is checked against the file size. A file whose fmt chunk
// cannot be reached by this walk is rejected too: every valid file has it
// before the data chunk, and libsndfile is not given a header that this
// check could not follow.
std::string check_wav_format_tag(int fd, std::uint64_t size) {
  unsigned char head[16];
  if (!read_at(fd, 0, head, sizeof(head), size)) {
    return "the header is truncated";
  }
  const bool w64 =
      std::memcmp(head, "RIFF", 4) != 0 && std::memcmp(head, "RIFX", 4) != 0;
  if (w64) {
    return check_w64_format_tag(fd, size);
  }
  return check_riff_format_tag(fd, size, std::memcmp(head, "RIFX", 4) == 0);
}

} // namespace

// Constructor
FileSource::FileSource(int dev_index)
    : m_sample_rate(default_sample_rate), m_frequency(default_frequency),
      m_zero_offset(false), m_block_length(default_block_length),
      m_sfp(nullptr), m_fmt_fn(nullptr), m_thread(nullptr) {
  (void)dev_index;
  m_sfinfo = {0, 0, 0, 0, 0, 0};
  m_this = this;
}

// Destructor
FileSource::~FileSource() {
  // End and join the reader thread first: it uses m_sfp.
  stop();

  // Close sndfile.
  if (m_sfp) {
    sf_close(m_sfp);
    m_sfp = nullptr;
  }

  m_this = nullptr;
}

bool FileSource::configure(const std::string &configurationStr) {
  std::string filename;
  bool raw = false;
  FormatType format_type = FormatType::S16_LE;
  uint32_t sample_rate = default_sample_rate;
  uint32_t frequency = default_frequency;
  bool zero_offset = false;
  int block_length = default_block_length;

  bool srate_specified = false;

  ConfigParser cp;
  ConfigParser::map_type m;

  // filename
  cp.parse_config_string(configurationStr, m);
  cp.warn_unknown_keys(
      m, "FileSource",
      {"filename", "srate", "freq", "blklen", "raw", "format", "zero_offset"});
  if (m.find("filename") != m.end()) {
    fmt::println(stderr, "FileSource::configure: filename: {}", m["filename"]);
    filename = m["filename"];
  }

  // srate
  if (m.find("srate") != m.end()) {
    int samplerate = 0;
    if (!Utility::parse_int(m["srate"].c_str(), samplerate, true) ||
        samplerate <= 0) {
      m_error = fmt::format("invalid srate '{}': must be a positive integer",
                            m["srate"]);
      return false;
    }
    sample_rate = static_cast<uint32_t>(samplerate);
    srate_specified = true;
    fmt::println(stderr, "FileSource::configure: srate: {}", sample_rate);
  }

  // freq
  if (m.find("freq") != m.end()) {
    int freq = 0;
    if (!Utility::parse_int(m["freq"].c_str(), freq, true) || freq < 0) {
      m_error = fmt::format("invalid freq '{}': must be a non-negative integer",
                            m["freq"]);
      return false;
    }
    frequency = static_cast<uint32_t>(freq);
    fmt::println(stderr, "FileSource::configure: freq: {}", frequency);
  }

  // blklen
  if (m.find("blklen") != m.end()) {
    if (!Utility::parse_int(m["blklen"].c_str(), block_length) ||
        block_length <= 0) {
      m_error = fmt::format("invalid blklen '{}': must be a positive integer",
                            m["blklen"]);
      return false;
    }
    fmt::println(stderr, "FileSource::configure: blklen: {}", block_length);
  }

  // zero_offset
  if (m.find("zero_offset") != m.end()) {
    fmt::println(stderr, "FileSource::configure: zero_offset");
    zero_offset = true;
  }

  // format_type
  if (m.find("format") != m.end()) {
    if (m["format"] == "S8_LE") {
      format_type = FormatType::S8_LE;
    } else if (m["format"] == "S16_LE") {
      format_type = FormatType::S16_LE;
    } else if (m["format"] == "S24_LE") {
      format_type = FormatType::S24_LE;
    } else if (m["format"] == "U8_LE") {
      format_type = FormatType::U8_LE;
    } else if (m["format"] == "FLOAT") {
      format_type = FormatType::Float;
    } else {
      m_error = fmt::format("format '{}' is not supported (supported: S8_LE, "
                            "S16_LE, S24_LE, U8_LE, FLOAT)",
                            m["format"]);
      return false;
    }
    fmt::println(stderr, "FileSource::configure: format: {}", m["format"]);
  }

  // raw
  if (m.find("raw") != m.end()) {
    fmt::println(stderr, "FileSource::configure: raw");
    // Check samplerate. Try to apply 384000Hz when no samplerate specified.
    if (!srate_specified) {
      fmt::println(stderr, "FileSource::configure: raw warn: no samplerate "
                           "specified. Apply 384000.");
    }
    raw = true;
  }

  // configure
  return configure(filename, raw, format_type, sample_rate, frequency,
                   zero_offset, block_length);
}

bool FileSource::configure(const std::string &fname, bool raw,
                           FormatType format_type, std::uint32_t sample_rate,
                           std::uint32_t frequency, bool zero_offset,
                           int block_length) {
  m_devname = fname;
  m_sample_rate = sample_rate;
  m_frequency = frequency;
  m_zero_offset = zero_offset;
  m_block_length = block_length;

  // Fill sfinfo when raw is true;
  if (raw) {
    m_sfinfo.samplerate = (int)m_sample_rate;
    m_sfinfo.channels = 2;
    m_sfinfo.format = SF_FORMAT_RAW | to_sf_format(format_type);
  }

  // Open the file without blocking: open(2) of a FIFO without a writer would
  // block, and SIGINT cannot interrupt it. O_NOCTTY keeps a terminal device
  // from becoming the controlling terminal, and O_CLOEXEC keeps the
  // descriptor from child processes. Accept regular files only, checked
  // on the opened descriptor (no stat/open race). A pipe or a device could
  // also stall a read and then hang stop() in join().
  const int fd =
      ::open(m_devname.c_str(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
  if (fd < 0) {
    m_error = fmt::format("Failed to open {} : {}", m_devname, strerror(errno));
    return false;
  }
  struct stat st;
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    m_error = fmt::format("{} is not a regular file (pipes and devices are "
                          "not supported)",
                          m_devname);
    return false;
  }

  // Header-based input: allow only the WAV family before libsndfile parses it.
  if (!raw && !has_wav_signature(fd)) {
    char head[4] = {};
    const bool rf64 = (::pread(fd, head, sizeof(head), 0) == 4) &&
                      ((std::memcmp(head, "RF64", 4) == 0) ||
                       (std::memcmp(head, "BW64", 4) == 0));
    ::close(fd);
    m_error =
        rf64 ? fmt::format("'{}': RF64/BW64 input is not supported", m_devname)
             : fmt::format("'{}' is not a RIFF/WAVE or Wave64 file (use "
                           "raw for headerless data)",
                           m_devname);
    return false;
  }

  // Check the format tag in the fmt chunk, so that a codec other than PCM or
  // IEEE float (IMA ADPCM, MS ADPCM, A-law, MP3, ...) never reaches the
  // codec setup of libsndfile (see CVE-2026-37555 in the README note on
  // trusted input).
  if (!raw) {
    const std::string why =
        check_wav_format_tag(fd, static_cast<std::uint64_t>(st.st_size));
    if (!why.empty()) {
      ::close(fd);
      m_error = fmt::format("'{}': unsupported WAV file: {}", m_devname, why);
      return false;
    }
  }

  // Open sndfile; SF_TRUE hands the descriptor to libsndfile, which closes it
  // also when sf_open_fd() fails.
  m_sfp = sf_open_fd(fd, SFM_READ, &m_sfinfo, SF_TRUE);
  if (m_sfp == nullptr) {
    // Set m_error and return false if sf_open_fd is failed.
    m_error = "Failed to open ";
    m_error += m_devname + " : " + sf_strerror(m_sfp);
    return false;
  }

  // The samples are read as I/Q pairs, so the file needs exactly two
  // channels (raw input is set to two above).
  if (m_sfinfo.channels != 2) {
    m_error = fmt::format("'{}' has {} channel(s); I/Q input needs exactly 2 "
                          "channels (I and Q)",
                          m_devname, m_sfinfo.channels);
    return false;
  }

  // Overwrite sample rate.
  if (((int)m_sample_rate) != m_sfinfo.samplerate) {
    m_sample_rate = m_sfinfo.samplerate;
    fmt::println(stderr, "FileSource::sf_open: overwrite sample rate: {}",
                 m_sample_rate);
  }

  // Check format.
  int major_format = m_sfinfo.format & SF_FORMAT_TYPEMASK;
  std::string major_str;
  if (!get_major_format(major_format, major_str)) {
    m_error = fmt::format("Unsupported major format {} : {:#x}", m_devname,
                          major_format);
    return false;
  }

  // Check sub type.
  int sub_type = m_sfinfo.format & SF_FORMAT_SUBMASK;
  std::string sub_type_str;
  if (!get_sub_type(sub_type, sub_type_str)) {
    m_error =
        fmt::format("Unsupported sub type {} : {:#x}", m_devname, sub_type);
    return false;
  }

  // Print format.
  fmt::println(stderr, "FileSource::format: {}, {}", major_str, sub_type_str);

  // Set fmt_fn.
  switch (sub_type) {
  case SF_FORMAT_PCM_S8:
  case SF_FORMAT_PCM_16:
  case SF_FORMAT_PCM_24:
  case SF_FORMAT_PCM_U8:
  case SF_FORMAT_FLOAT:
    m_fmt_fn = &FileSource::get_sf_read_float;
    break;
  default:
    m_error =
        fmt::format("Unsupported sub type {} : {:#x}", m_devname, sub_type);
    return false;
  }

  // Calculate samplerate per microsecond.
  if (m_sample_rate == 0) {
    m_error = "FileSource: sample rate must not be zero";
    return false;
  }
  m_sample_rate_per_us = ((double)m_sample_rate) / 1e6;

  // Limit too large block length.
  double d_expected_us = ((double)m_block_length) / m_sample_rate_per_us;
  if (d_expected_us > max_expected_us) {
    std::uint32_t tmp_blklen =
        round_power((int)(max_expected_us * m_sample_rate_per_us));
    fmt::println(stderr,
                 "FileSource::configure: large blklen, round blklen {} to {}",
                 m_block_length, tmp_blklen);
    m_block_length = tmp_blklen;
  }

  // Cap block length at IfResampler::max_input_length (65536) so a block never
  // exceeds what the resampler chain can process; the 10 ms clamp above misses
  // rates over 6.5536 MHz. See doc/FIXES_CLAUDE_20260610.md (X1).
  if (m_block_length > IfResampler::max_input_length) {
    fmt::println(stderr,
                 "FileSource::configure: large blklen, clamp blklen {} to {}",
                 m_block_length, IfResampler::max_input_length);
    m_block_length = IfResampler::max_input_length;
  }

  m_confFreq = frequency;

  return true;
}

// round to power of 2
std::uint32_t FileSource::round_power(int n) const {
  if (n <= 0) {
    return 0;
  }

  if ((n & (n - 1)) == 0) {
    return (std::uint32_t)n;
  }

  std::uint32_t ret = 1;
  while (n > 1) {
    ret <<= 1;
    n >>= 1;
  }

  return ret;
}

std::uint32_t FileSource::get_sample_rate() const { return m_sample_rate; }

std::uint32_t FileSource::get_frequency() const { return m_frequency; }

bool FileSource::is_low_if() const { return !m_zero_offset; }

void FileSource::print_specific_parms() const {
  // nop
}

// Return a list of supported device.
void FileSource::get_device_names(std::vector<std::string> &devices) {
  // Currently, set "FileSource".
  devices.push_back("FileSource");
}

int FileSource::to_sf_format(FormatType format_type) const {
  int ret = 0;

  switch (format_type) {
  case FormatType::S8_LE:
    ret = SF_FORMAT_PCM_S8;
    break;
  case FormatType::S16_LE:
    ret = SF_FORMAT_PCM_16;
    break;
  case FormatType::S24_LE:
    ret = SF_FORMAT_PCM_24;
    break;
  case FormatType::U8_LE:
    ret = SF_FORMAT_PCM_U8;
    break;
  case FormatType::Float:
    ret = SF_FORMAT_FLOAT;
    break;
  default:
    // Unreachable: all FormatType values must be handled above.
    std::abort();
  }

  return ret;
}

bool FileSource::get_major_format(int major_format, std::string &str) const {
  bool ret = false;
  if (!m_sfp) {
    return ret;
  }
  if ((major_format != SF_FORMAT_WAV) && (major_format != SF_FORMAT_W64) &&
      (major_format != SF_FORMAT_WAVEX) && (major_format != SF_FORMAT_RAW)) {
    return ret;
  }
  int count;
  SF_FORMAT_INFO sfi;
  sf_command(m_sfp, SFC_GET_FORMAT_MAJOR_COUNT, &count, sizeof(int));
  for (int i = 0; i < count; i++) {
    sfi.format = i;
    sf_command(m_sfp, SFC_GET_FORMAT_MAJOR, &sfi, sizeof(sfi));
    if (sfi.format == major_format) {
      str = sfi.name;
      ret = true;
      break;
    }
  }
  return ret;
}

bool FileSource::get_sub_type(int sub_type, std::string &str) const {
  bool ret = false;
  if (!m_sfp) {
    return ret;
  }

  if ((sub_type != SF_FORMAT_PCM_S8) && (sub_type != SF_FORMAT_PCM_16) &&
      (sub_type != SF_FORMAT_PCM_24) && (sub_type != SF_FORMAT_PCM_U8) &&
      (sub_type != SF_FORMAT_FLOAT)) {
    return ret;
  }

  int count;
  SF_FORMAT_INFO sfi;
  sf_command(m_sfp, SFC_GET_FORMAT_SUBTYPE_COUNT, &count, sizeof(int));
  for (int i = 0; i < count; i++) {
    sfi.format = i;
    sf_command(m_sfp, SFC_GET_FORMAT_SUBTYPE, &sfi, sizeof(sfi));
    if (sfi.format == sub_type) {
      str = sfi.name;
      ret = true;
      break;
    }
  }
  return ret;
}

bool FileSource::start(DataBuffer<IQSample> *buf, std::atomic_bool *stop_flag) {
  m_buf = buf;
  m_stop_flag = stop_flag;

  // Start thread.
  if (m_thread == 0) {
    // --realtime for FileSource (optional, for timing tests; delete with the
    // other "--realtime" blocks in this file to drop it).
    make_producer("FileSource",
                  static_cast<double>(m_block_length) / m_sample_rate);
    m_stop_request.store(false);
    m_frames_read = 0;
    try {
      m_thread = std::make_unique<std::thread>(run);
    } catch (const std::exception &e) {
      m_error = fmt::format("FileSource: cannot start the source thread: {}",
                            e.what());
      return false;
    }
    return true;
  } else {
    m_error = "Source thread already started";
    return false;
  }
}

bool FileSource::stop() {
  // Terminate thread. The request makes run() return even if the caller did
  // not set *m_stop_flag, so join() cannot hang; stop() is idempotent.
  if (m_thread) {
    m_stop_request.store(true);
    m_thread->join();
    m_thread.reset();
  }

  return true;
}

// Thread to read IQSample from file.
void FileSource::run() {
  IQSampleVector iqsamples;

  FileSource *self = m_this.load();
  if (!self) {
    return;
  }

  // --realtime: the policy makes the pacing sleep wake up on time.
  if (self->m_producer) {
    self->m_producer->apply_self("source thread");
    self->m_producer->mark_ready();
    self->m_producer->tick();
  }

  // expected microseconds per block reading
  double d_expected =
      ((double)self->m_block_length) / self->m_sample_rate_per_us;

  // Divide into its fractional and integer part.
  double int_part, frac_part;
  frac_part = std::modf(d_expected, &int_part);

  // integer part of expected microseconds per block reading
  const std::chrono::microseconds expected =
      std::chrono::microseconds(long(int_part));
  // fmt::println(stderr, "{}", expected.count());

  // 1 microsecond
  const std::chrono::microseconds one_us = std::chrono::microseconds(1);

  // delta for fraction part
  double delta = 0.0;

  // Get clock and start reading.
  // Use steady_clock so the cadence is immune to wall-clock (NTP) jumps.
  std::chrono::steady_clock::time_point begin =
      std::chrono::steady_clock::now();
  bool ended_by_request = false;
  for (;;) {
    if (self->m_stop_flag->load() || self->m_stop_request.load()) {
      ended_by_request = true;
      break;
    }
    // Read and convert samples.
    if (!get_samples(&iqsamples)) {
      break;
    }

    // Push samples.
    self->m_buf->push(std::move(iqsamples));

    // Get clock and calculate elapsed.
    std::chrono::steady_clock::time_point end =
        std::chrono::steady_clock::now();
    std::chrono::steady_clock::duration elapsed = end - begin;
    std::chrono::microseconds sleep_dur =
        expected -
        std::chrono::duration_cast<std::chrono::microseconds>(elapsed);

    // Throttle. If we are behind schedule, drop the debt instead of
    // accumulating an ever-more-negative sleep on subsequent iterations.
    if (sleep_dur > std::chrono::microseconds::zero()) {
      std::this_thread::sleep_for(sleep_dur);
    } else {
      begin = std::chrono::steady_clock::now() - expected;
    }

    // Get next clock.
    begin += expected;

    // Sigma delta.
    delta += frac_part;
    if (delta >= 1.0) {
      begin += one_us;
      delta -= 1.0;
    }
  }

  // --realtime: check before this thread ends.
  if (self->m_producer) {
    self->m_producer->tick();
    self->m_producer->check();
  }

  // The file ended before the number of frames that it had at open time: it
  // was truncated or replaced while it was read. The samples read so far are
  // valid, so this is a warning and not an error (exit status unchanged).
  if (!ended_by_request && self->m_sfinfo.frames > 0 &&
      self->m_frames_read < static_cast<std::uint64_t>(self->m_sfinfo.frames)) {
    StderrLog::println(
        "{}WARNING: FileSource: the input ended after {} of {} "
        "frames; the file was probably truncated while it was read",
        self->m_status_line ? "\n" : "", self->m_frames_read,
        static_cast<std::uint64_t>(self->m_sfinfo.frames));
  }

  // Push end.
  self->m_buf->push_end();

  // Close sndfile.
  sf_close(self->m_sfp);

  // Clear handle.
  self->m_sfp = nullptr;
}

// Fetch a bunch of samples from the file.
bool FileSource::get_samples(IQSampleVector *samples) {
  bool ret;

  FileSource *self = m_this.load();
  if (!self || !self->m_sfp) {
    return false;
  }
  if (!samples) {
    return false;
  }
  if (!self->m_fmt_fn) {
    return false;
  }

  ret = (*(self->m_fmt_fn))(samples);

  return ret;
}

// All supported sample formats (S8, U8, S16, S24, and FLOAT) are read by
// get_sf_read_float(); sf_read_float() converts them to float.

bool FileSource::get_sf_read_float(IQSampleVector *samples) {
  // read a file using sf_read_float() and convert to float32

  FileSource *self = m_this.load();
  if (!self) {
    return false;
  }

  // Defensive bound: block_length must not exceed
  // IfResampler::max_input_length. configure() already clamps it; enforced here
  // against future callers.
  static constexpr int kMaxBlockSamples = IfResampler::max_input_length;
  if (self->m_block_length <= 0 || self->m_block_length > kMaxBlockSamples) {
    return false;
  }

  // Read the interleaved I/Q floats directly into the output vector. The C++
  // standard allows accessing a std::complex<float> array as a float array of
  // twice the length. sf_read_float() converts the file's sample format to
  // float.
  const sf_count_t frames = self->m_block_length;
  samples->resize(static_cast<std::size_t>(frames));
  float *f = reinterpret_cast<float *>(samples->data());
  const sf_count_t n_read = sf_read_float(self->m_sfp, f, frames * 2);
  if (n_read <= 0) {
    // finish reading.
    return false;
  }

  self->m_frames_read += static_cast<std::uint64_t>(n_read / 2);

  // Shrink to the samples read; the last block of a file can be short.
  samples->resize(static_cast<std::size_t>(n_read / 2));

  return true;
}
