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

#ifndef INCLUDE_IFRESAMPLER_H
#define INCLUDE_IFRESAMPLER_H

#include "SoftFM.h"

#include "CDSPResampler.h"

// class IfResampler

class IfResampler {
public:
  // Chunk size of the r8brain resampler: the largest number of input samples
  // given to it in one call. process() accepts any input length and splits
  // longer input into chunks of at most this size; callers need not limit
  // their block size.
  static constexpr int max_input_length = 65536;
  // r8brain: ReqTransBand 10% of output Nyquist (passband edge 172.8 kHz), 140
  // dB stop-band; 0.7 ms group delay vs 6.2 ms for the old CDSPResampler24
  // preset (2.0%, 180.15 dB). See doc/LATENCY_PLAN_20260713.md §7-9.
  static constexpr double req_trans_band = 10.0;
  static constexpr double req_atten = 140.0;
  // Construct IF IQ resampler.
  // input_rate : input sampling rate.
  // output_rate: output sampling rate.
  IfResampler(const double input_rate, const double output_rate);
  // Process IQ samples,
  // converting input_rate to output_rate. The input may have any length.
  // samples_out is replaced by the output for the whole input.
  void process(const IQSampleVector &samples_in, IQSampleVector &samples_out);

private:
  std::unique_ptr<r8b::CDSPResampler> m_cdspr_re;
  std::unique_ptr<r8b::CDSPResampler> m_cdspr_im;
  // Deinterleaved input of process(); members so that the capacity is reused
  // and no allocation happens per block.
  DoubleVector m_samples_in_re;
  DoubleVector m_samples_in_im;
};

#endif
