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
#include <memory>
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
  auto *p = static_cast<unsigned char *>(dst);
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

// Walk the chunks of the WAV file open on fd (the signature was already
// checked) up to its fmt chunk, and return an empty string if the format tag
// is PCM, IEEE float, or WAVE_FORMAT_EXTENSIBLE with a PCM or float
// subformat. Otherwise return the reason for the rejection. Codecs such as
// IMA ADPCM would make libsndfile set up a decoder; a file that needs one is
// not I/Q data anyway. Every chunk size is checked against the file size.
// A file whose fmt chunk cannot be reached by this walk is rejected too:
// every valid file has it before the data chunk, and libsndfile is not
// given a header that this check could not follow.
std::string check_wav_format_tag(int fd, std::uint64_t size) {
  unsigned char head[16];
  if (!read_at(fd, 0, head, sizeof(head), size)) {
    return "the header is truncated";
  }
  const bool w64 =
      std::memcmp(head, "RIFF", 4) != 0 && std::memcmp(head, "RIFX", 4) != 0;
  const bool big_endian = std::memcmp(head, "RIFX", 4) == 0;
  // Wave64: chunk = 16-byte GUID + 8-byte size that includes these 24
  // bytes, padded to a multiple of 8. RIFF: 4-byte ID + 4-byte size, padded
  // to even.
  const std::size_t header_len = w64 ? 24 : 8;
  const std::uint64_t align = w64 ? 8 : 2;
  static const unsigned char w64_fmt_guid[16] = {
      0x66, 0x6d, 0x74, 0x20, 0xf3, 0xac, 0xd3, 0x11,
      0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a};
  static const unsigned char w64_data_guid[16] = {
      0x64, 0x61, 0x74, 0x61, 0xf3, 0xac, 0xd3, 0x11,
      0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a};

  std::uint64_t pos = w64 ? 40 : 12;
  constexpr int max_chunks = 256;
  for (int i = 0; i < max_chunks; ++i) {
    unsigned char ch[24];
    if (!read_at(fd, pos, ch, header_len, size)) {
      return "no fmt chunk found";
    }
    const std::uint64_t raw_len =
        w64 ? get_uint(ch + 16, 8, false) : get_uint(ch + 4, 4, big_endian);
    if (w64 && raw_len < header_len) {
      return "invalid chunk size";
    }
    const std::uint64_t len = w64 ? raw_len - header_len : raw_len;
    const bool is_fmt = w64 ? std::memcmp(ch, w64_fmt_guid, 16) == 0
                            : std::memcmp(ch, "fmt ", 4) == 0;
    const bool is_data = w64 ? std::memcmp(ch, w64_data_guid, 16) == 0
                             : std::memcmp(ch, "data", 4) == 0;
    const std::uint64_t body = pos + header_len;
    if (is_fmt) {
      if (len < 16) {
        return "the fmt chunk is too short";
      }
      unsigned char fmt[40] = {};
      const std::size_t n =
          static_cast<std::size_t>(std::min<std::uint64_t>(len, sizeof(fmt)));
      if (!read_at(fd, body, fmt, n, size)) {
        return "the fmt chunk is truncated";
      }
      std::uint32_t tag = get_u16(fmt, big_endian);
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
        return fmt::format("the format tag 0x{:04x} is not PCM or IEEE float",
                           tag);
      }
      return std::string();
    }
    if (is_data) {
      return "no fmt chunk before the data chunk";
    }
    // Skip this chunk. Check the length before the padding is added: a
    // Wave64 length near 2^64 would wrap around.
    if (len > size - body) {
      return "a chunk before the fmt chunk extends past the end of the file";
    }
    const std::uint64_t padded = len + ((align - (len % align)) % align);
    if (padded > size - body) {
      return "a chunk before the fmt chunk extends past the end of the file";
    }
    pos = body + padded;
  }
  return "no fmt chunk within the first 256 chunks";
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
  const auto expected = std::chrono::microseconds(long(int_part));
  // fmt::println(stderr, "{}", expected.count());

  // 1 microsecond
  const auto one_us = std::chrono::microseconds(1);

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

// TODO: merge get_s8(), get_u8(), get_s16(), get_s24(),
//       and get_float()
//       since the type conversion is doen in sf_read_float() anyway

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

  // setup vector for reading
  sf_count_t n_read;
  sf_count_t sz = static_cast<sf_count_t>(self->m_block_length) * 2;
  std::vector<float> buf(sz);

  // read float samples
  // Note: implicit conversion done in sf_read_float()
  n_read = sf_read_float(self->m_sfp, buf.data(), sz);
  if (n_read <= 0) {
    // finish reading.
    return false;
  }

  self->m_frames_read += static_cast<std::uint64_t>(n_read / 2);

  // setup iqsample
  samples->resize(n_read / 2);

  // copy to sample
  for (int i = 0; i < n_read / 2; i++) {
    float re = buf[2 * i];
    float im = buf[2 * i + 1];
    (*samples)[i] = IQSample(re, im);
  }

  return true;
}
