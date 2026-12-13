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

#ifndef INCLUDE_RTLSDRSOURCE_H
#define INCLUDE_RTLSDRSOURCE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>

#include "Source.h"

class RtlSdrSource : public Source {
public:
  static constexpr int default_block_length = 16384;

  /// Open RTL-SDR device.
  RtlSdrSource(int dev_index);

  /// Close RTL-SDR device.
  virtual ~RtlSdrSource() override;

  virtual bool configure(const std::string &configuration) override;

  /// Return current sample frequency in Hz.
  virtual std::uint32_t get_sample_rate() const override;

  /// Return device current center frequency in Hz.
  virtual std::uint32_t get_frequency() const override;

  /// Return if device is using Low-IF.
  virtual bool is_low_if() const override;

  /// Print current parameters specific to device type
  virtual void print_specific_parms() const override;

  virtual bool start(DataBuffer<IQSample> *samples,
                     std::atomic_bool *stop_flag) override;
  virtual bool stop() override;

  /// Return true if the device is OK, return false if there is an error.
  virtual operator bool() const override {
    return m_dev && m_error.empty() && !thread_failed();
  }

  /// Return a list of supported devices.
  static void get_device_names(std::vector<std::string> &devices);

private:
  /// Configure RTL-SDR tuner and prepare for streaming; true on success.
  /// sample_rate, frequency: Hz; tuner_gain: 0.1 dB units, INT_MIN = auto;
  /// block_length: samples/block; agcmode, antbias: AGC, bias tee.
  bool configure(std::uint32_t sample_rate, std::uint32_t frequency,
                 int tuner_gain, int block_length = default_block_length,
                 bool agcmode = false, bool antbias = false);

  /// Return a list of supported tuner gain settings in units of 0.1 dB.
  std::vector<int> get_tuner_gains() const;

  /// Return current tuner gain in units of 0.1 dB.
  int get_tuner_gain() const;

  /// Convert a block of raw offset-binary I/Q bytes and push it
  /// to the output buffer.
  void callback(const unsigned char *buf, std::size_t len);

  /// Static trampoline matching rtlsdr_read_async_cb_t.
  static void rx_callback(unsigned char *buf, std::uint32_t len, void *ctx);

  static void run(struct rtlsdr_dev *dev, std::atomic_bool *stop_flag);

  struct rtlsdr_dev *m_dev;
  int m_block_length;
  std::vector<int> m_gains;
  std::string m_gainsStr;
  bool m_confAgc = false;
  static std::atomic<RtlSdrSource *> m_this;

  std::unique_ptr<std::thread> m_thread;
  // Set by run() as its last action; stop() repeats the cancel until then.
  std::atomic_bool m_run_finished{false};
  // Set by stop(): a return of rtlsdr_read_async() without it, and without
  // the caller's stop flag, means that the device was lost.
  std::atomic_bool m_stop_request{false};

  /// Largest transfer length accepted in the callback, in bytes.
  static constexpr std::uint32_t max_transfer_bytes = 1u << 20;
};

#endif
