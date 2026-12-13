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

#ifndef INCLUDE_IFSIMPLEAGC_H
#define INCLUDE_IFSIMPLEAGC_H

#include "SoftFM.h"

// Algorithm:
// Etienne Tisserand, Yves Berviller.
// Design and implementation of a new digital automatic gain control.
// Electronics Letters, IET, 2016, 52 (22), pp.1847 - 1849.
// ff10.1049/el.2016.1398ff. ffhal-01397371f
// https://hal.univ-lorraine.fr/hal-01397371/document

// Implementation reference:
// https://github.com/sile/dagc/

// Class IfSimpleAgc
// Using float for faster computation

class IfSimpleAgc {
public:
  // Construct IF AGC (target level 1.0): initial_gain, max_gain, and rate, the
  // gain-change rate factor (d = Ts / (2 * tau) in the paper).
  IfSimpleAgc(const float initial_gain, const float max_gain, const float rate);

  // Construct IF AGC with a hang and a separate release rate:
  // - after any sample with |y|^2 > 1 (the sample need not be a key-down
  //   sample; a noise peak counts too), the gain is not raised for
  //   hang_samples samples;
  // - after that, the gain rises at release_rate, or at rate while |y|^2 is
  //   below fast_floor (so that the gain reaches a weak signal quickly at
  //   startup and after a strong burst).
  // With release_rate equal to rate and hang_samples 0, this is the same as
  // the constructor above.
  IfSimpleAgc(const float initial_gain, const float max_gain, const float rate,
              const float release_rate, const unsigned int hang_samples,
              const float fast_floor);

  // Lower limit of the per-sample gain ratio z = 1 + rate * (1 - |y|^2).
  // Without this limit, z becomes zero or negative when
  // |y|^2 >= 1 + 1 / rate, which makes the gain zero, negative, or divergent.
  // 0.5 limits the gain drop to 6 dB per sample. A limit of 0.1 (20 dB per
  // sample) made the FM multipath filter output worse after single-sample
  // impulses; see doc/AGC_STEP_TEST_RESULTS_20261121.md.
  static constexpr float min_ratio = 0.5f;

  // Upper limit of the power after gain. A sample above it (or non-finite) is
  // replaced by zero and lowers the gain. Legitimate signals stay far below:
  // the largest max_gain in use is 1e6 (AM family), and a full-scale input has
  // |x|^2 <= 2, so the power after gain is at most 2e12 (2e10 for FM and NBFM,
  // max_gain 1e5). 1e14 leaves a margin of 50 above that, and a margin of
  // 1e24 below the float overflow.
  static constexpr float max_output_power = 1.0e14f;

  // Lower limit of the gain. Keeps the gain out of the denormal range after
  // a long overload, so that the AGC recovers when the input returns to
  // normal. initial_gain must not be below it.
  static constexpr float min_gain = 1.0e-6f;

  // Reset AGC gain to the initial_gain.
  void reset_gain();

  // Process IQ samples.
  void process(const IQSampleVector &samples_in, IQSampleVector &samples_out);

  // Return IF AGC current gain.
  float get_current_gain() const { return m_current_gain; }

private:
  const float m_initial_gain;
  float m_current_gain;
  const float m_max_gain;
  const float m_distortion_rate;
  const float m_release_rate;
  const unsigned int m_hang_samples;
  const float m_fast_floor;
  unsigned int m_hang_count = 0;
};

#endif
