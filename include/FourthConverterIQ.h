// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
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

#ifndef INCLUDE_FOURTHCONVERTERIQ_H
#define INCLUDE_FOURTHCONVERTERIQ_H

#include <cstddef>

#include "SoftFM.h"

// Converting Fs/4 tuner.
// Sample n is multiplied by (-j)^n for downconversion and by (+j)^n for
// upconversion. Each multiplication is a swap of the real and imaginary
// parts and/or a sign change, so the result is exact.
class FourthConverterIQ {
public:
  // Construct Fs/4 downconverting tuner.
  // up : true if upconverting
  //    : false if downconverting
  FourthConverterIQ(bool up) : m_up(up), m_phase(0) {
    // do nothing
  }
  // Process samples.
  // See Richard G. Lyons' explanation at
  // https://www.embedded.com/print/4007186
  inline void process(const IQSampleVector &samples_in,
                      IQSampleVector &samples_out) {
    const std::size_t n = samples_in.size();

    samples_out.resize(n);

    // std::complex<float> may be accessed as an array of two floats.
    const float *x = reinterpret_cast<const float *>(samples_in.data());
    float *y = reinterpret_cast<float *>(samples_out.data());
    // Phase p (0 to 3) multiplies a sample by (-j)^p. Downconversion
    // advances p by 1 per sample. Upconversion advances it by 3 (that is,
    // -1 modulo 4), since (-j)^(-n) = (+j)^n.
    const unsigned int step = m_up ? 3 : 1;
    unsigned int phase = m_phase;
    std::size_t i = 0;

    // Process up to 3 samples to reach phase 0.
    for (; i < n && phase != 0; i++) {
      rotate(x + 2 * i, y + 2 * i, phase);
      phase = (phase + step) & 3;
    }

    // Process groups of 4 samples starting at phase 0. The operations of
    // each group are fixed, so the compiler can vectorize the loop body.
    const std::size_t n4 = i + ((n - i) & ~static_cast<std::size_t>(3));
    if (m_up) {
      // Phases 0, 3, 2, 1: multiply by +1, +j, -1, -j.
      for (; i < n4; i += 4) {
        const float *a = x + 2 * i;
        float *b = y + 2 * i;
        const float re0 = a[0], im0 = a[1], re1 = a[2], im1 = a[3];
        const float re2 = a[4], im2 = a[5], re3 = a[6], im3 = a[7];
        b[0] = re0;
        b[1] = im0;
        b[2] = -im1;
        b[3] = re1;
        b[4] = -re2;
        b[5] = -im2;
        b[6] = im3;
        b[7] = -re3;
      }
    } else {
      // Phases 0, 1, 2, 3: multiply by +1, -j, -1, +j.
      for (; i < n4; i += 4) {
        const float *a = x + 2 * i;
        float *b = y + 2 * i;
        const float re0 = a[0], im0 = a[1], re1 = a[2], im1 = a[3];
        const float re2 = a[4], im2 = a[5], re3 = a[6], im3 = a[7];
        b[0] = re0;
        b[1] = im0;
        b[2] = im1;
        b[3] = -re1;
        b[4] = -re2;
        b[5] = -im2;
        b[6] = -im3;
        b[7] = re3;
      }
    }

    // Process the remaining 0 to 3 samples.
    for (; i < n; i++) {
      rotate(x + 2 * i, y + 2 * i, phase);
      phase = (phase + step) & 3;
    }

    m_phase = phase;
  }

private:
  // Multiply one sample by (-j)^phase. In-place use (a == b) is allowed.
  static inline void rotate(const float *a, float *b, unsigned int phase) {
    const float re = a[0];
    const float im = a[1];
    switch (phase) {
    case 0:
      // multiply +1
      b[0] = re;
      b[1] = im;
      break;
    case 1:
      // multiply -j
      b[0] = im;
      b[1] = -re;
      break;
    case 2:
      // multiply -1
      b[0] = -re;
      b[1] = -im;
      break;
    default:
      // phase 3: multiply +j
      b[0] = -im;
      b[1] = re;
      break;
    }
  }

  const bool m_up;
  // Phase of the next sample, 0 to 3.
  unsigned int m_phase;
};

#endif
