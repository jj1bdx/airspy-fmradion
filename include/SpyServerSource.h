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

#ifndef INCLUDE_SPYSERVERSOURCE_H
#define INCLUDE_SPYSERVERSOURCE_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Source.h"
#include "SpyServerProtocol.h"
#include "TcpClient.h"

/// IQ source that receives the IQ stream of an Airspy SpyServer over TCP.
/// Only the IQ stream is used; FFT and audio streams are not requested.
///
/// configure() connects, performs the handshake, validates the request
/// against the server's limits, and sends every setting except
/// STREAMING_ENABLED. The connect and the handshake end early when the
/// flag given with set_cancel_flag() becomes true. start() enables streaming
/// and starts a receive thread, which converts the IQ messages and pushes
/// blocks of a fixed length to the DataBuffer. The thread ends when the server
/// closes the connection or stalls, on a protocol error, when the stop flag is
/// set, or on stop(); it then marks the end of the buffer.
class SpyServerSource : public Source {
public:
  /// Performs no network access; there is one device, index 0.
  explicit SpyServerSource(int dev_index);

  /// Stop streaming and close the connection.
  virtual ~SpyServerSource() override;

  virtual bool configure(const std::string &configuration) override;

  /// Return the IQ sample rate in Hz: MaximumSampleRate >> decimation.
  virtual std::uint32_t get_sample_rate() const override;

  /// Return the IQ center frequency in Hz: the frequency sent in
  /// IQ_FREQUENCY, or the IQ center that the server last reported in a
  /// CLIENT_SYNC during streaming.
  virtual std::uint32_t get_frequency() const override;

  /// Return false when main() must apply the Fs/4 shift ("low IF" here
  /// means "no Fs/4 shift needed"). On a zero-IF server (see
  /// zero_if_server()) the device's DC spike is at the device center,
  /// which follows IQ_FREQUENCY. With the shift the source requests
  /// freq - Fs/4, with Fs the IQ rate, so that the station arrives at
  /// +Fs/4 and the spike is moved away by main(). By default the shift is
  /// on for zero-IF servers other than Airspy HF+ (see
  /// auto_shift_server()). Valid after configure(); ifshift= overrides
  /// the default.
  virtual bool is_low_if() const override { return !m_fs4_shift; }

  virtual void print_specific_parms() const override;

  virtual bool start(DataBuffer<IQSample> *buf,
                     std::atomic_bool *stop_flag) override;

  /// Stop streaming, join the receive thread and close the connection.
  /// After a failure in the thread, error() returns its message once stop()
  /// has returned, and operator bool is false. Idempotent.
  virtual bool stop() override;

  /// A failure in the receive thread becomes visible here only after
  /// stop(), which joins the thread and moves the message into m_error.
  virtual operator bool() const override { return m_error.empty(); }

  /// One generic entry: there is no server enumeration.
  static void get_device_names(std::vector<std::string> &devices);

private:
  /// The ifshift= key: Auto follows auto_shift_server() (see is_low_if()).
  enum class IfShift { Auto, On, Off };

  /// Values parsed from the configuration string.
  struct Settings {
    std::string host = "127.0.0.1";
    std::string port = "5555";
    std::uint32_t frequency = 100000000;
    bool srate_list = false; // srate=list: report the valid rates
    bool srate_given = false;
    std::uint32_t srate = 0;
    bool decimation_given = false;
    std::uint32_t decimation = 0;
    bool format_given = false; // an explicit format other than auto
    std::uint32_t format = 0;  // spyserver::StreamFormat value, 0 for auto
    bool gain_given = false;
    std::uint32_t gain = 0;
    bool blklen_given = false;
    std::size_t blklen = 0;
    std::chrono::milliseconds timeout{5000};
    IfShift ifshift = IfShift::Auto;
  };

  bool parse_configuration(const std::string &text, Settings &s);
  /// The part of configure() after connect(); the caller closes the
  /// connection when it returns false.
  bool configure_session(const Settings &s);
  bool handshake(std::chrono::milliseconds timeout);
  bool validate_device_info();
  bool choose_decimation(const Settings &s);
  bool choose_format(const Settings &s);
  /// Set m_confFreq and m_iq_request (freq, or freq - Fs/4 with the shift).
  bool choose_iq_center(const Settings &s);
  bool check_frequency(std::uint32_t frequency);
  /// True for a zero-IF server: an RTL-SDR, or a base rate of 768000 Hz or
  /// higher except Airspy R2/Mini (which sample a real IF).
  bool zero_if_server() const;
  /// True when ifshift=auto turns the Fs/4 shift on: a zero-IF server
  /// other than Airspy HF+. libairspyhf removes the DC at zero-IF rates and
  /// leaves only a small residue, so HF+ servers get no shift by default.
  bool auto_shift_server() const;
  /// "freq=F", or "freq=F - Fs/4 = C" with the Fs/4 shift, for messages
  /// about the requested IQ center; callers append " Hz".
  std::string request_text() const;
  bool send_setting(spyserver::Setting setting, std::uint32_t value,
                    std::chrono::milliseconds timeout);
  // Receive thread.
  void run();
  void receive_loop(spyserver::ClientSync &prev);
  /// Handle one IQ message body: sequence check, conversion, reblocking.
  /// Returns false after a protocol error (already passed to fail()).
  bool handle_iq(const spyserver::MessageHeader &h);
  /// Handle a CLIENT_SYNC during streaming; prev is the previous one.
  /// Before settle(), only record it.
  void handle_client_sync(const spyserver::ClientSync &sync,
                          const spyserver::ClientSync &prev);
  /// At the first IQ message: when control is not allowed, check the
  /// requested IQ center (m_iq_request) against the window of the last
  /// CLIENT_SYNC (prev). Take it as the IQ center in prev and, with
  /// control, also as the device center: the server retunes the device to
  /// it without a CLIENT_SYNC. Then check the DC spike. Returns false after
  /// a failure (passed to fail()).
  bool settle(spyserver::ClientSync &prev);

  /// Text appended to a "no data" error; see receive_loop().
  std::string no_data_hint(bool got_samples) const;
  /// Print a warning when the DC spike of the device (at the device
  /// center) falls near the station frequency, that is, inside the audio
  /// passband. Low-IF servers (see zero_if_server()) and Airspy HF+
  /// servers, which have no steady spike, are skipped.
  void warn_dc_spike(const spyserver::ClientSync &sync) const;
  /// Print a message from the receive thread to stderr as one line; with
  /// a status line (set_status_line()), start a new line first.
  void print_line(const std::string &text) const;
  /// Record a failure of the receive thread (thread-safe).
  void fail(const std::string &message);

  /// Return the valid IQ rates as "rate (stage n), ..." for messages.
  std::string valid_rates() const;
  std::uint32_t stage_rate(std::uint32_t n) const {
    return m_info.maximum_sample_rate >> n;
  }
  /// True if MaximumSampleRate / 2^n is an integer, so that stage_rate(n)
  /// is exact (n is below 32, checked in validate_device_info()).
  bool stage_rate_exact(std::uint32_t n) const {
    return (static_cast<std::uint64_t>(m_info.maximum_sample_rate) &
            ((std::uint64_t{1} << n) - 1)) == 0;
  }

  static constexpr std::size_t min_block_length = 1024;
  static constexpr std::size_t max_block_length = 65536;

  TcpClient m_tcp;
  spyserver::DeviceInfo m_info{};
  spyserver::ClientSync m_sync{};
  std::uint32_t m_server_protocol = 0;
  std::uint32_t m_min_stage = 0; // lowest allowed decimation stage
  std::uint32_t m_max_stage = 0; // highest allowed decimation stage
  std::uint32_t m_decimation = 0;
  std::uint32_t m_sample_rate = 0;
  std::uint32_t m_format = 0; // spyserver::StreamFormat value in IQ_FORMAT
  bool m_gain_sent = false;
  std::uint32_t m_gain = 0;
  std::atomic<std::uint32_t> m_iq_frequency{0};
  std::size_t m_block_length = 0;
  int m_receive_buffer = 0; // granted SO_RCVBUF in bytes; 0 if unknown
  std::chrono::milliseconds m_timeout{5000};
  // The format came from format= on the command line, and the server does
  // not force a format.
  bool m_format_given = false;
  // Set by configure(): the zero-IF rule (zero_if_server()), the Fs/4 shift
  // (is_low_if()), the shift in Hz (Fs/4, or 0) and the IQ center sent in
  // IQ_FREQUENCY.
  // Read-only once the receive thread runs.
  bool m_zero_if = false;
  bool m_fs4_shift = false;
  std::uint32_t m_shift_hz = 0;
  std::uint32_t m_iq_request = 0;
  // The lowest IQ rate for the Fs/4 shift: twice the target rate.
  double m_shift_min_rate = 0.0;
  // configure() warned (with control) that the Fs/4 shift is off on a
  // zero-IF server where ifshift=auto wanted it; settle() then skips the
  // same warning.
  bool m_shift_off_warned = false;
  // The automatic choice skipped a stage with a fractional rate
  // (choose_decimation()); m_skipped_stage is that stage.
  bool m_stage_skipped = false;
  std::uint32_t m_skipped_stage = 0;

  // Receive thread state. m_state_mutex guards m_sync (written by the
  // thread during streaming) from start() on. Failures of the thread go
  // through Source::fail_from_thread().
  mutable std::mutex m_state_mutex;
  std::unique_ptr<std::thread> m_thread;
  std::atomic_bool m_stopping{false};
  // Used only by the receive thread.
  std::vector<std::uint8_t> m_body;
  IQSampleVector m_pending;    // reblocking accumulator
  unsigned m_freq_resends = 0; // IQ_FREQUENCY resends since the last match
  bool m_resend_notice = false;
  bool m_settled = false; // the first IQ message has arrived
  bool m_have_seq = false;
  std::uint32_t m_expected_seq = 0;
  bool m_type_notice = false;
  bool m_nonfinite_notice = false;
  bool m_in_gap_episode = false;
  std::uint64_t m_rate_samples = 0;
  std::chrono::steady_clock::time_point m_rate_start{};
  bool m_rate_checked = false;
  bool m_rate_started = false; // the first non-empty IQ message has arrived
  // Sequence gap check: time of the first IQ message, the size of the last
  // non-empty message, and the samples counted as lost so far.
  bool m_have_first_iq = false;
  std::chrono::steady_clock::time_point m_first_iq{};
  std::size_t m_last_count = 0;
  std::uint64_t m_lost_samples_estimate = 0;
  // Rate limit of print_line(); receive thread only (stop() reads
  // m_print_suppressed after the join).
  mutable std::chrono::steady_clock::time_point m_print_window_start{};
  mutable unsigned m_print_in_window = 0;
  mutable std::uint64_t m_print_suppressed = 0;
  // Statistics, written by the thread and printed by stop().
  std::atomic<std::uint64_t> m_iq_messages{0};
  std::atomic<std::uint64_t> m_gap_events{0};
  std::atomic<std::uint64_t> m_lost_messages{0};
  std::atomic<std::uint64_t> m_nonfinite_samples{0};
};

#endif // INCLUDE_SPYSERVERSOURCE_H
