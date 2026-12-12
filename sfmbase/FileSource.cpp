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

#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fmt/format.h>
#include <memory>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

#include "ConfigParser.h"
#include "FileSource.h"
#include "IfResampler.h"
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
  // block, and SIGINT cannot interrupt it. Accept regular files only, checked
  // on the opened descriptor (no stat/open race). A pipe or a device could
  // also stall a read and then hang stop() in join().
  const int fd = ::open(m_devname.c_str(), O_RDONLY | O_NONBLOCK);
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

  // Open sndfile; SF_TRUE hands the descriptor to libsndfile, which closes it
  // also when sf_open_fd() fails.
  m_sfp = sf_open_fd(fd, SFM_READ, &m_sfinfo, SF_TRUE);
  if (m_sfp == nullptr) {
    // Set m_error and return false if sf_open_fd is failed.
    m_error = "Failed to open ";
    m_error += m_devname + " : " + sf_strerror(m_sfp);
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
    m_thread = std::make_unique<std::thread>(run);
    return true;
  } else {
    m_error = "Source thread already started";
    return false;
  }
}

bool FileSource::stop() {
  // Terminate thread.
  if (m_thread) {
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
  while (!self->m_stop_flag->load()) {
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
