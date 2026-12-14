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
#include <array>
#include <cmath>
#include <functional>
#include <strings.h>

#include <fmt/format.h>

#include "ConfigParser.h"
#include "StderrLog.h"
#include "Utility.h"

namespace {

using Clock = std::chrono::steady_clock;
using spyserver::DeviceType;
using spyserver::MessageType;
using spyserver::Setting;
using spyserver::StreamFormat;
using spyserver::StreamType;

constexpr double default_target_rate = 384000.0;
// Zero-IF rule: an Airspy HF+ uses a low IF below this base rate and zero IF
// from it on; RTL-SDR is zero IF at every rate, Airspy R2/Mini never (they
// sample a real IF, and libairspy removes the DC before the conversion).
constexpr std::uint32_t zero_if_min_base_rate = 768000;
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
  const std::chrono::milliseconds left =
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
  cp.warn_unknown_keys(m, "SpyServer",
                       {"host", "port", "freq", "srate", "decimation", "format",
                        "gain", "dgain", "ifshift", "blklen", "timeout"});

  if (ConfigParser::map_type::const_iterator it = m.find("host");
      it != m.end()) {
    if (it->second.empty()) {
      m_error = "SpyServer: host= must not be empty";
      return false;
    }
    s.host = it->second;
  }

  if (ConfigParser::map_type::const_iterator it = m.find("port");
      it != m.end()) {
    int port = 0;
    if (!Utility::parse_int(it->second.c_str(), port) || port < 1 ||
        port > 65535) {
      m_error = fmt::format("SpyServer: invalid port: {}", it->second);
      return false;
    }
    s.port = std::to_string(port);
  }

  if (ConfigParser::map_type::const_iterator it = m.find("freq");
      it != m.end()) {
    int freq = 0;
    if (!Utility::parse_int(it->second.c_str(), freq, true) || freq <= 0) {
      m_error = fmt::format("SpyServer: invalid frequency: {}", it->second);
      return false;
    }
    s.frequency = static_cast<std::uint32_t>(freq);
  }

  if (ConfigParser::map_type::const_iterator it = m.find("srate");
      it != m.end()) {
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

  if (ConfigParser::map_type::const_iterator it = m.find("decimation");
      it != m.end()) {
    int decimation = 0;
    if (!Utility::parse_int(it->second.c_str(), decimation) || decimation < 0 ||
        decimation > 31) {
      m_error = fmt::format("SpyServer: invalid decimation: {}", it->second);
      return false;
    }
    s.decimation_given = true;
    s.decimation = static_cast<std::uint32_t>(decimation);
  }

  if (ConfigParser::map_type::const_iterator it = m.find("format");
      it != m.end()) {
    if (!parse_format(it->second, s.format)) {
      m_error = fmt::format("SpyServer: invalid format: {} (use auto, float, "
                            "int24, int16 or uint8)",
                            it->second);
      return false;
    }
    s.format_given = (s.format != 0);
  }

  if (ConfigParser::map_type::const_iterator it = m.find("gain");
      it != m.end()) {
    int gain = 0;
    if (!Utility::parse_int(it->second.c_str(), gain) || gain < 0) {
      m_error = fmt::format("SpyServer: invalid gain: {}", it->second);
      return false;
    }
    s.gain_given = true;
    s.gain = static_cast<std::uint32_t>(gain);
  }

  if (ConfigParser::map_type::const_iterator it = m.find("blklen");
      it != m.end()) {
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

  if (ConfigParser::map_type::const_iterator it = m.find("ifshift");
      it != m.end()) {
    const char *v = it->second.c_str();
    if (strcasecmp(v, "auto") == 0) {
      s.ifshift = IfShift::Auto;
    } else if (strcasecmp(v, "on") == 0) {
      s.ifshift = IfShift::On;
    } else if (strcasecmp(v, "off") == 0) {
      s.ifshift = IfShift::Off;
    } else {
      m_error = fmt::format(
          "SpyServer: invalid ifshift: {} (use auto, on or off)", it->second);
      return false;
    }
  }

  if (ConfigParser::map_type::const_iterator it = m.find("timeout");
      it != m.end()) {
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
  if (!m_tcp.connect(s.host, s.port, s.timeout, error, m_cancel_flag)) {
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
  if (!choose_decimation(s) || !choose_format(s) || !choose_iq_center(s) ||
      !check_frequency(m_iq_request)) {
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
      !send_setting(Setting::IqFrequency, m_iq_request, s.timeout) ||
      (m_gain_sent && !send_setting(Setting::Gain, m_gain, s.timeout))) {
    return false;
  }
  // The server's IQ center after IQ_FREQUENCY; a later CLIENT_SYNC from the
  // receive thread updates it.
  m_iq_frequency.store(m_iq_request);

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

  // With control the device center follows IQ_FREQUENCY, so any DC spike
  // the server leaves is at the station frequency; settle() does not warn
  // again.
  if (m_shift_off_warned) {
    fmt::println(stderr,
                 "WARNING: SpyServer: zero-IF server, but IQ rate {} Hz is "
                 "below {:.9g} Hz; the Fs/4 shift is off and the DC spike "
                 "may remain at the station frequency",
                 m_sample_rate, m_shift_min_rate);
  }

  m_devname = fmt::format("SpyServer {} at {}",
                          spyserver::device_type_name(m_info.device_type),
                          m_tcp.peer());
  return true;
}

bool SpyServerSource::handshake(std::chrono::milliseconds timeout) {
  const std::vector<std::uint8_t> hello = spyserver::encode_hello();
  TcpClient::Result r = m_tcp.write_all(hello.data(), hello.size(), timeout);
  if (r != TcpClient::Result::Ok) {
    m_error = "SpyServer: cannot send HELLO: " + result_text(r, m_tcp);
    return false;
  }

  // The server answers with DEVICE_INFO and CLIENT_SYNC; ignore any other
  // message until both have arrived. The deadline also holds for a server
  // that sends a large body slowly.
  const Clock::time_point deadline = Clock::now() + timeout;
  const std::function<TcpClient::Result(std::uint8_t *, std::size_t)>
      read_by_deadline = [&](std::uint8_t *dst, std::size_t len) {
        if (Clock::now() >= deadline) {
          return TcpClient::Result::Timeout;
        }
        return m_tcp.read_exact(dst, len, time_left(deadline), deadline,
                                m_cancel_flag);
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

  if (r == TcpClient::Result::Cancelled) {
    m_error = fmt::format("SpyServer: the handshake with {} was cancelled",
                          m_tcp.peer());
    return false;
  }
  const char *missing = !have_info && !have_sync ? "DEVICE_INFO and CLIENT_SYNC"
                        : !have_info             ? "DEVICE_INFO"
                                                 : "CLIENT_SYNC";
  m_error =
      fmt::format("SpyServer: {} not received from {} ({}; timeout={} "
                  "ms){}",
                  missing, m_tcp.peer(), result_text(r, m_tcp), timeout.count(),
                  r == TcpClient::Result::Closed
                      ? "; check host= and port=; the server may refuse "
                        "more clients, or it may have failed to open its "
                        "device (see the server's log)"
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

bool SpyServerSource::zero_if_server() const {
  const DeviceType type = static_cast<DeviceType>(m_info.device_type);
  if (type == DeviceType::RtlSdr) {
    return true;
  }
  return type != DeviceType::AirspyOne &&
         m_info.maximum_sample_rate >= zero_if_min_base_rate;
}

bool SpyServerSource::auto_shift_server() const {
  return zero_if_server() &&
         static_cast<DeviceType>(m_info.device_type) != DeviceType::AirspyHF;
}

bool SpyServerSource::choose_decimation(const Settings &s) {
  double target = get_target_rate();
  if (!(target > 0.0)) {
    target = default_target_rate;
  }
  // With the Fs/4 shift the station arrives at +Fs/4 and the spike, after
  // main()'s shift, at -Fs/4. At an IQ rate of twice the demodulator rate
  // -Fs/4 is the edge of the demodulator band, where the IF resampler
  // removes the spike; at a lower rate the spike stays inside that band
  // and the station's upper side reaches Fs/2.
  m_zero_if = zero_if_server();
  m_shift_off_warned = false;
  m_stage_skipped = false;
  const bool want_shift = s.ifshift == IfShift::On ||
                          (s.ifshift == IfShift::Auto && auto_shift_server());
  const double shift_rate = 2.0 * target;
  m_shift_min_rate = shift_rate;
  const double auto_target = want_shift ? shift_rate : target;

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
    // Automatic: the largest stage whose rate is at or above the target
    // (twice the target with the Fs/4 shift), or the highest allowed rate
    // if no stage reaches it. Among those stages, prefer one whose rate is
    // an integer: stage_rate() truncates MaximumSampleRate / 2^n, so a
    // stage with a fractional rate (92187.5 Hz from 1475000 Hz at stage
    // 4) would be resampled with a rate a few ppm off.
    bool found_exact = false;
    std::uint32_t n_exact = m_min_stage;
    for (std::uint32_t k = m_min_stage; k <= m_max_stage; ++k) {
      if (stage_rate(k) >= auto_target) {
        n = k;
        if (stage_rate_exact(k)) {
          n_exact = k;
          found_exact = true;
        }
      }
    }
    if (found_exact) {
      if (n != n_exact) {
        // Reported by print_specific_parms(): the stage the rule would
        // take without the preference.
        m_skipped_stage = n;
        m_stage_skipped = true;
      }
      n = n_exact;
    }
  }

  m_decimation = n;
  m_sample_rate = stage_rate(n);
  m_fs4_shift = want_shift && m_sample_rate >= shift_rate;
  if (want_shift && !m_fs4_shift) {
    if (s.ifshift == IfShift::On) {
      m_error = fmt::format("SpyServer: ifshift=on needs an IQ rate of at "
                            "least {:.9g} Hz; the IQ rate is {} Hz; valid "
                            "rates (Hz): {}",
                            shift_rate, m_sample_rate, valid_rates());
      return false;
    }
    // Warned at the end of configure_session(), with control only.
    m_shift_off_warned = m_sync.can_control != 0;
  }
  // Fs/4 in integer Hz; for a rate that is not a multiple of 4 the IQ
  // center is off by less than 1 Hz, which the demodulators absorb.
  m_shift_hz = m_fs4_shift ? m_sample_rate / 4u : 0u;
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
    // int16 needs half the network rate of float.
    m_format = static_cast<std::uint32_t>(StreamFormat::Int16);
  }
  m_format_given = (forced == 0 && s.format_given);
  return true;
}

bool SpyServerSource::choose_iq_center(const Settings &s) {
  m_confFreq = s.frequency;
  if (s.frequency <= m_shift_hz) {
    m_error = fmt::format(
        "SpyServer: freq={} is too low for the Fs/4 shift at IQ rate {} Hz "
        "(ifshift=off disables the shift)",
        s.frequency, m_sample_rate);
    return false;
  }
  m_iq_request = s.frequency - m_shift_hz;
  return true;
}

std::string SpyServerSource::request_text() const {
  if (m_shift_hz == 0) {
    return fmt::format("freq={}", m_confFreq);
  }
  return fmt::format("freq={} - Fs/4 = {}", m_confFreq, m_iq_request);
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
        "SpyServer: {} is outside the server's IQ center frequency range "
        "{} to {} Hz",
        request_text(), m_sync.minimum_iq_center_frequency,
        m_sync.maximum_iq_center_frequency);
    return false;
  }
  if (outside_device) {
    m_error = fmt::format(
        "SpyServer: {} is outside the device frequency range {} to {} Hz",
        request_text(), m_info.minimum_frequency, m_info.maximum_frequency);
    return false;
  }
  return true;
}

bool SpyServerSource::send_setting(Setting setting, std::uint32_t value,
                                   std::chrono::milliseconds timeout) {
  const std::array<std::uint8_t, spyserver::setting_command_size> command =
      spyserver::encode_setting(setting, value);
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
               "SpyServer: IQ rate {} Hz ({} Hz / 2^{}), format {}{}, "
               "block {} samples",
               m_sample_rate, m_info.maximum_sample_rate, m_decimation,
               spyserver::stream_format_name(m_format),
               m_info.forced_iq_format != 0 ? " (forced by the server)" : "",
               m_block_length);
  if (m_stage_skipped) {
    fmt::println(stderr,
                 "SpyServer: decimation {} ({} Hz) skipped, its rate is not "
                 "an integer; decimation={} selects it",
                 m_skipped_stage,
                 static_cast<double>(m_info.maximum_sample_rate) /
                     static_cast<double>(std::uint64_t{1} << m_skipped_stage),
                 m_skipped_stage);
  }
  if (m_gain_sent) {
    fmt::println(stderr, "SpyServer: gain index {} (0 to {})", m_gain,
                 m_info.maximum_gain_index);
  } else {
    spyserver::ClientSync sync;
    {
      std::lock_guard<std::mutex> lock(m_state_mutex);
      sync = m_sync;
    }
    fmt::println(stderr, "SpyServer: gain index {} (set by the server{})",
                 sync.gain, sync.can_control ? "" : "; control not allowed");
  }
  if (m_fs4_shift) {
    fmt::println(stderr,
                 "SpyServer: {} server (base rate {} Hz); Fs/4 shift on, IQ "
                 "center {} Hz",
                 m_zero_if ? "zero-IF" : "low-IF", m_info.maximum_sample_rate,
                 m_iq_request);
  } else {
    // A zero-IF HF+ server is the only zero-IF case without the shift by
    // default; say so, since the README describes the trade-off.
    const bool hf_default = m_zero_if && !auto_shift_server();
    fmt::println(
        stderr, "SpyServer: {} server (base rate {} Hz); Fs/4 shift off{}",
        m_zero_if ? "zero-IF" : "low-IF", m_info.maximum_sample_rate,
        hf_default ? " (Airspy HF+: no shift by default; ifshift=on enables it)"
                   : "");
  }
  if (m_receive_buffer > 0) {
    fmt::println(stderr, "SpyServer: socket receive buffer {} bytes",
                 m_receive_buffer);
  }
}

bool SpyServerSource::start(DataBuffer<IQSample> *buf,
                            std::atomic_bool *stop_flag) {
  // Check before assigning: a running thread reads m_buf and m_stop_flag.
  if (m_thread) {
    m_error = "SpyServer: source thread already started";
    return false;
  }
  if (!m_tcp.is_open() || m_sample_rate == 0 || m_block_length == 0) {
    m_error = "SpyServer: not configured";
    return false;
  }
  m_buf = buf;
  m_stop_flag = stop_flag;

  m_pending.clear();
  m_pending.reserve(m_block_length);
  // --realtime: the receive thread is the producer; one block per period.
  make_producer("SpyServer", static_cast<double>(m_block_length) /
                                 static_cast<double>(m_sample_rate));

  // Enable streaming only now: main() spends time between configure() and
  // start() building the resamplers and the audio output.
  if (!send_setting(Setting::StreamingEnabled, 1, m_timeout)) {
    if (m_producer) {
      m_producer->mark_ready();
    }
    return false;
  }
  try {
    m_thread = std::make_unique<std::thread>(&SpyServerSource::run, this);
  } catch (const std::exception &e) {
    m_error =
        fmt::format("SpyServer: cannot start the receive thread: {}", e.what());
    if (m_producer) {
      m_producer->mark_ready();
    }
    return false;
  }
  return true;
}

void SpyServerSource::fail(const std::string &message) {
  fail_from_thread(message);
}

void SpyServerSource::run() {
  if (m_producer) {
    m_producer->apply_self("source thread");
    m_producer->mark_ready();
    m_producer->tick();
  }

  spyserver::ClientSync prev;
  {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    prev = m_sync;
  }
  try {
    receive_loop(prev);
  } catch (const std::exception &e) {
    fail(std::string("SpyServer: receive thread: ") + e.what());
  } catch (...) {
    fail("SpyServer: receive thread: unknown exception");
  }

  // Wake a consumer blocked in DataBuffer::pull(), so that the main loop
  // ends also when the server closes the connection.
  if (m_buf) {
    m_buf->push_end();
  }
}

// The hint for an explicit float or int24 format when no IQ samples have
// arrived at all.
std::string SpyServerSource::no_data_hint(bool got_samples) const {
  if (!got_samples && m_format_given &&
      (m_format == static_cast<std::uint32_t>(StreamFormat::Float) ||
       m_format == static_cast<std::uint32_t>(StreamFormat::Int24))) {
    return fmt::format("; if the server does not send {} IQ data, "
                       "try format=int16 or format=uint8",
                       spyserver::stream_format_name(m_format));
  }
  return std::string();
}

void SpyServerSource::receive_loop(spyserver::ClientSync &prev) {
  Clock::time_point last_tick = Clock::now();
  // Time of the last IQ message that carried samples (or of the start of the
  // loop or of settle()). Other messages reset the read timeout in TcpClient
  // but not this one, so a server that sends only PONG, CLIENT_SYNC or empty
  // IQ messages still fails after m_timeout.
  Clock::time_point last_samples = Clock::now();
  bool got_samples = false;
  std::uint8_t header[spyserver::message_header_size];

  for (;;) {
    // One message (header and body) must arrive within m_timeout of this
    // point. The idle timeout alone restarts with every received byte, so a
    // server that sends a message one byte at a time would keep the read
    // alive without end.
    const TcpClient::Deadline message_deadline = Clock::now() + m_timeout;
    TcpClient::Result r = m_tcp.read_exact(header, sizeof(header), m_timeout,
                                           message_deadline, m_stop_flag);
    spyserver::MessageHeader h;
    if (r == TcpClient::Result::Ok) {
      h = spyserver::parse_header(header);
      if (!spyserver::body_size_ok(h)) {
        fail(fmt::format("SpyServer: protocol error: message type {} with a "
                         "body of {} bytes (limit {} bytes)",
                         h.type(), h.body_size,
                         spyserver::max_message_body_size));
        break;
      }
      m_body.resize(h.body_size);
      if (h.body_size > 0) {
        r = m_tcp.read_exact(m_body.data(), m_body.size(), m_timeout,
                             message_deadline, m_stop_flag);
      }
    }

    if (r != TcpClient::Result::Ok) {
      // While stopping, any result is a normal end: the server may close
      // the connection at the same time.
      if (m_stopping.load() ||
          (m_stop_flag != nullptr && m_stop_flag->load())) {
        break;
      }
      switch (r) {
      case TcpClient::Result::Timeout: {
        fail(fmt::format("SpyServer: no data from the server for {} ms{}",
                         m_timeout.count(), no_data_hint(got_samples)));
        break;
      }
      case TcpClient::Result::Closed:
        fail("SpyServer: " + result_text(r, m_tcp));
        break;
      default:
        fail("SpyServer: receive error: " + result_text(r, m_tcp));
        break;
      }
      break;
    }

    const std::uint32_t type = h.type();
    if (spyserver::iq_sample_size(type) != 0) {
      // The server has processed every setting before it sends IQ data.
      if (!m_settled) {
        if (!settle(prev)) {
          break;
        }
        last_samples = Clock::now(); // settle() may have sent settings
      }
      if (!handle_iq(h)) {
        break;
      }
      if (m_body.size() >= spyserver::iq_sample_size(type)) {
        got_samples = true;
        last_samples = Clock::now();
      }
    } else if (type == static_cast<std::uint32_t>(MessageType::ClientSync)) {
      spyserver::ClientSync sync;
      if (!spyserver::parse_client_sync(m_body.data(), m_body.size(), sync)) {
        fail(fmt::format("SpyServer: protocol error: CLIENT_SYNC of {} bytes",
                         m_body.size()));
        break;
      }
      handle_client_sync(sync, prev);
      prev = sync;
      if (thread_failed()) {
        break;
      }
    }
    // Other message types (PONG, READ_SETTING, FFT, AF) are ignored.

    // Any message resets the read timeout above, so check separately that IQ
    // samples keep arriving.
    if (Clock::now() - last_samples > m_timeout) {
      fail(fmt::format("SpyServer: no IQ samples from the server for {} ms{}",
                       m_timeout.count(), no_data_hint(got_samples)));
      break;
    }

    if (m_producer) {
      const Clock::time_point now = Clock::now();
      if (now - last_tick >= std::chrono::milliseconds(100)) {
        m_producer->tick();
        last_tick = now;
      }
    }
  }
}

bool SpyServerSource::handle_iq(const spyserver::MessageHeader &h) {
  const std::uint32_t type = h.type();
  if (!spyserver::iq_body_valid(type, m_body.size())) {
    fail(fmt::format("SpyServer: protocol error: IQ message type {} with a "
                     "body of {} bytes",
                     type, m_body.size()));
    return false;
  }
  const std::size_t sample_size = spyserver::iq_sample_size(type);
  const std::size_t count = m_body.size() / sample_size;
  m_iq_messages.fetch_add(1, std::memory_order_relaxed);
  const Clock::time_point arrival = Clock::now();
  if (!m_have_first_iq) {
    m_have_first_iq = true;
    m_first_iq = arrival;
  }

  // Sequence numbers count IQ messages; a gap means lost messages. The
  // difference is taken modulo 2^32. The server chooses the numbers, so a
  // gap counts as loss only if it is plausible: at most max_sequence_gap
  // messages, and the samples they would carry (estimated with the size of
  // this message, or of the last non-empty one) must fit in what the server
  // could have sent since the first IQ message, plus one second. Anything else
  // is a reorder, a server restart or a hostile value, treated as a
  // resynchronization and not counted, so that it cannot add an absurd number
  // of dropped samples.
  constexpr std::uint32_t max_sequence_gap = 1000000;
  std::uint32_t lost_now = 0;
  if (count > 0) {
    m_last_count = count;
  }
  if (m_have_seq) {
    const std::uint32_t delta = h.sequence_number - m_expected_seq;
    const double budget =
        (std::chrono::duration<double>(arrival - m_first_iq).count() + 1.0) *
            static_cast<double>(m_sample_rate) -
        static_cast<double>(m_lost_samples_estimate);
    const double estimate =
        static_cast<double>(delta) * static_cast<double>(m_last_count);
    if (delta != 0 && delta <= max_sequence_gap && m_last_count > 0 &&
        estimate <= budget) {
      m_lost_samples_estimate += static_cast<std::uint64_t>(estimate);
      lost_now = delta;
      m_lost_messages.fetch_add(delta, std::memory_order_relaxed);
      m_gap_events.fetch_add(1, std::memory_order_relaxed);
      // An estimate: messages are assumed to be of equal size.
      m_dropped_samples.fetch_add(static_cast<std::uint64_t>(delta) *
                                      m_last_count,
                                  std::memory_order_relaxed);
      if (!m_in_gap_episode) {
        print_line(fmt::format(
            "SpyServer: IQ messages lost (sequence gap of {}); "
            "total lost messages = {}",
            delta, m_lost_messages.load(std::memory_order_relaxed)));
      }
      m_in_gap_episode = true;
    } else {
      m_in_gap_episode = false;
    }
  }
  m_have_seq = true;
  m_expected_seq = h.sequence_number + 1;

  if (!m_type_notice && type != spyserver::iq_message_type(m_format)) {
    m_type_notice = true;
    print_line(fmt::format(
        "SpyServer: the server sends {} IQ data instead of the "
        "requested {} format; decoding as sent",
        spyserver::stream_format_name(
            type - static_cast<std::uint32_t>(MessageType::IqUint8) +
            static_cast<std::uint32_t>(StreamFormat::Uint8)),
        spyserver::stream_format_name(m_format)));
  }

  // Rate check: over the first 2 seconds after the first IQ message,
  // compare the received rate with the expected one. SET_SETTING has no
  // reply, so this detects a decimation the server did not apply. Lost
  // messages count as received, so that a lossy link does not look slow.
  // A stall shorter than the idle timeout can still give a low reading.
  // An empty message carries no samples and is skipped (it would only
  // start the clock or give a reading of 0 Hz).
  if (!m_rate_checked && count > 0) {
    const Clock::time_point now = arrival;
    if (!m_rate_started) {
      m_rate_started = true;
      m_rate_start = now;
      m_rate_samples = 0;
    } else {
      m_rate_samples += (static_cast<std::uint64_t>(lost_now) + 1) * count;
      const double elapsed =
          std::chrono::duration<double>(now - m_rate_start).count();
      if (elapsed >= 2.0) {
        m_rate_checked = true;
        const double measured = static_cast<double>(m_rate_samples) / elapsed;
        const double expected = static_cast<double>(m_sample_rate);
        if (std::fabs(measured - expected) > 0.05 * expected) {
          print_line(fmt::format(
              "WARNING: SpyServer: the server delivers about {:.0f} "
              "Hz, expected {} Hz",
              measured, m_sample_rate));
        }
      }
    }
  }

  // Convert into fixed-length blocks; main() expects blocks of a constant
  // length. A long message produces several blocks.
  const bool is_float =
      type == static_cast<std::uint32_t>(MessageType::IqFloat);
  const std::uint8_t *body = m_body.data();
  std::size_t done = 0;
  while (done < count) {
    const std::size_t space = m_block_length - m_pending.size();
    const std::size_t n = std::min(space, count - done);
    const std::size_t old_size = m_pending.size();
    m_pending.resize(old_size + n);
    IQSample *out = m_pending.data() + old_size;
    spyserver::convert_iq(type, body + done * sample_size, n * sample_size,
                          out);
    if (is_float) {
      // A misbehaving server must not feed NaN or Inf to the filters. This
      // check needs a build without -ffinite-math-only (see CLAUDE.md on
      // -ffast-math).
      std::size_t bad = 0;
      for (std::size_t i = 0; i < n; ++i) {
        if (!std::isfinite(out[i].real()) || !std::isfinite(out[i].imag())) {
          out[i] = IQSample(0, 0);
          ++bad;
        }
      }
      if (bad > 0) {
        m_nonfinite_samples.fetch_add(bad, std::memory_order_relaxed);
        if (!m_nonfinite_notice) {
          m_nonfinite_notice = true;
          print_line("WARNING: SpyServer: the server sent NaN or infinite "
                     "IQ samples; replaced with zero");
        }
      }
    }
    done += n;
    if (m_pending.size() == m_block_length) {
      if (m_buf) {
        m_buf->push(std::move(m_pending));
      }
      m_pending = IQSampleVector();
      m_pending.reserve(m_block_length);
    }
  }
  return true;
}

void SpyServerSource::handle_client_sync(const spyserver::ClientSync &sync,
                                         const spyserver::ClientSync &prev) {
  {
    std::lock_guard<std::mutex> lock(m_state_mutex);
    m_sync = sync;
  }
  // Before the first IQ message, a CLIENT_SYNC answers one of the settings
  // that configure() sent. A real server sent one after STREAMING_MODE or
  // IQ_FORMAT (with the window of decimation 0: the device center alone)
  // and one after IQ_DECIMATION, but none after IQ_FREQUENCY, so their IQ
  // centers and windows describe intermediate states. Only record it;
  // settle() checks the last one when the first IQ message arrives.
  if (!m_settled) {
    return;
  }
  const bool center_changed =
      sync.device_center_frequency != prev.device_center_frequency ||
      sync.iq_center_frequency != prev.iq_center_frequency;
  const bool window_changed =
      sync.minimum_iq_center_frequency != prev.minimum_iq_center_frequency ||
      sync.maximum_iq_center_frequency != prev.maximum_iq_center_frequency;
  if (center_changed || sync.can_control != prev.can_control) {
    print_line(fmt::format(
        "SpyServer: device center {} Hz, IQ center {} Hz, control {}",
        sync.device_center_frequency, sync.iq_center_frequency,
        sync.can_control ? "allowed" : "not allowed"));
  }
  if (sync.iq_center_frequency != 0) {
    m_iq_frequency.store(sync.iq_center_frequency);
  }

  const std::uint32_t requested = m_iq_request;
  if (sync.iq_center_frequency == requested) {
    m_freq_resends = 0;
  } else {
    const bool in_window = sync.maximum_iq_center_frequency == 0 ||
                           (requested >= sync.minimum_iq_center_frequency &&
                            requested <= sync.maximum_iq_center_frequency);
    // At most this many requests in a row that the server does not
    // follow, so that two controlling clients do not retune forever.
    constexpr unsigned max_freq_resends = 3;
    if (in_window && sync.can_control && m_freq_resends < max_freq_resends) {
      // Ask again, once per change, so that a server answering with the
      // same other value does not cause a loop.
      if (sync.iq_center_frequency != prev.iq_center_frequency) {
        ++m_freq_resends;
        const std::array<std::uint8_t, spyserver::setting_command_size>
            command =
                spyserver::encode_setting(Setting::IqFrequency, requested);
        // A short timeout: stop() waits for this write to finish.
        const TcpClient::Result r = m_tcp.write_all(
            command.data(), command.size(),
            std::min(m_timeout, std::chrono::milliseconds(1000)));
        if (r != TcpClient::Result::Ok && !m_stopping.load()) {
          fail("SpyServer: cannot send setting IQ_FREQUENCY: " +
               result_text(r, m_tcp));
          return;
        }
      }
    } else if (in_window && sync.can_control) {
      if (!m_resend_notice) {
        m_resend_notice = true;
        print_line(fmt::format(
            "WARNING: SpyServer: another client keeps changing the "
            "frequency; no longer requesting {} Hz; receiving at {} Hz",
            request_text(), sync.iq_center_frequency));
      }
    } else if (in_window) {
      if (center_changed || sync.can_control != prev.can_control) {
        print_line(fmt::format(
            "WARNING: SpyServer: the server does not allow control; "
            "receiving at {} Hz instead of {} Hz",
            sync.iq_center_frequency, request_text()));
      }
    } else if (center_changed || window_changed) {
      // Another client moved the device; keep streaming (stopping would
      // let any other client end this session), but warn.
      print_line(fmt::format(
          "WARNING: SpyServer: {} Hz is outside the server's "
          "IQ center range {} to {} Hz; receiving at {} Hz",
          request_text(), sync.minimum_iq_center_frequency,
          sync.maximum_iq_center_frequency, sync.iq_center_frequency));
    }
  }
  if (center_changed) {
    warn_dc_spike(sync);
  }
}

bool SpyServerSource::settle(spyserver::ClientSync &prev) {
  m_settled = true;
  const std::uint32_t requested = m_iq_request;
  if (prev.can_control == 0) {
    // Without control the device center stays, and the last CLIENT_SYNC
    // gives the window for this client's decimation. The handshake window
    // that check_frequency() used describes the server before the
    // settings and can be wider.
    const std::uint32_t lo = prev.minimum_iq_center_frequency;
    const std::uint32_t hi = prev.maximum_iq_center_frequency;
    if (hi != 0 && (requested < lo || requested > hi)) {
      fail(fmt::format("SpyServer: {} is outside the server's IQ center "
                       "frequency range {} to {} Hz at {} Hz; the server does "
                       "not allow control (device center {} Hz)",
                       request_text(), lo, hi, m_sample_rate,
                       prev.device_center_frequency));
      return false;
    }
    if (hi != 0) {
      print_line(fmt::format("SpyServer: control not allowed: device center "
                             "{} Hz; the IQ center can be {} to {} Hz at {} Hz",
                             prev.device_center_frequency, lo, hi,
                             m_sample_rate));
    }
  }
  // No CLIENT_SYNC follows IQ_FREQUENCY, so take the request as the IQ
  // center; a later CLIENT_SYNC that reports another center is a change.
  // With control the window is not checked, and the server tunes the
  // device center to IQ_FREQUENCY, also without a CLIENT_SYNC: a real
  // HF+ server reported device center = IQ center = freq in the next
  // CLIENT_SYNC, sent only when another client connected.
  prev.iq_center_frequency = requested;
  if (prev.can_control != 0) {
    prev.device_center_frequency = requested;
  }
  // With control and the Fs/4 shift wanted but off (IQ rate too low),
  // configure() already warned that the spike may be at the station
  // frequency.
  if (prev.can_control == 0 || !m_shift_off_warned) {
    warn_dc_spike(prev);
  }
  return true;
}

void SpyServerSource::warn_dc_spike(const spyserver::ClientSync &sync) const {
  // A low-IF server has no DC spike of note: Airspy R2 and Mini sample a
  // real IF and libairspy removes the DC before converting it to IQ; the
  // HF+ uses a low IF below 768000 Hz. At zero-IF rates libairspyhf
  // removes the DC and leaves only a small residue at +5 kHz, so HF+
  // servers are skipped at every rate: the servers checked are those that
  // get the Fs/4 shift by default (auto_shift_server()).
  if (!auto_shift_server() || sync.device_center_frequency == 0 ||
      sync.iq_center_frequency == 0) {
    return;
  }
  // The station is at the IQ center plus the Fs/4 shift; the spike is at
  // the device center.
  const std::int64_t station =
      static_cast<std::int64_t>(sync.iq_center_frequency) + m_shift_hz;
  const std::int64_t offset =
      static_cast<std::int64_t>(sync.device_center_frequency) - station;
  if (offset > -5000 && offset < 5000) {
    print_line(fmt::format("WARNING: SpyServer: the device center is {} Hz "
                           "from the station frequency {} Hz; the DC spike "
                           "may fall inside the audio passband",
                           offset < 0 ? -offset : offset, station));
  }
}

void SpyServerSource::print_line(const std::string &text) const {
  // Called from the receive thread only. A server controls how often most of
  // these messages occur (CLIENT_SYNC changes, sequence gaps), so at most
  // max_lines_per_second lines are printed per second; the others are
  // counted and reported by the first line of the next second, or by stop().
  constexpr unsigned max_lines_per_second = 5;
  const Clock::time_point now = Clock::now();
  if (m_print_window_start == Clock::time_point{} ||
      now - m_print_window_start >= std::chrono::seconds(1)) {
    m_print_window_start = now;
    m_print_in_window = 0;
    if (m_print_suppressed > 0) {
      StderrLog::println("{}SpyServer: {} messages suppressed",
                         m_status_line ? "\n" : "", m_print_suppressed);
      m_print_suppressed = 0;
      ++m_print_in_window;
    }
  }
  if (m_print_in_window >= max_lines_per_second) {
    ++m_print_suppressed;
    return;
  }
  ++m_print_in_window;
  StderrLog::println("{}{}", m_status_line ? "\n" : "", text);
}

bool SpyServerSource::stop() {
  if (!m_thread) {
    m_tcp.shutdown();
    m_tcp.close();
    return true;
  }
  m_stopping.store(true);
  if (m_producer) {
    m_producer->check(); // last check while the thread still runs
  }
  // Best effort, and before shutdown(): after it, nothing more is sent.
  const std::array<std::uint8_t, spyserver::setting_command_size> command =
      spyserver::encode_setting(Setting::StreamingEnabled, 0);
  // try_write_all(): the receive thread may be inside a write (IQ_FREQUENCY
  // resend) for up to a second; do not wait for it, as shutdown() ends it.
  (void)m_tcp.try_write_all(command.data(), command.size(),
                            std::chrono::milliseconds(100));
  m_tcp.shutdown(); // wakes the receive thread
  m_thread->join();
  m_thread.reset();
  m_tcp.close();

  collect_thread_error();
  if (m_print_suppressed > 0) {
    fmt::println(stderr, "SpyServer: {} messages suppressed",
                 m_print_suppressed);
    m_print_suppressed = 0;
  }
  const std::uint64_t gaps = m_gap_events.load();
  const std::uint64_t nonfinite = m_nonfinite_samples.load();
  if (gaps > 0 || nonfinite > 0) {
    fmt::println(stderr,
                 "SpyServer: {} IQ messages, {} sequence gaps, {} messages "
                 "lost, {} non-finite samples replaced",
                 m_iq_messages.load(), gaps, m_lost_messages.load(), nonfinite);
  }
  return true;
}
