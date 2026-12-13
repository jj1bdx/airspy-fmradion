// airspyhf-fmradion
// Software decoder for FM broadcast radio with Airspy HF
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

#ifndef INCLUDE_AIRSPYHFSOURCE_H
#define INCLUDE_AIRSPYHFSOURCE_H

#include "libairspyhf/airspyhf.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "Source.h"

#define AIRSPYHF_MAX_DEVICE (32)

class AirspyHFSource : public Source {
public:
  /// Open Airspy device.
  AirspyHFSource(int dev_index);

  /// Close Airspy device.
  virtual ~AirspyHFSource() override;

  virtual bool configure(const std::string &configuration) override;

  /// Return current sample frequency in Hz.
  virtual std::uint32_t get_sample_rate() const override;

  /// Return device current center frequency in Hz.
  virtual std::uint32_t get_frequency() const override;

  /// Return if device is using Low-IF.
  virtual bool is_low_if() const override;

  /// Print current parameters specific to device type
  virtual void print_specific_parms() const override;

  virtual bool start(DataBuffer<IQSample> *buf,
                     std::atomic_bool *stop_flag) override;
  virtual bool stop() override;

  /// Return true if the device is OK, return false if there is an error.
  virtual operator bool() const override {
    return m_dev && m_error.empty() && !thread_failed();
  }

  /// Return a list of supported devices.
  static void get_device_names(std::vector<std::string> &devices);

private:
  int32_t check_sampleRateIndex(uint32_t sampleRate);
  /// Configure Airspy HF tuner and prepare for streaming; true on success.
  /// sampleRateIndex: rate list index; frequency: center in Hz. hfAttLevel: 0 =
  /// AGC on, no attenuation; 1-8 = AGC off, 6-48 dB (6 dB step).
  bool configure(int sampleRateIndex, uint8_t hfAttLevel, uint32_t frequency);

  void callback(const float *buf, std::size_t len);
  static int rx_callback(airspyhf_transfer_t *transfer);
  static void run(airspyhf_device *dev, std::atomic_bool *stop_flag);

  /// Largest sample_count accepted in a transfer callback (complex
  /// samples); the libraries deliver a few tens of thousands.
  static constexpr int max_transfer_samples = 1 << 20;

  struct airspyhf_device *m_dev;
  uint32_t m_sampleRate;
  uint32_t m_frequency;
  bool m_low_if = false;
  bool m_running;
  static std::atomic<AirspyHFSource *> m_this;
  std::vector<std::uint32_t> m_srates;
  std::string m_sratesStr;

  airspyhf_lib_version_t m_libv;
  int m_ndev;
  std::vector<uint64_t> m_serials;

  std::unique_ptr<std::thread> m_thread;
  // Set by stop(); run() then stops streaming and ends. Per instance, so a
  // stop request does not depend on the caller's stop flag.
  std::atomic_bool m_stop_request{false};
};

#endif // INCLUDE_AIRSPYSOURCE_H_
