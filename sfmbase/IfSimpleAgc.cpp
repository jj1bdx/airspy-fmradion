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

#include "IfSimpleAgc.h"

#include <cmath>
#include <limits>

// class IfSimpleAgc

IfSimpleAgc::IfSimpleAgc(const float initial_gain, const float max_gain,
                         const float rate)
    : IfSimpleAgc(initial_gain, max_gain, rate, rate, 0, 0.0f) {}

IfSimpleAgc::IfSimpleAgc(const float initial_gain, const float max_gain,
                         const float rate, const float release_rate,
                         const unsigned int hang_samples,
                         const float fast_floor)
    // Initialize member fields
    : m_initial_gain(initial_gain), m_max_gain(max_gain),
      m_distortion_rate(rate), m_release_rate(release_rate),
      m_hang_samples(hang_samples), m_fast_floor(fast_floor) {
  // A positive gain stays positive only if the ratio floor is positive.
  assert(m_initial_gain >= min_gain);
  reset_gain();
}

// Reset AGC gain to the initial_gain.
void IfSimpleAgc::reset_gain() {
  m_current_gain = m_initial_gain;
  m_hang_count = 0;
}

// IF AGC based on the Tisserand-Berviller algorithm
// Target level = 1.0

void IfSimpleAgc::process(const IQSampleVector &samples_in,
                          IQSampleVector &samples_out) {
  const unsigned int n = samples_in.size();
  samples_out.resize(n);

  for (unsigned int i = 0; i < n; i++) {
    const IQSample x = samples_in[i];
    // A sample whose power is not finite (NaN, Inf, or |x| > 1.8e19) is
    // replaced by zero and does not change the gain. Otherwise a single NaN
    // reaches the DC-block IIR state of the AM-family decoders, and a burst
    // of Inf collapses the gain.
    if (!std::isfinite(std::norm(x))) {
      samples_out[i] = IQSample(0.0f, 0.0f);
      continue;
    }
    IQSample x2 = x * m_current_gain;
    float power = std::norm(x2);
    if (!(power <= max_output_power)) {
      // The power after gain is not finite or is above max_output_power (the
      // gain overflowed a finite input, or the input itself is far above full
      // scale): output zero and attack.
      x2 = IQSample(0.0f, 0.0f);
      power = std::numeric_limits<float>::max();
    }
    samples_out[i] = x2;
    // Attack (gain falls) at m_distortion_rate. Release (gain rises) at
    // m_release_rate, or at m_distortion_rate far below the target.
    const float rate = ((power > 1.0f) || (power < m_fast_floor))
                           ? m_distortion_rate
                           : m_release_rate;
    float z = 1.0f + (rate * (1.0f - power));
    // Lower limit of z: the first-order Taylor approximation of
    // exp(d * (1 - |y|^2)) is only valid for small d * |1 - |y|^2|.
    // Without the limit, a large overshoot makes z <= 0.
    if (z < min_ratio) {
      z = min_ratio;
    }
    // Hang: hold the gain from rising for m_hang_samples samples after the
    // last sample with a power above 1 (any such sample, including a noise
    // peak, restarts the hang). In a CW signal this keeps the key-down gain
    // through the short key-up gaps, so the noise does not rise in them.
    if (m_hang_samples > 0) {
      if (power > 1.0f) {
        m_hang_count = m_hang_samples;
      } else if (m_hang_count > 0) {
        --m_hang_count;
        if (z > 1.0f) {
          z = 1.0f;
        }
      }
    }
    m_current_gain *= z;
    // Check if m_current_gain is finite
    if (!std::isfinite(m_current_gain)) {
      reset_gain();
    } else {
      if (m_current_gain > m_max_gain) {
        m_current_gain = m_max_gain;
      } else if (m_current_gain < min_gain) {
        m_current_gain = min_gain;
      }
    }
  }
}

// end
