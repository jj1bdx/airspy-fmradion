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

#include "IfResampler.h"

#include <fmt/format.h>

// class IfResampler

IfResampler::IfResampler(const double input_rate, const double output_rate)
    : m_cdspr_re(std::make_unique<r8b::CDSPResampler>(
          input_rate, output_rate, max_input_length, req_trans_band,
          req_atten)),
      m_cdspr_im(std::make_unique<r8b::CDSPResampler>(
          input_rate, output_rate, max_input_length, req_trans_band,
          req_atten)) {
#ifdef DEBUG_IFRESAMPLER
  int latency = m_cdspr_re->getInLenBeforeOutStart();
  fmt::println(stderr, "IfResampler latency = {}", latency);
#endif // DEBUG_IFRESAMPLER
  // do nothing
}

void IfResampler::process(const IQSampleVector &samples_in,
                          IQSampleVector &samples_out) {
  const size_t input_size = samples_in.size();

  assert(input_size <= max_input_length);

  // Use two independent sample rate converters in sync.
  // The input vectors are members: resize() allocates only when a block is
  // larger than any before it.
  m_samples_in_re.resize(input_size);
  m_samples_in_im.resize(input_size);

  // See lv_cmake() definition for VOLK complex processing.
  volk_32fc_deinterleave_64f_x2(m_samples_in_re.data(), m_samples_in_im.data(),
                                samples_in.data(), input_size);

  size_t output_length_re;
  [[maybe_unused]] size_t output_length_im;
  double *output0_re, *output0_im;

  output_length_re =
      m_cdspr_re->process(m_samples_in_re.data(), input_size, output0_re);
  output_length_im =
      m_cdspr_im->process(m_samples_in_im.data(), input_size, output0_im);
  assert(output_length_re == output_length_im);

  // Copy CDSPReampler24 internal buffers to given output buffer
  // with type conversion.

  // Resize first to ensure the output data fits in samples_out
  samples_out.resize(output_length_re);

  if (output_length_re > 0) {
    for (size_t i = 0; i < output_length_re; i++) {
      samples_out[i] = IQSample(static_cast<float>(output0_re[i]),
                                static_cast<float>(output0_im[i]));
    }
  }
#ifdef DEBUG_IFRESAMPLER
  fmt::println(stderr, "IfResampler: input_size = {}, output_length_re = {}",
               input_size, output_length_re);
#endif // DEBUG_IFRESAMPLER
}

// end
