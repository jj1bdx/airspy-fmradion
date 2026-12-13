// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2015 Edouard Griffiths, F4EXB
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

#ifndef INCLUDE_SOURCE_H
#define INCLUDE_SOURCE_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "DataBuffer.h"
#include "RealtimeThread.h"
#include "SoftFM.h"

class Source {
public:
  Source() = default;
  virtual ~Source() {}

  /// Configure device and prepare for streaming.
  virtual bool configure(const std::string &configuration) = 0;

  /// Return current sample frequency in Hz.
  virtual std::uint32_t get_sample_rate() const = 0;

  /// Return device current center frequency in Hz.
  virtual std::uint32_t get_frequency() const = 0;

  /// Return if device is using Low-IF.
  virtual bool is_low_if() const = 0;

  /// Return current configured center frequency in Hz.
  std::uint32_t get_configured_frequency() const { return m_confFreq; }

  /// Set the IF sample rate in Hz to which main() resamples the IQ stream,
  /// that is, the demodulator input rate (384000 for FM, 48000 for the other
  /// modulation types). Call it once, before configure(). A source may use it
  /// to choose a default sample rate; a source that does not need it ignores
  /// it, and its behavior is unchanged.
  void set_target_rate(double hz) { m_target_rate = hz; }

  /// Return the target IF rate in Hz given to set_target_rate(), or 0.0 if
  /// it was never set. 0.0 means that the caller expresses no preference.
  double get_target_rate() const { return m_target_rate; }

  /// Give the source a flag that main() sets on the first termination
  /// signal. Call it once, before configure(). A source whose configure()
  /// can wait for a long time (SpyServer: connect and handshake) checks it
  /// and gives up early; the other sources ignore it. The flag must outlive
  /// the source.
  void set_cancel_flag(const std::atomic_bool *flag) { m_cancel_flag = flag; }

  /// Print current parameters specific to device type
  virtual void print_specific_parms() const = 0;

  /// start device before sampling loop.
  /// Give it a reference to the buffer of samples
  virtual bool start(DataBuffer<IQSample> *buf,
                     std::atomic_bool *stop_flag) = 0;

  /// stop device after sampling loop
  virtual bool stop() = 0;

  /// Return true if the device is OK, return false if there is an error.
  /// A source whose thread can fail records the failure with
  /// fail_from_thread(). The message is moved into m_error by stop() (see
  /// collect_thread_error()), so error() returns it after stop(); a source
  /// may also check thread_failed().
  virtual operator bool() const = 0;

  /// Return name of the opened device.
  std::string get_device_name() const { return m_devname; }

  /// Return the total samples the device reported dropped (0 if unsupported).
  std::uint64_t dropped_samples() const {
    return m_dropped_samples.load(std::memory_order_relaxed);
  }

  /// Request a time-constraint policy for the producer threads (--realtime;
  /// macOS only). Call before start(); the source computes the block period.
  void set_realtime(bool enable, bool quiet) {
    m_realtime = enable;
    m_realtime_quiet = quiet;
  }

  /// Tell the source whether main() prints a status line that ends with
  /// '\r' (not in quiet mode). A source that prints messages while it
  /// streams starts them on a new line then. Call before start().
  void set_status_line(bool enable) { m_status_line = enable; }

  /// With --realtime, wait (at most 2 s) until the source thread has applied
  /// the policy, so that main() creates no thread meanwhile. Call it after a
  /// successful start(). Does nothing without --realtime.
  void wait_realtime_ready() {
    if (m_producer) {
      m_producer->wait_ready(std::chrono::milliseconds(2000));
    }
  }

  /// One exit-summary line about the producer-thread policy; empty if none.
  std::string producer_policy_summary() {
    return m_producer ? m_producer->summary() : std::string();
  }

  /// Return the last error, or return an empty string if there is no error.
  std::string error() {
    std::string ret(m_error);
    m_error.clear();
    return ret;
  }

protected:
  /// Record a failure from a source or library thread (not from main). The
  /// first message wins: the claim is atomic, because the library callback
  /// thread and run() can fail at the same time. m_thread_error is written
  /// before the flag is published and is read only after thread_failed()
  /// returned true.
  void fail_from_thread(const std::string &message) {
    if (!m_thread_error_claimed.test_and_set(std::memory_order_acq_rel)) {
      m_thread_error = message;
      m_thread_failed.store(true, std::memory_order_release);
    }
  }

  /// True after the source thread called fail_from_thread(). Thread-safe.
  bool thread_failed() const {
    return m_thread_failed.load(std::memory_order_acquire);
  }

  /// Move the thread's failure message into m_error. Call it from stop()
  /// after the thread has been joined.
  void collect_thread_error() {
    if (m_thread_failed.load(std::memory_order_acquire) && m_error.empty()) {
      m_error = m_thread_error;
    }
  }

  /// Replace m_producer with a policy for a given block period, if requested.
  void make_producer(const char *name, double period_sec) {
    m_producer.reset();
    if (m_realtime) {
      m_producer =
          std::make_unique<ProducerPolicy>(name, period_sec, m_realtime_quiet);
    }
  }

  std::string m_devname;
  std::string m_error; // written by the main thread only
  uint32_t m_confFreq = 0;
  double m_target_rate = 0.0;
  DataBuffer<IQSample> *m_buf = nullptr;
  std::atomic_bool *m_stop_flag = nullptr;
  const std::atomic_bool *m_cancel_flag = nullptr; // see set_cancel_flag()
  std::atomic<std::uint64_t> m_dropped_samples{0};
  std::string m_thread_error;
  std::atomic_flag m_thread_error_claimed; // clear at construction (C++20)
  std::atomic_bool m_thread_failed{false};
  bool m_realtime = false;
  bool m_realtime_quiet = false;
  bool m_status_line = false;
  std::unique_ptr<ProducerPolicy> m_producer;
};

#endif // INCLUDE_SOURCE_H_
