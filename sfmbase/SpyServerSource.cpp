// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2026 Kenji Rikitake, JJ1BDX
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

#include "SpyServerSource.h"

#include <algorithm>
#include <strings.h>

#include <fmt/format.h>

#include "ConfigParser.h"
#include "Utility.h"

namespace {

using Clock = std::chrono::steady_clock;
using spyserver::DeviceType;
using spyserver::MessageType;
using spyserver::Setting;
using spyserver::StreamFormat;
using spyserver::StreamType;

constexpr double default_target_rate = 384000.0;
constexpr std::uint32_t max_credible_sample_rate = 1000000000;
constexpr int max_timeout_ms = 600000;
constexpr std::size_t min_receive_buffer = 256 * 1024;
constexpr std::size_t max_receive_buffer = 4 * 1024 * 1024;

std::string version_string(std::uint32_t id) {
  return fmt::format("{}.{}.{}", id >> 24, (id >> 16) & 0xffu, id & 0xffffu);
}

// Describe a failed TcpClient operation.
std::string result_text(TcpClient::Result r, const TcpClient &tcp) {
  switch (r) {
  case TcpClient::Result::Ok:
    return "no error";
  case TcpClient::Result::Timeout:
    return "timed out";
  case TcpClient::Result::Closed: {
    const std::string e = tcp.last_error();
    return e.empty() ? "connection closed by the server"
                     : "connection closed by the server (" + e + ")";
  }
  case TcpClient::Result::Cancelled:
    return "cancelled";
  case TcpClient::Result::Error:
    return tcp.last_error();
  }
  return "unknown error";
}

const char *setting_name(Setting setting) {
  switch (setting) {
  case Setting::StreamingMode:
    return "STREAMING_MODE";
  case Setting::StreamingEnabled:
    return "STREAMING_ENABLED";
  case Setting::Gain:
    return "GAIN";
  case Setting::IqFormat:
    return "IQ_FORMAT";
  case Setting::IqFrequency:
    return "IQ_FREQUENCY";
  case Setting::IqDecimation:
    return "IQ_DECIMATION";
  case Setting::IqDigitalGain:
    return "IQ_DIGITAL_GAIN";
  }
  return "unknown";
}

// Parse a format= value; returns false if it is not a known name.
// auto gives 0.
bool parse_format(const std::string &text, std::uint32_t &format) {
  struct Name {
    const char *name;
    StreamFormat format;
  };
  static const Name names[] = {
      {"auto", StreamFormat::Invalid}, {"float", StreamFormat::Float},
      {"int24", StreamFormat::Int24},  {"int16", StreamFormat::Int16},
      {"uint8", StreamFormat::Uint8},
  };
  for (const Name &n : names) {
    if (strcasecmp(text.c_str(), n.name) == 0) {
      format = static_cast<std::uint32_t>(n.format);
      return true;
    }
  }
  return false;
}

// Return the time left until deadline, at least 1 ms.
std::chrono::milliseconds time_left(Clock::time_point deadline) {
  const auto left =
      std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
  return std::max(left, std::chrono::milliseconds(1));
}

} // namespace

// class SpyServerSource

SpyServerSource::SpyServerSource(int dev_index) {
  if (dev_index != 0) {
    m_error = "SpyServer: device index must be 0";
  }
}

SpyServerSource::~SpyServerSource() { stop(); }

void SpyServerSource::get_device_names(std::vector<std::string> &devices) {
  devices.push_back("SpyServer (set host= and port= with -c)");
}

std::uint32_t SpyServerSource::get_sample_rate() const { return m_sample_rate; }

std::uint32_t SpyServerSource::get_frequency() const {
  return m_iq_frequency.load();
}

bool SpyServerSource::parse_configuration(const std::string &text,
                                          Settings &s) {
  ConfigParser cp;
  ConfigParser::map_type m;
  cp.parse_config_string(text, m);

  if (auto it = m.find("host"); it != m.end()) {
    if (it->second.empty()) {
      m_error = "SpyServer: host= must not be empty";
      return false;
    }
    s.host = it->second;
  }

  if (auto it = m.find("port"); it != m.end()) {
    int port = 0;
    if (!Utility::parse_int(it->second.c_str(), port) || port < 1 ||
        port > 65535) {
      m_error = fmt::format("SpyServer: invalid port: {}", it->second);
      return false;
    }
    s.port = std::to_string(port);
  }

  if (auto it = m.find("freq"); it != m.end()) {
    int freq = 0;
    if (!Utility::parse_int(it->second.c_str(), freq, true) || freq <= 0) {
      m_error = fmt::format("SpyServer: invalid frequency: {}", it->second);
      return false;
    }
    s.frequency = static_cast<std::uint32_t>(freq);
  }

  if (auto it = m.find("srate"); it != m.end()) {
    if (strcasecmp(it->second.c_str(), "list") == 0) {
      s.srate_list = true;
    } else {
      int srate = 0;
      if (!Utility::parse_int(it->second.c_str(), srate, true) || srate <= 0) {
        m_error = fmt::format("SpyServer: invalid sample rate: {}", it->second);
        return false;
      }
      s.srate_given = true;
      s.srate = static_cast<std::uint32_t>(srate);
    }
  }

  if (auto it = m.find("decimation"); it != m.end()) {
    int decimation = 0;
    if (!Utility::parse_int(it->second.c_str(), decimation) || decimation < 0 ||
        decimation > 31) {
      m_error = fmt::format("SpyServer: invalid decimation: {}", it->second);
      return false;
    }
    s.decimation_given = true;
    s.decimation = static_cast<std::uint32_t>(decimation);
  }

  if (auto it = m.find("format"); it != m.end()) {
    if (!parse_format(it->second, s.format)) {
      m_error = fmt::format("SpyServer: invalid format: {} (use auto, float, "
                            "int24, int16 or uint8)",
                            it->second);
      return false;
    }
    s.format_given = (s.format != 0);
  }

  if (auto it = m.find("gain"); it != m.end()) {
    int gain = 0;
    if (!Utility::parse_int(it->second.c_str(), gain) || gain < 0) {
      m_error = fmt::format("SpyServer: invalid gain: {}", it->second);
      return false;
    }
    s.gain_given = true;
    s.gain = static_cast<std::uint32_t>(gain);
  }

  if (auto it = m.find("blklen"); it != m.end()) {
    int blklen = 0;
    if (!Utility::parse_int(it->second.c_str(), blklen, true) || blklen <= 0) {
      m_error = fmt::format("SpyServer: invalid block length: {}", it->second);
      return false;
    }
    s.blklen_given = true;
    s.blklen = static_cast<std::size_t>(blklen);
  }

  if (m.find("dgain") != m.end()) {
    fmt::println(stderr,
                 "WARNING: SpyServer: dgain= is not implemented; ignored");
  }

  if (auto it = m.find("timeout"); it != m.end()) {
    int timeout = 0;
    if (!Utility::parse_int(it->second.c_str(), timeout) || timeout <= 0 ||
        timeout > max_timeout_ms) {
      m_error = fmt::format("SpyServer: invalid timeout: {} (1 to {} ms)",
                            it->second, max_timeout_ms);
      return false;
    }
    s.timeout = std::chrono::milliseconds(timeout);
  }

  return true;
}

bool SpyServerSource::configure(const std::string &configuration) {
  if (!m_error.empty()) {
    return false;
  }
  if (m_tcp.is_open()) {
    m_error = "SpyServer: already configured";
    return false;
  }

  Settings s;
  if (!parse_configuration(configuration, s)) {
    return false;
  }
  m_timeout = s.timeout;

  std::string error;
  if (!m_tcp.connect(s.host, s.port, s.timeout, error)) {
    m_error = "SpyServer: " + error;
    return false;
  }
  if (!configure_session(s)) {
    m_tcp.close();
    return false;
  }
  return true;
}

bool SpyServerSource::configure_session(const Settings &s) {
  if (!handshake(s.timeout) || !validate_device_info()) {
    return false;
  }
  if (s.srate_list) {
    m_error = "SpyServer: available sample rates (Hz): " + valid_rates();
    return false;
  }
  if (!choose_decimation(s) || !choose_format(s) ||
      !check_frequency(s.frequency)) {
    return false;
  }

  // Gain is a server-side device setting; send it only when allowed.
  if (s.gain_given) {
    if (m_sync.can_control == 0) {
      fmt::println(stderr,
                   "WARNING: SpyServer: server does not allow gain control; "
                   "gain ignored");
    } else if (s.gain > m_info.maximum_gain_index) {
      m_error = fmt::format("SpyServer: gain={} is out of range (0 to {})",
                            s.gain, m_info.maximum_gain_index);
      return false;
    } else {
      m_gain_sent = true;
      m_gain = s.gain;
    }
  }

  // Block length: by default the largest power of two not above 1/100 of
  // the rate (5 to 10 ms per block within the clamp), within
  // [1024, 65536]; 65536 is the resampler limit.
  std::size_t blklen;
  if (s.blklen_given) {
    blklen = std::clamp(s.blklen, min_block_length, max_block_length);
    if (blklen != s.blklen) {
      fmt::println(stderr,
                   "WARNING: SpyServer: block length clamped to {} samples",
                   blklen);
    }
  } else {
    blklen = min_block_length;
    while (blklen * 2 <= m_sample_rate / 100 &&
           blklen * 2 <= max_block_length) {
      blklen *= 2;
    }
  }
  m_block_length = blklen;

  // Settings, in this order; STREAMING_ENABLED follows in start().
  if (!send_setting(Setting::StreamingMode,
                    static_cast<std::uint32_t>(StreamType::Iq), s.timeout) ||
      !send_setting(Setting::IqFormat, m_format, s.timeout) ||
      !send_setting(Setting::IqDecimation, m_decimation, s.timeout) ||
      !send_setting(Setting::IqFrequency, s.frequency, s.timeout) ||
      (m_gain_sent && !send_setting(Setting::Gain, m_gain, s.timeout))) {
    return false;
  }
  m_confFreq = s.frequency;
  // The server's IQ center after IQ_FREQUENCY; a later CLIENT_SYNC from the
  // receive thread updates it.
  m_iq_frequency.store(s.frequency);

  // At most 250 ms of data in the kernel buffer, within [256 KiB, 4 MiB],
  // covers stalls of the receive thread. Set after the handshake: on Linux
  // an explicit size disables receive buffer autotuning.
  const std::uint64_t bytes_per_second =
      static_cast<std::uint64_t>(m_sample_rate) *
      spyserver::iq_sample_size(spyserver::iq_message_type(m_format));
  const std::uint64_t request = std::clamp<std::uint64_t>(
      bytes_per_second / 4, min_receive_buffer, max_receive_buffer);
  m_receive_buffer = m_tcp.set_receive_buffer(static_cast<int>(request));
  if (m_receive_buffer == 0) {
    fmt::println(stderr,
                 "WARNING: SpyServer: cannot set the socket receive buffer");
  }

  m_devname = fmt::format("SpyServer {} at {}",
                          spyserver::device_type_name(m_info.device_type),
                          m_tcp.peer());
  return true;
}

bool SpyServerSource::handshake(std::chrono::milliseconds timeout) {
  const auto hello = spyserver::encode_hello();
  TcpClient::Result r = m_tcp.write_all(hello.data(), hello.size(), timeout);
  if (r != TcpClient::Result::Ok) {
    m_error = "SpyServer: cannot send HELLO: " + result_text(r, m_tcp);
    return false;
  }

  // The server answers with DEVICE_INFO and CLIENT_SYNC; ignore any other
  // message until both have arrived. The deadline also holds for a server
  // that sends a large body slowly.
  const auto deadline = Clock::now() + timeout;
  const auto read_by_deadline = [&](std::uint8_t *dst, std::size_t len) {
    if (Clock::now() >= deadline) {
      return TcpClient::Result::Timeout;
    }
    return m_tcp.read_exact(dst, len, time_left(deadline), deadline, nullptr);
  };

  bool have_info = false;
  bool have_sync = false;
  std::vector<std::uint8_t> body;
  while (!(have_info && have_sync)) {
    std::uint8_t header[spyserver::message_header_size];
    r = read_by_deadline(header, sizeof(header));
    if (r != TcpClient::Result::Ok) {
      break;
    }
    const spyserver::MessageHeader h = spyserver::parse_header(header);
    if (!spyserver::protocol_compatible(h.protocol_id)) {
      const std::uint32_t major = h.protocol_id >> 24;
      if (major >= 1 && major <= 9) {
        m_error = fmt::format(
            "SpyServer: server protocol version {} is not compatible with {}",
            version_string(h.protocol_id),
            version_string(spyserver::protocol_version));
      } else {
        m_error = fmt::format(
            "SpyServer: {} did not answer as a SpyServer (protocol ID "
            "0x{:08x}, expected {}); check host= and port=",
            m_tcp.peer(), h.protocol_id,
            version_string(spyserver::protocol_version));
      }
      return false;
    }
    if (!spyserver::body_size_ok(h)) {
      m_error = fmt::format(
          "SpyServer: protocol error: message body of {} bytes", h.body_size);
      return false;
    }
    m_server_protocol = h.protocol_id;
    body.resize(h.body_size);
    r = read_by_deadline(body.data(), body.size());
    if (r != TcpClient::Result::Ok) {
      break;
    }
    if (h.type() == static_cast<std::uint32_t>(MessageType::DeviceInfo)) {
      if (!spyserver::parse_device_info(body.data(), body.size(), m_info)) {
        m_error = fmt::format(
            "SpyServer: protocol error: DEVICE_INFO of {} bytes", body.size());
        return false;
      }
      have_info = true;
    } else if (h.type() ==
               static_cast<std::uint32_t>(MessageType::ClientSync)) {
      if (!spyserver::parse_client_sync(body.data(), body.size(), m_sync)) {
        m_error = fmt::format(
            "SpyServer: protocol error: CLIENT_SYNC of {} bytes", body.size());
        return false;
      }
      have_sync = true;
    }
  }
  if (have_info && have_sync) {
    return true;
  }

  const char *missing = !have_info && !have_sync ? "DEVICE_INFO and CLIENT_SYNC"
                        : !have_info             ? "DEVICE_INFO"
                                                 : "CLIENT_SYNC";
  m_error =
      fmt::format("SpyServer: {} not received from {} ({}; timeout={} "
                  "ms){}",
                  missing, m_tcp.peer(), result_text(r, m_tcp), timeout.count(),
                  r == TcpClient::Result::Closed
                      ? "; check host= and port=, or the server may "
                        "refuse more clients"
                      : "");
  return false;
}

bool SpyServerSource::validate_device_info() {
  if (m_info.device_type == static_cast<std::uint32_t>(DeviceType::Invalid)) {
    m_error = "SpyServer: the server reports no device";
    return false;
  }
  // No SpyServer device comes near 1 GHz; a larger value is not credible.
  if (m_info.maximum_sample_rate == 0 ||
      m_info.maximum_sample_rate > max_credible_sample_rate) {
    m_error = fmt::format(
        "SpyServer: the server reports an invalid maximum sample rate of {} Hz",
        m_info.maximum_sample_rate);
    return false;
  }
  // A shift by 32 or more is undefined, so at most 32 stages (0 to 31).
  if (m_info.decimation_stage_count == 0 ||
      m_info.decimation_stage_count > 32 ||
      m_info.minimum_iq_decimation >= m_info.decimation_stage_count) {
    m_error = fmt::format(
        "SpyServer: the server reports inconsistent decimation limits "
        "(stage count {}, minimum decimation {})",
        m_info.decimation_stage_count, m_info.minimum_iq_decimation);
    return false;
  }
  m_min_stage = m_info.minimum_iq_decimation;
  // DecimationStageCount is taken as an exclusive bound (to be verified with
  // a real server). Stages whose rate rounds to 0 Hz are not usable.
  m_max_stage = m_info.decimation_stage_count - 1;
  while (m_max_stage > m_min_stage && stage_rate(m_max_stage) == 0) {
    --m_max_stage;
  }
  if (stage_rate(m_min_stage) == 0) {
    m_error = "SpyServer: the server allows no usable sample rate";
    return false;
  }
  return true;
}

std::string SpyServerSource::valid_rates() const {
  std::string out;
  for (std::uint32_t n = m_min_stage; n <= m_max_stage; ++n) {
    if (!out.empty()) {
      out += ", ";
    }
    out += fmt::format("{} (decimation={})", stage_rate(n), n);
  }
  return out;
}

bool SpyServerSource::choose_decimation(const Settings &s) {
  double target = get_target_rate();
  if (!(target > 0.0)) {
    target = default_target_rate;
  }

  std::uint32_t n = m_min_stage;
  if (s.srate_given || s.decimation_given) {
    // An explicit choice has priority over the automatic one and is
    // accepted whenever it is a valid stage, also below the target rate.
    if (s.srate_given) {
      bool found = false;
      for (std::uint32_t k = m_min_stage; k <= m_max_stage; ++k) {
        if (stage_rate(k) == s.srate) {
          n = k;
          found = true;
          break;
        }
      }
      if (!found) {
        m_error = fmt::format(
            "SpyServer: srate={} is not valid; valid rates (Hz): {}", s.srate,
            valid_rates());
        return false;
      }
    }
    if (s.decimation_given) {
      if (s.decimation < m_min_stage || s.decimation > m_max_stage) {
        m_error = fmt::format(
            "SpyServer: decimation={} is not valid; valid decimation stages "
            "and rates (Hz): {}",
            s.decimation, valid_rates());
        return false;
      }
      if (s.srate_given && s.decimation != n) {
        m_error = fmt::format("SpyServer: srate={} and decimation={} "
                              "disagree; srate={} is decimation={}",
                              s.srate, s.decimation, s.srate, n);
        return false;
      }
      n = s.decimation;
    }
  } else {
    // Automatic: the largest stage whose rate is at or above the target,
    // or the highest allowed rate if no stage reaches it.
    for (std::uint32_t k = m_min_stage; k <= m_max_stage; ++k) {
      if (stage_rate(k) >= target) {
        n = k;
      }
    }
  }

  m_decimation = n;
  m_sample_rate = stage_rate(n);
  if (m_sample_rate < target) {
    fmt::println(stderr,
                 "WARNING: SpyServer: IQ rate {} Hz is below the {:.9g} Hz "
                 "demodulator rate; the IQ bandwidth is narrower than the "
                 "demodulator expects and IfResampler will upsample",
                 m_sample_rate, target);
  }
  return true;
}

bool SpyServerSource::choose_format(const Settings &s) {
  const std::uint32_t forced = m_info.forced_iq_format;
  if (forced != 0) {
    if (spyserver::iq_message_type(forced) == 0) {
      m_error = fmt::format("SpyServer: the server forces stream format {} "
                            "({}), which is not an IQ sample format",
                            forced, spyserver::stream_format_name(forced));
      return false;
    }
    if (s.format_given && s.format != forced) {
      fmt::println(stderr,
                   "WARNING: SpyServer: server forces IQ format {}; "
                   "format={} ignored",
                   spyserver::stream_format_name(forced),
                   spyserver::stream_format_name(s.format));
    }
    m_format = forced;
  } else if (s.format_given) {
    m_format = s.format;
  } else if (m_info.device_type ==
             static_cast<std::uint32_t>(DeviceType::RtlSdr)) {
    // The RTL-SDR ADC has 8 bits; a wider format adds no information.
    m_format = static_cast<std::uint32_t>(StreamFormat::Uint8);
  } else {
    m_format = static_cast<std::uint32_t>(StreamFormat::Float);
  }
  return true;
}

bool SpyServerSource::check_frequency(std::uint32_t frequency) {
  const bool outside_iq = m_sync.maximum_iq_center_frequency != 0 &&
                          (frequency < m_sync.minimum_iq_center_frequency ||
                           frequency > m_sync.maximum_iq_center_frequency);
  const bool outside_device =
      m_info.maximum_frequency != 0 && (frequency < m_info.minimum_frequency ||
                                        frequency > m_info.maximum_frequency);
  if (outside_iq) {
    m_error = fmt::format(
        "SpyServer: freq={} is outside the server's IQ center frequency range "
        "{} to {} Hz",
        frequency, m_sync.minimum_iq_center_frequency,
        m_sync.maximum_iq_center_frequency);
    return false;
  }
  if (outside_device) {
    m_error = fmt::format(
        "SpyServer: freq={} is outside the device frequency range {} to {} Hz",
        frequency, m_info.minimum_frequency, m_info.maximum_frequency);
    return false;
  }
  return true;
}

bool SpyServerSource::send_setting(Setting setting, std::uint32_t value,
                                   std::chrono::milliseconds timeout) {
  const auto command = spyserver::encode_setting(setting, value);
  const TcpClient::Result r =
      m_tcp.write_all(command.data(), command.size(), timeout);
  if (r != TcpClient::Result::Ok) {
    m_error = fmt::format("SpyServer: cannot send setting {}: {}",
                          setting_name(setting), result_text(r, m_tcp));
    return false;
  }
  return true;
}

void SpyServerSource::print_specific_parms() const {
  fmt::println(stderr, "SpyServer: {} serial {:08x}, protocol {}",
               spyserver::device_type_name(m_info.device_type),
               m_info.device_serial, version_string(m_server_protocol));
  fmt::println(stderr,
               "SpyServer: IQ rate {} Hz ({} Hz / 2^{}), format {}, "
               "block {} samples",
               m_sample_rate, m_info.maximum_sample_rate, m_decimation,
               spyserver::stream_format_name(m_format), m_block_length);
  if (m_gain_sent) {
    fmt::println(stderr, "SpyServer: gain index {} (0 to {})", m_gain,
                 m_info.maximum_gain_index);
  } else {
    fmt::println(stderr, "SpyServer: gain index {} (set by the server{})",
                 m_sync.gain,
                 m_sync.can_control ? "" : "; control not allowed");
  }
  if (m_receive_buffer > 0) {
    fmt::println(stderr, "SpyServer: socket receive buffer {} bytes",
                 m_receive_buffer);
  }
}

bool SpyServerSource::start(DataBuffer<IQSample> *buf,
                            std::atomic_bool *stop_flag) {
  m_buf = buf;
  m_stop_flag = stop_flag;
  m_error = "SpyServer: IQ streaming is not implemented yet";
  return false;
}

bool SpyServerSource::stop() {
  m_tcp.shutdown();
  m_tcp.close();
  return true;
}
