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

#include <algorithm>

#include "AmDecode.h"
#include "Utility.h"

// class AmDecoder

AmDecoder::AmDecoder(const IQSampleCoeff &amfilter_coeff, const ModType mode)
    // Initialize member fields
    : m_amfilter_coeff(amfilter_coeff), m_mode(mode), m_baseband_mean(0),
      m_baseband_level(0), m_if_rms(0.0f)

      // Construct AM narrow filter
      ,
      m_amfilter(m_amfilter_coeff, 1)

      // Construct CW narrow filter (sample rate 48 kHz)
      ,
      m_cwfilter(FilterParameters::jj1bdx_cw_48khz_500hz, 1)

      // Construct SSB filter (sample rate 48 kHz)
      ,
      m_ssbfilter(FilterParameters::jj1bdx_ssb_48khz_1500hz, 1)

      // Construct HighPassFilterIir
      // cutoff: 60 Hz for 48 kHz sampling rate
      ,
      m_dcblock(60 / internal_rate_pcm)

      // Construct LowPassFilterRC
      ,
      m_deemph(deemphasis_time * sample_rate_pcm * 1.0e-6)

      // Construct AF AGC
      // Use mostly as peak limiter
      ,
      m_afagc(1.0, // initial_gain
              1.5, // max_gain
              // reference
              ((m_mode == ModType::USB) || (m_mode == ModType::LSB) ||
               (m_mode == ModType::CW) || (m_mode == ModType::WSPR))
                  ? 0.24
                  // default value
                  : 0.6,
              // rate
              ((m_mode == ModType::CW) || (m_mode == ModType::WSPR))
                  ? 0.00125
                  // default value
                  : 0.001)

      // Construct IF AGC
      // Use as AM level compressor, raise the level to one
      ,
      m_ifagc(1.0f,       // initial_gain
              1000000.0f, // max_gain
              // rate
              ((m_mode == ModType::CW) || (m_mode == ModType::WSPR))
                  ? 0.0006f
                  // default value
                  : 0.0003f,
              // CW only: a hang AGC, so that the noise does not rise in the
              // key-up gaps (see doc/CW_AGC_PLAN_20261212.md).
              // release_rate: 20 dB in about 0.5 s (0.0006: 80 ms)
              (m_mode == ModType::CW)
                  ? 0.0001f
                  : (m_mode == ModType::WSPR ? 0.0006f : 0.0003f),
              // hang_samples: 500 ms, longer than the 7-dit word gap at
              // 17 wpm and above; in longer gaps the slow release keeps
              // the noise low
              (m_mode == ModType::CW)
                  ? static_cast<unsigned int>(0.5 * internal_rate_pcm)
                  : 0,
              // fast_floor: below -40 dB, rise at the attack rate (startup
              // and recovery from a strong burst)
              (m_mode == ModType::CW) ? 0.0001f : 0.0f)

      // fine tuner for CW pitch shifting (shift up 500Hz)
      // sampling rate: 48kHz
      // table size: 480 = 48000 / 100
      ,
      m_cw_finetuner(internal_rate_pcm / 100, 500 / 100)

      // fine tuner for WSPR/SSB pitch shifting (shift up and down 1500Hz)
      // sampling rate: 48kHz
      // table size: 480 = 48000 / 100
      ,
      m_wspr_ssb_up_finetuner(internal_rate_pcm / 100, 1500 / 100),
      m_wspr_ssb_down_finetuner(internal_rate_pcm / 100, -1500 / 100)

{
  // Do nothing
}

void AmDecoder::process(const IQSampleVector &samples_in, SampleVector &audio) {
  switch (m_mode) {
  case ModType::AM:
  case ModType::DSB:
    // Apply narrower filters
    m_amfilter.process(samples_in, m_buf_filtered2);
    break;
  case ModType::USB:
  case ModType::LSB:
  case ModType::CW:
  case ModType::WSPR:
    switch (m_mode) {
    case ModType::USB:
      // Shift down 1500Hz first to filter
      m_wspr_ssb_down_finetuner.process(samples_in, m_buf_filtered1a);
      // Apply SSB filter
      m_ssbfilter.process(m_buf_filtered1a, m_buf_filtered1b);
      // Shift up 1500Hz to make center frequency to 1500Hz
      m_wspr_ssb_up_finetuner.process(m_buf_filtered1b, m_buf_filtered2);
      break;
    case ModType::LSB:
      // Shift up 1500Hz first to filter
      m_wspr_ssb_up_finetuner.process(samples_in, m_buf_filtered1a);
      // Apply SSB filter
      m_ssbfilter.process(m_buf_filtered1a, m_buf_filtered1b);
      // Shift down 1500Hz to make center frequency to 1500Hz
      m_wspr_ssb_down_finetuner.process(m_buf_filtered1b, m_buf_filtered2);
      break;
    case ModType::CW:
      // Apply CW LPF here
      m_cwfilter.process(samples_in, m_buf_filtered1a);
      // Shift up to an audio frequency (500Hz)
      m_cw_finetuner.process(m_buf_filtered1a, m_buf_filtered2);
      break;
    case ModType::WSPR:
      // Shift down 1500Hz first to filter
      m_wspr_ssb_down_finetuner.process(samples_in, m_buf_filtered1a);
      // Apply CW LPF here
      m_cwfilter.process(m_buf_filtered1a, m_buf_filtered1b);
      // Shift up 1500Hz to make center frequency to 1500Hz
      m_wspr_ssb_up_finetuner.process(m_buf_filtered1b, m_buf_filtered2);
      break;
    default:
      // Unreachable: m_mode is fixed at construction to one of the four
      // cases above whenever this inner switch is entered.
      m_buf_filtered2 = samples_in;
      break;
    }
    // If no upsampled signal comes out, terminate and wait for next block.
    if (m_buf_filtered2.size() == 0) {
      audio.resize(0);
      return;
    }
    break;
  default:
    // Unreachable: m_mode is fixed at construction from the caller's
    // ModType, and the only call site only passes AM/DSB/USB/LSB/CW/WSPR.
    m_buf_filtered2 = samples_in;
    break;
  }

  // Measure IF RMS level.
  m_if_rms = Utility::rms_level_sample(m_buf_filtered2);

  // If AGC
  m_ifagc.process(m_buf_filtered2, m_buf_filtered3);

  // Demodulate AM/DSB signal.
  switch (m_mode) {
  case ModType::FM:
    // Force error
    assert(m_mode != ModType::FM);
    break;
  case ModType::NBFM:
    // Force error
    assert(m_mode != ModType::NBFM);
    break;
  case ModType::AM:
    demodulate_am(m_buf_filtered3, m_buf_decoded);
    break;
  case ModType::DSB:
  case ModType::USB:
  case ModType::LSB:
  case ModType::CW:
  case ModType::WSPR:
    demodulate_dsb(m_buf_filtered3, m_buf_decoded);
    break;
  }

  // If no decoded signal comes out, terminate and wait for next block,
  const size_t decoded_size = m_buf_decoded.size();
  if (decoded_size == 0) {
    audio.resize(0);
    return;
  }

  // Convert decoded data to baseband data
  m_buf_baseband_demod.resize(decoded_size);
  std::copy_n(m_buf_decoded.data(), decoded_size, m_buf_baseband_demod.data());

  // DC blocking.
  m_dcblock.process_inplace(m_buf_baseband_demod);

  // If no baseband audio signal comes out, terminate and wait for next block,
  if (m_buf_baseband_demod.size() == 0) {
    audio.resize(0);
    return;
  }

  // Audio AGC
  m_afagc.process(m_buf_baseband_demod, m_buf_baseband);

  // Measure baseband level of the demodulator output (before DC blocking, so
  // the mean is the DC offset).
  float baseband_mean, baseband_rms;
  Utility::samples_mean_rms(m_buf_decoded, baseband_mean, baseband_rms);
  m_baseband_mean =
      static_cast<float>(0.95 * m_baseband_mean + 0.05 * baseband_mean);
  m_baseband_level =
      static_cast<float>(0.95 * m_baseband_level + 0.05 * baseband_rms);

  // Apply deemphasis for AM mode only.
  if (m_mode == ModType::AM) {
    m_deemph.process_inplace(m_buf_baseband);
  }

  // Return mono channel; swap to keep both buffers' allocations.
  std::swap(audio, m_buf_baseband);
}

// Demodulate AM signal.
inline void AmDecoder::demodulate_am(const IQSampleVector &samples_in,
                                     IQSampleDecodedVector &samples_out) const {
  const unsigned int n = samples_in.size();
  samples_out.resize(n);
  volk_32fc_magnitude_32f(samples_out.data(), samples_in.data(), n);
}

// Demodulate DSB signal.
inline void
AmDecoder::demodulate_dsb(const IQSampleVector &samples_in,
                          IQSampleDecodedVector &samples_out) const {
  const unsigned int n = samples_in.size();
  samples_out.resize(n);
  volk_32fc_deinterleave_real_32f(samples_out.data(), samples_in.data(), n);
}

// end
