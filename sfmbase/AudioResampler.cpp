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

#include "AudioResampler.h"
#include "CDSPResampler.h"

#include <algorithm>
#include <fmt/format.h>

// class AudioResampler

AudioResampler::AudioResampler(const double input_rate,
                               const double output_rate)
    : m_cdspr(std::make_unique<r8b::CDSPResampler>(input_rate, output_rate,
                                                   max_input_length,
                                                   req_trans_band, req_atten)) {
#ifdef DEBUG_AUDIORESAMPLER
  int latency = m_cdspr->getInLenBeforeOutStart();
  fmt::println(stderr, "AudioResampler latency = {}", latency);
#endif // DEBUG_AUDIORESAMPLER
  // do nothing
}

void AudioResampler::process(const SampleVector &samples_in,
                             SampleVector &samples_out) {
  const size_t input_size = samples_in.size();
  size_t output_total = 0;
  size_t input_pos = 0;

  // r8brain accepts at most max_input_length samples per call.
  // Process longer input in chunks; the resampler keeps its state between
  // calls, so the concatenated output is the same as for one long call.
  // An empty input still makes one call, as before.
  do {
    const size_t chunk_size = std::min<size_t>(
        input_size - input_pos, static_cast<size_t>(max_input_length));

    // r8brain CDSPResampler processes double buffers only;
    // convert the float input samples to double first.
    // m_input_double is a member so that its capacity is reused.
    m_input_double.resize(chunk_size);
    std::copy_n(samples_in.data() + input_pos, chunk_size,
                m_input_double.data());

    double *output0 = nullptr;
    const size_t output_length =
        m_cdspr->process(m_input_double.data(), chunk_size, output0);

    // Copy CDSPResampler internal buffer to given system buffer
    // with type conversion, appending to the output of earlier chunks.
    samples_out.resize(output_total + output_length);
    for (size_t i = 0; i < output_length; i++) {
      samples_out[output_total + i] = static_cast<Sample>(output0[i]);
    }
    output_total += output_length;
    input_pos += chunk_size;
  } while (input_pos < input_size);
#ifdef DEBUG_AUDIORESAMPLER
  fmt::println(stderr, "AudioResampler: input_size = {}, output_length = {}",
               input_size, output_total);
#endif // DEBUG_AUDIORESAMPLER
}

// end
