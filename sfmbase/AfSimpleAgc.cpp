// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2022-2026 Kenji Rikitake, JJ1BDX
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

#include "AfSimpleAgc.h"

// class AfSimpleAgc

AfSimpleAgc::AfSimpleAgc(const double initial_gain, const double max_gain,
                         const double reference, const double rate)
    // Initialize member fields
    : m_initial_gain(initial_gain), m_max_gain(max_gain),
      m_reference(reference), m_distortion_rate(rate) {
  // A positive gain stays positive only if the ratio floor is positive.
  assert(m_initial_gain > 0.0);
  reset_gain();
}

// Reset AGC gain to the initial_gain.
void AfSimpleAgc::reset_gain() { m_current_gain = m_initial_gain; }

// AF AGC based on the Tisserand-Berviller algorithm

void AfSimpleAgc::process(const SampleVector &samples_in,
                          SampleVector &samples_out) {
  const unsigned int n = samples_in.size();
  samples_out.resize(n);

  for (unsigned int i = 0; i < n; i++) {
    Sample x = samples_in[i];
    Sample x2 = static_cast<Sample>(x * m_current_gain);
    samples_out[i] = static_cast<Sample>(x2 * m_reference);
    double z = 1.0 + (m_distortion_rate * (1.0 - (x2 * x2)));
    // Lower limit of z: the first-order Taylor approximation of
    // exp(d * (1 - y^2)) is only valid for small d * |1 - y^2|.
    // Without the limit, a large overshoot makes z <= 0.
    if (z < min_ratio) {
      z = min_ratio;
    }
    m_current_gain *= z;
    // Check if m_current_gain is finite
    if (!std::isfinite(m_current_gain)) {
      reset_gain();
    } else {
      if (m_current_gain > m_max_gain) {
        m_current_gain = m_max_gain;
      }
    }
  }
}

// end
