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

#ifndef INCLUDE_AIRSPYSOURCE_H
#define INCLUDE_AIRSPYSOURCE_H

#include "libairspy/airspy.h"
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "Source.h"

#define AIRSPY_MAX_DEVICE (32)

class AirspySource : public Source {
public:
  /// Open Airspy device.
  AirspySource(int dev_index);

  /// Close Airspy device.
  virtual ~AirspySource() override;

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
  /// Configure tuner and prepare for streaming; true on success.
  /// sampleRateIndex: rate list index; frequency: Hz; bias_ant: bias tee;
  /// lna_gain 0-14, mix_gain 0-15, vga_gain 0-15 (dB); lna_agc, mix_agc: AGC.
  bool configure(int sampleRateIndex, uint32_t frequency, bool bias_ant,
                 int lna_gain, int mix_gain, int vga_gain, bool lna_agc,
                 bool mix_agc);

  void callback(const float *buf, std::size_t len);
  static int rx_callback(airspy_transfer_t *transfer);
  static void run(airspy_device *dev, std::atomic_bool *stop_flag);

  /// Largest sample_count accepted in a transfer callback (complex
  /// samples); the libraries deliver a few tens of thousands.
  static constexpr int max_transfer_samples = 1 << 20;

  struct airspy_device *m_dev;
  uint32_t m_sampleRate;
  uint32_t m_frequency;
  int m_lnaGain;
  int m_mixGain;
  int m_vgaGain;
  bool m_biasAnt;
  bool m_lnaAGC;
  bool m_mixAGC;
  bool m_running;
  static std::atomic<AirspySource *> m_this;
  static const std::vector<int> m_lgains;
  static const std::vector<int> m_mgains;
  static const std::vector<int> m_vgains;
  std::vector<std::uint32_t> m_srates;
  std::string m_lgainsStr;
  std::string m_mgainsStr;
  std::string m_vgainsStr;
  std::string m_sratesStr;

  airspy_lib_version_t m_libv;
  int m_ndev;
  std::vector<uint64_t> m_serials;

  std::unique_ptr<std::thread> m_thread;
  // Set by stop(); run() then stops streaming and ends. Per instance, so a
  // stop request does not depend on the caller's stop flag.
  std::atomic_bool m_stop_request{false};
};

#endif // INCLUDE_AIRSPYSOURCE_H_
