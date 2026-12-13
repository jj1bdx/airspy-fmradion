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

#include <algorithm>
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
  size_t output_total = 0;
  size_t input_pos = 0;

  // r8brain accepts at most max_input_length samples per call.
  // Process longer input in chunks; the resamplers keep their state between
  // calls, so the concatenated output is the same as for one long call.
  // An empty input still makes one call, as before.
  do {
    const size_t chunk_size = std::min<size_t>(
        input_size - input_pos, static_cast<size_t>(max_input_length));

    // Use two independent sample rate converters in sync.
    // The input vectors are members: resize() allocates only when a chunk is
    // larger than any before it.
    m_samples_in_re.resize(chunk_size);
    m_samples_in_im.resize(chunk_size);

    // See lv_cmake() definition for VOLK complex processing.
    volk_32fc_deinterleave_64f_x2(m_samples_in_re.data(),
                                  m_samples_in_im.data(),
                                  samples_in.data() + input_pos, chunk_size);

    size_t output_length_re;
    [[maybe_unused]] size_t output_length_im;
    double *output0_re = nullptr, *output0_im = nullptr;

    output_length_re =
        m_cdspr_re->process(m_samples_in_re.data(), chunk_size, output0_re);
    output_length_im =
        m_cdspr_im->process(m_samples_in_im.data(), chunk_size, output0_im);
    assert(output_length_re == output_length_im);

    // Copy CDSPReampler24 internal buffers to given output buffer
    // with type conversion, appending to the output of earlier chunks.
    samples_out.resize(output_total + output_length_re);
    for (size_t i = 0; i < output_length_re; i++) {
      samples_out[output_total + i] = IQSample(
          static_cast<float>(output0_re[i]), static_cast<float>(output0_im[i]));
    }
    output_total += output_length_re;
    input_pos += chunk_size;
  } while (input_pos < input_size);
#ifdef DEBUG_IFRESAMPLER
  fmt::println(stderr, "IfResampler: input_size = {}, output_length_re = {}",
               input_size, output_total);
#endif // DEBUG_IFRESAMPLER
}

// end
