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

#ifndef INCLUDE_PILOTPHASELOCK_H
#define INCLUDE_PILOTPHASELOCK_H

#include "Filter.h"
#include "PilotLockDetector.h"
#include "SoftFM.h"

// Phase-locked loop for stereo pilot.
class PilotPhaseLock {
public:
  // Static constants.
  // Expected pilot frequency (used for PPS events).
  static constexpr unsigned int pilot_frequency = 19000;
  // IF sampling rate.
  static constexpr double sample_rate_if = 384000;
  // Bandwidth (30Hz) relative to sample frequency.
  static constexpr double bandwidth_pll = 30 / sample_rate_if;
  // PilotLockDetector assumes one output per 1 ms at this sample rate.
  static_assert(sample_rate_if == PilotLockDetector::rate * 1000.0,
                "PilotLockDetector requires a 384 kHz sample rate");

  // Timestamp event produced once every 19000 pilot periods.
  struct PpsEvent {
    std::uint64_t pps_index;
    std::uint64_t sample_index;
    double block_position;
  };

  // Construct phase-locked loop; freq: 19 kHz center frequency relative to the
  // sample frequency (0.5 is Nyquist).
  PilotPhaseLock(double freq);

  // Process samples and extract the 19 kHz pilot; generate a phase-locked 38
  // kHz tone with unit amplitude. pilot_shift: true to use cos(2*x) instead of
  // sin(2*x) (for multipath distortion detection).
  void process(const SampleVector &samples_in, SampleVector &samples_out,
               bool pilot_shift);

  // Return true if the phase-locked loop is locked, as decided by the
  // coherence-based pilot lock detector.
  bool locked() const { return m_lock_detector.locked(); }

  // Return detected amplitude of pilot signal.
  double get_pilot_level() const { return 2 * m_pilot_level; }

  // Return the pilot coherence (0 to 1) from the lock detector, updated every
  // 1 ms; the value is the latest one, not the lowest within a block.
  double get_pilot_coherence() const { return m_lock_detector.coherence(); }

  // Return the pilot-to-noise power ratio (linear) in a 550 Hz band around
  // 19 kHz, from the lock detector.
  double get_pilot_snr() const { return m_lock_detector.snr(); }

  // Return the lowest pilot coherence since the last
  // reset_pilot_coherence_min(), tracked by the lock detector every 1 ms.
  double get_pilot_coherence_min() const {
    return m_lock_detector.coherence_min();
  }

  // Start a new interval for get_pilot_coherence_min().
  void reset_pilot_coherence_min() { m_lock_detector.reset_coherence_min(); }

  // Return calculated frequency error.
  double get_freq_err() const { return m_freq_err; }

  // Return PPS events from the most recently processed block.
  std::vector<PpsEvent> get_pps_events() const { return m_pps_events; }

  // Erase the first PPS event.
  void erase_first_pps_event() {
    if (!m_pps_events.empty()) {
      m_pps_events.erase(m_pps_events.begin());
    }
  }

private:
  // Keep the PLL state in double precision regardless of the Sample
  // type: m_phase/m_freq are live recursive accumulators, and float
  // rounding here directly becomes 38 kHz subcarrier phase noise.
  const double m_minfreq, m_maxfreq;
  double m_freq, m_phase;
  double m_pilot_level;
  PilotLockDetector m_lock_detector;
  unsigned int m_pilot_periods;
  std::uint64_t m_pps_cnt;
  std::uint64_t m_sample_cnt;
  std::vector<PpsEvent> m_pps_events;
  BiquadIirFilter m_biquad_phasor_i1;
  BiquadIirFilter m_biquad_phasor_q1;
  FirstOrderIirFilter m_first_phase_err;
  double m_freq_err;
};

#endif
