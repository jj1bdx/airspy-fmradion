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

#include "FmDecode.h"
#include "Utility.h"

// class FmDecoder

FmDecoder::FmDecoder(bool fmfilter_enable, const IQSampleCoeff &fmfilter_coeff,
                     bool stereo, double deemphasis, bool pilot_shift,
                     unsigned int multipath_stages)
    // Initialize member fields
    : m_fmfilter_enable(fmfilter_enable), m_fmfilter_coeff(fmfilter_coeff),
      m_pilot_shift(pilot_shift),
      m_enable_multipath_filter((multipath_stages > 0)),
      // Wait first 20 blocks to enable the multipath filter
      m_wait_multipath_blocks(20), m_multipath_rearmed(false),
      m_multipath_stages(multipath_stages), m_stereo_enabled(stereo),
      m_stereo_detected(false), m_baseband_mean(0), m_baseband_level(0),
      m_if_rms(0.0f)

      // Construct FM narrow filter
      ,
      m_fmfilter(m_fmfilter_coeff, 1)

      // Construct AudioResampler for mono and stereo channels
      ,
      m_audioresampler_mono(sample_rate_if, sample_rate_pcm),
      m_audioresampler_stereo(sample_rate_if, sample_rate_pcm)

      // Construct 19kHz pilot signal cut filter
      ,
      m_pilotcut_mono(FilterParameters::jj1bdx_48khz_fmaudio),
      m_pilotcut_stereo(FilterParameters::jj1bdx_48khz_fmaudio)

      // Construct PhaseDiscriminator
      ,
      m_phasedisc(freq_dev / sample_rate_if)

      // Construct PilotPhaseLock
      ,
      m_pilotpll(pilot_freq / sample_rate_if) // freq

      // Construct HighPassFilterIir
      // cutoff: 4.8Hz for 48kHz sampling rate
      ,
      m_dcblock_mono(0.0001), m_dcblock_stereo(0.0001)

      // Construct LowPassFilterRC for deemphasis
      // Note: sampling rate is of the FM demodulator
      ,
      m_deemph_mono((deemphasis == 0) ? 1.0
                                      : (deemphasis * sample_rate_if * 1.0e-6)),
      m_deemph_stereo(
          (deemphasis == 0) ? 1.0 : (deemphasis * sample_rate_if * 1.0e-6))

      // Construct IF AGC
      ,
      m_ifagc(1.0f, 100000.0f, 0.0001f)

      // Construct multipath filter
      // for 384kHz IF: 288 stages have 288 * 4 + 1 = 1153 taps, spanning
      // 288 * 4 / 384000 = 3.0 milliseconds (each stage adds 4 taps, 10.4 us)
      ,
      m_multipathfilter(m_enable_multipath_filter ? m_multipath_stages : 1)

{
  // Do nothing
}

void FmDecoder::process(const IQSampleVector &samples_in, SampleVector &audio) {

  // If no sampled baseband signal comes out,
  // terminate and wait for next block,
  if (samples_in.size() == 0) {
    audio.resize(0);
    return;
  }

  // Apply IF filter if enabled; otherwise use samples_in directly, with
  // no copy into m_samples_in_iffiltered.
  const IQSampleVector *if_filtered = &samples_in;
  if (m_fmfilter_enable) {
    m_fmfilter.process(samples_in, m_samples_in_iffiltered);
    if_filtered = &m_samples_in_iffiltered;
  }

  // Measure IF RMS level.
  m_if_rms = Utility::rms_level_sample(*if_filtered);

  // Perform IF AGC.
  m_ifagc.process(*if_filtered, m_samples_in_after_agc);

  if (m_wait_multipath_blocks > 0) {
    // At startup, count every block. After a reset on divergence, count only
    // the blocks whose power after the IF AGC is near the target level 1.0:
    // the IF AGC needs 0.1 to 0.4 s to recover from a strong burst, and the
    // filter must not adapt to the signal level in the meantime.
    if (!m_multipath_rearmed) {
      m_wait_multipath_blocks--;
    } else {
      const float rms = Utility::rms_level_sample(m_samples_in_after_agc);
      const float power = rms * rms;
      if (power >= rearm_power_min && power <= rearm_power_max) {
        m_wait_multipath_blocks--;
      } else {
        m_wait_multipath_blocks = rearm_blocks;
      }
      if (m_wait_multipath_blocks == 0) {
        m_multipath_rearmed = false;
      }
    }
    // No multipath filter applied; swap to keep both buffers' allocations.
    std::swap(m_samples_in_multipathfiltered, m_samples_in_after_agc);
  } else {
    if (m_enable_multipath_filter) {
      // Apply multipath filter.
      bool done_ok = m_multipathfilter.process(m_samples_in_after_agc,
                                               m_samples_in_multipathfiltered);
      // Check if the error evaluation becomes invalid/infinite.
      if (done_ok && m_multipathfilter.is_adaptation_stalled()) {
        // The level has been out of the adaptation band for a while. Keep the
        // coefficients, which were adapted before the level left the band, but
        // clear the delay line and bypass the filter until the level after the
        // IF AGC is near 1 again.
        m_multipathfilter.reset_state();
        m_multipath_rearmed = true;
        m_wait_multipath_blocks = rearm_blocks;
      }
      if (!done_ok) {
        // Reset the filter coefficients and the delay line; the non-finite
        // sample that triggered the reset is in the delay line and would keep
        // the output non-finite.
        m_multipathfilter.initialize_coefficients();
        m_multipathfilter.reset_state();
        // Bypass the filter until the level after the IF AGC is near 1 again.
        m_multipath_rearmed = true;
        m_wait_multipath_blocks = rearm_blocks;
        // Discard the invalid filter output, and
        // use the no-filter input after resetting the filter.
        std::swap(m_samples_in_multipathfiltered, m_samples_in_after_agc);
      }
    } else {
      // No multipath filter applied; swap to keep both buffers' allocations.
      std::swap(m_samples_in_multipathfiltered, m_samples_in_after_agc);
    }
  }

  // Demodulate FM to MPX signal.
  m_phasedisc.process(m_samples_in_multipathfiltered, m_buf_decoded);

  // If no downsampled baseband signal comes out,
  // terminate and wait for next block,
  const size_t decoded_size = m_buf_decoded.size();
  if (decoded_size == 0) {
    audio.resize(0);
    return;
  }

  // Convert decoded data to baseband data
  m_buf_baseband.resize(decoded_size);
  std::copy_n(m_buf_decoded.data(), decoded_size, m_buf_baseband.data());

  // Measure baseband level.
  float baseband_mean, baseband_rms;
  Utility::samples_mean_rms(m_buf_decoded, baseband_mean, baseband_rms);
  m_baseband_mean =
      static_cast<float>(0.95 * m_baseband_mean + 0.05 * baseband_mean);
  m_baseband_level =
      static_cast<float>(0.95 * m_baseband_level + 0.05 * baseband_rms);

  // The following function must be executed anyway
  // even if the mono audio resampler output does not come out.
  if (m_stereo_enabled) {
    // Lock on stereo pilot,
    // and remove locked 19kHz tone from the composite signal.
    m_pilotpll.process(m_buf_baseband, m_buf_rawstereo, m_pilot_shift);

    // Force-set this flag to true to measure stereo PLL phase noise
    // m_stereo_detected = true;
    // Use locked flag for the normal use
    m_stereo_detected = m_pilotpll.locked();

    // Demodulate stereo signal.
    demod_stereo(m_buf_baseband, m_buf_rawstereo);

    // Deemphasize the stereo (L-R) signal if not for QMM.
    if (!m_pilot_shift) {
      m_deemph_stereo.process_inplace(m_buf_rawstereo);
    }

    // Downsample. MUST run even before a stereo signal is detected, to keep the
    // mono and stereo downsamplers in sync.
    m_audioresampler_stereo.process(m_buf_rawstereo, m_buf_stereo_firstout);
  }

  // Deemphasize the mono audio signal.
  m_deemph_mono.process_inplace(m_buf_baseband);

  // Extract mono audio signal.
  m_audioresampler_mono.process(m_buf_baseband, m_buf_mono_firstout);
  // If no mono audio signal comes out, terminate and wait for next block,
  if (m_buf_mono_firstout.size() == 0) {
    audio.resize(0);
    return;
  }
  // Filter out mono 19kHz pilot signal.
  m_pilotcut_mono.process(m_buf_mono_firstout, m_buf_mono);
  // DC blocking
  m_dcblock_mono.process_inplace(m_buf_mono);

  if (m_stereo_enabled) {
    // Filter out mono 19kHz pilot signal.
    m_pilotcut_stereo.process(m_buf_stereo_firstout, m_buf_stereo);
    // DC blocking
    m_dcblock_stereo.process_inplace(m_buf_stereo);

    if (m_stereo_detected) {
      if (m_pilot_shift) {
        // Duplicate L-R shifted output in left/right channels.
        mono_to_left_right(m_buf_stereo, audio);
      } else {
        // Extract left/right channels from (L+R) / (L-R) signals.
        stereo_to_left_right(m_buf_mono, m_buf_stereo, audio);
      }
    } else {
      if (m_pilot_shift) {
        // Fill zero output in left/right channels.
        zero_to_left_right(m_buf_stereo, audio);
      } else {
        // Duplicate mono signal in left/right channels.
        mono_to_left_right(m_buf_mono, audio);
      }
    }
  } else {
    // Just return mono channel; swap to keep both buffers' allocations.
    std::swap(audio, m_buf_mono);
  }
}

// Demodulate stereo L-R signal.
inline void FmDecoder::demod_stereo(const SampleVector &samples_baseband,
                                    SampleVector &samples_rawstereo) const {
  // Multiply the baseband signal with the double-frequency pilot,
  // and multiply by 2.00 to get the full amplitude.

  // The sizes are equal by construction (the PLL output has the size of its
  // input); use the smaller one anyway so that a mismatch in a build without
  // assert() cannot read or write beyond a vector.
  const unsigned int n =
      std::min(samples_baseband.size(), samples_rawstereo.size());

  // The two calls below compute the following loop:
  // for (unsigned int i = 0; i < n; i++) {
  //  samples_rawstereo[i] *= 2.0f * samples_baseband[i];
  // }
  volk_32f_x2_multiply_32f(samples_rawstereo.data(), samples_rawstereo.data(),
                           samples_baseband.data(), n);
  Utility::adjust_gain(samples_rawstereo, 2.0f);
}

// Duplicate mono signal in left/right channels.
inline void FmDecoder::mono_to_left_right(const SampleVector &samples_mono,
                                          SampleVector &audio) const {
  const size_t n = samples_mono.size();

  audio.resize(2 * n);
  for (size_t i = 0; i < n; i++) {
    Sample m = samples_mono[i];
    audio[2 * i] = m;
    audio[2 * i + 1] = m;
  }
}

// Extract left/right channels from (L+R) / (L-R) signals.
inline void FmDecoder::stereo_to_left_right(const SampleVector &samples_mono,
                                            const SampleVector &samples_stereo,
                                            SampleVector &audio) const {
  // The sizes are equal by construction (both come from resamplers fed with
  // equal block sizes); use the smaller one anyway, as in demod_stereo().
  const size_t n = std::min(samples_mono.size(), samples_stereo.size());

  audio.resize(2 * n);
  for (size_t i = 0; i < n; i++) {
    Sample m = samples_mono[i];
    // L-R singal is boosted by 1.017
    // for better separation (suggested by Teruhiko Hayashi)
    Sample s = 1.017f * samples_stereo[i];
    audio[2 * i] = m + s;
    audio[2 * i + 1] = m - s;
  }
}

// Fill zero signal in left/right channels.
// (samples_mono used for the size determination only)
inline void FmDecoder::zero_to_left_right(const SampleVector &samples_mono,
                                          SampleVector &audio) const {
  const size_t n = samples_mono.size();

  audio.resize(2 * n);
  for (size_t i = 0; i < n; i++) {
    audio[2 * i] = 0.0f;
    audio[2 * i + 1] = 0.0f;
  }
}

// end
