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

#ifndef INCLUDE_PILOTLOCKDETECTOR_H
#define INCLUDE_PILOTLOCKDETECTOR_H

// Pilot lock detector: coherence of the pilot in a 550 Hz band around
// 19 kHz, relative to the PLL phase. Call push() once per MPX sample, with the
// PLL's own sin/cos. Independent of signal level. Assumes a 384 kHz sample
// rate.
class PilotLockDetector {
public:
  static constexpr int rate = 384; // input samples per output (1 ms update)
  static constexpr double alpha = 0.02;     // 50 ms averaging
  static constexpr double c_on = 0.7;       // declare lock above this
  static constexpr double c_off = 0.3;      // drop lock below this
  static constexpr double min_level = 0.02; // nominal pilot level is 0.1

  inline void push(double psin, double pcos, double x) {
    // Close to a third-order CIC response: three overlapping windows sampled
    // from a quadratic spline, with nulls at multiples of 1 kHz, so audio and
    // the 38 kHz image are rejected.
    const double u = m_n * (1.0 / rate), v = 1 - (m_n + 1) * (1.0 / rate);
    const double w[3] = {0.5 * v * v, 0.5 * (1 + 2 * u * v), 0.5 * u * u};
    const double i = psin * x, q = pcos * x;
    for (int k = 0; k < 3; k++) {
      m_i[k] += w[k] * i;
      m_q[k] += w[k] * q;
    }
    if (++m_n < rate) {
      return;
    }
    m_n = 0;
    const double signal_i = (m_ci1 + m_i[0]) * (2.0 / rate);
    const double signal_q = (m_cq1 + m_q[0]) * (2.0 / rate);
    m_ci1 = m_ci2 + m_i[1];
    m_ci2 = m_i[2];
    m_cq1 = m_cq2 + m_q[1];
    m_cq2 = m_q[2];
    for (int k = 0; k < 3; k++) {
      m_i[k] = m_q[k] = 0;
    }
    // Both averages start at 0, so the ratio also ramps from 0: this gives
    // the confirmation delay without a separate counter.
    m_mean_i += alpha * (signal_i - m_mean_i);
    m_power += alpha * (signal_i * signal_i + signal_q * signal_q - m_power);
    const double c = coherence();
    if (c < m_coherence_min) {
      m_coherence_min = c;
    }
    if (m_locked) {
      m_locked = c > c_off && m_mean_i > 0.5 * min_level;
    } else {
      m_locked = c > c_on && m_mean_i > min_level;
    }
  }

  // 1: clean pilot in phase; near 0: noise or no lock.
  inline double coherence() const {
    return (m_mean_i > 0 && m_power > 0) ? m_mean_i * m_mean_i / m_power : 0;
  }
  // Pilot power / noise power in the 550 Hz band around 19 kHz (linear).
  inline double snr() const {
    const double c = coherence();
    return c < 1 ? c / (1 - c) : 1e12;
  }
  inline bool locked() const { return m_locked; }
  // Lowest coherence since the last reset_coherence_min(); 1 if no update.
  // Only one reader (the status line) should reset it.
  inline double coherence_min() const { return m_coherence_min; }
  // Start a new interval for coherence_min().
  inline void reset_coherence_min() { m_coherence_min = 1.0; }

private:
  int m_n = 0;
  double m_i[3] = {}, m_q[3] = {};
  double m_ci1 = 0, m_ci2 = 0, m_cq1 = 0, m_cq2 = 0;
  double m_mean_i = 0, m_power = 0;
  double m_coherence_min = 1.0;
  bool m_locked = false;
};

#endif
