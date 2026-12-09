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
/// STREAMING_ENABLED. start() enables streaming and starts a receive
/// thread, which converts the IQ messages and pushes blocks of a fixed
/// length to the DataBuffer. The thread ends when the server closes the
/// connection or stalls, on a protocol error, when the stop flag is set, or
/// on stop(); it then marks the end of the buffer.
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

  /// Return true: the server's DDC centers the IQ stream on the requested
  /// frequency, so main() must not apply the Fs/4 shift used for zero-IF
  /// devices. ("Low IF" here means "no Fs/4 shift needed".)
  virtual bool is_low_if() const override { return true; }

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
  };

  bool parse_configuration(const std::string &text, Settings &s);
  /// The part of configure() after connect(); the caller closes the
  /// connection when it returns false.
  bool configure_session(const Settings &s);
  bool handshake(std::chrono::milliseconds timeout);
  bool validate_device_info();
  bool choose_decimation(const Settings &s);
  bool choose_format(const Settings &s);
  bool check_frequency(std::uint32_t frequency);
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
  /// At the first IQ message: when control is not allowed, check freq
  /// against the window of the last CLIENT_SYNC (prev). Take freq as the
  /// IQ center in prev and, with control, also as the device center: the
  /// server retunes the device to freq without a CLIENT_SYNC. Then check
  /// the DC spike. Returns false after a failure (passed to fail()).
  bool settle(spyserver::ClientSync &prev);
  /// Print a warning when the DC spike of the device falls near the IQ
  /// center, that is, inside the audio passband. Airspy devices (R2,
  /// Mini, HF+) are skipped.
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

  // Receive thread state. m_state_mutex guards m_sync (written by the
  // thread during streaming) and m_thread_error from start() on.
  mutable std::mutex m_state_mutex;
  std::unique_ptr<std::thread> m_thread;
  std::atomic_bool m_failed{false};
  std::atomic_bool m_stopping{false};
  std::string m_thread_error;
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
  // Statistics, written by the thread and printed by stop().
  std::atomic<std::uint64_t> m_iq_messages{0};
  std::atomic<std::uint64_t> m_gap_events{0};
  std::atomic<std::uint64_t> m_lost_messages{0};
  std::atomic<std::uint64_t> m_nonfinite_samples{0};
};

#endif // INCLUDE_SPYSERVERSOURCE_H
