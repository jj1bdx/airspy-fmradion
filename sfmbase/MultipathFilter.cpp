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

// Multipath adaptive filter construction method reference in English:
// [1] J. Treichler and B. Agee, "A new approach to multipath correction of
// constant modulus signals," in IEEE Transactions on Acoustics, Speech, and
// Signal Processing, vol. 31, no. 2, pp. 459-472, April 1983.
// doi: 10.1109/TASSP.1983.1164062

// Multipath adaptive filter construction method reference in Japanese:
// [2] Takashi Mochizuki, and Mitsutoshi Hatori, "Automatic Cancelling of FM
// Multipath Distortion Using and Adaptive Digital Filter", The Journal of the
// Institute of Television Engineers of Japan, Vol. 39, No. 3, pp. 228-234
// (1985). https://doi.org/10.3169/itej1978.39.228

// Per-tap step size (improved proportionate NLMS, IPNLMS):
// [3] J. Benesty and S. L. Gay, "An improved PNLMS algorithm," in Proc. IEEE
// International Conference on Acoustics, Speech, and Signal Processing
// (ICASSP '02), vol. 2, pp. II-1881-II-1884, May 2002.
// doi: 10.1109/ICASSP.2002.5744994
// [3] is for (non-blind) echo cancellation; applying the IPNLMS gains to the
// CMA gradient is an extension made for this filter.

#include <algorithm>
#include <cassert>
#include <climits>
#include <cmath>

#include "MultipathFilter.h"

// Define this to print multipath filter messages
// #define DEBUG_MULTIPATH_FILTER 1

#ifdef DEBUG_MULTIPATH_FILTER
#include <fmt/format.h>
#endif

// Class MultipathFilter
// Complex adaptive filter for reducing FM multipath.

MultipathFilter::MultipathFilter(unsigned int stages)
    : // Filter stages: match the echo delay spread; more is not safer. Each
      // stage adds 4 taps spanning 10.4us, 3:1 before/after the reference;
      // taps beyond the spread add gradient noise and CPU cost.
      m_stages(stages)

      // Filter reference point position in the vector.
      ,
      m_index_reference_point((m_stages * 3) + 1)

      // Filter order, equals to the size of the coefficient vector.
      ,
      m_filter_order((m_stages * 4) + 1)

      // Scale alpha with the filter order, which holds the step of a uniformly
      // weighted tap at its reference value; clamped (alpha = 1.0 diverges).
      // See doc/MULTIPATH_FILTER_DESIGN_20260724.md §15.
      ,
      m_alpha(std::min(alpha * static_cast<double>(m_filter_order) /
                           static_cast<double>(alpha_reference_order),
                       alpha_maximum))

      // Initialize coefficient and state vectors with the size.
      // The state ring buffer holds each sample twice (see the header).
      ,
      m_coeff(m_filter_order), m_gain(m_filter_order),
      m_coeff_mag(m_filter_order), m_window_mag_sq(m_filter_order),
      m_gain_times_window(m_filter_order), m_state(m_filter_order * 2),
      m_window(nullptr), m_state_pos(0), m_state_power(0), m_resync_cnt(0),
      m_gated_run(0),
      // Initialize calculation error value.
      m_error(0) {

  assert(stages > 0);
  // Guard against constructor overflow on m_filter_order = stages*4 + 1
  // and m_index_reference_point = stages*3 + 1.
  assert(stages < (UINT_MAX / 4));
  reset_state();
  initialize_coefficients();
}

// Clear the delay line and every quantity derived from it.
void MultipathFilter::reset_state() {
  for (unsigned int i = 0; i < m_filter_order * 2; i++) {
    m_state[i] = IQSample(0, 0);
  }
  m_state_pos = 0;
  m_window = m_state.data() + 1;
  m_state_power = 0;
  m_resync_cnt = 0;
  m_gated_run = 0;
}

// Recompute the window power sum exactly.
void MultipathFilter::resync_state_power() {
  double sum = 0;
  for (unsigned int i = 0; i < m_filter_order; i++) {
    sum += std::norm(m_window[i]);
  }
  m_state_power = sum;
}

void MultipathFilter::initialize_coefficients() {
  // Uniform IPNLMS gains until the first update (only get_gains() reads them).
  for (unsigned int i = 0; i < m_filter_order; i++) {
    m_gain[i] = 1.0f / static_cast<float>(m_filter_order - 1);
  }
  m_gain[m_index_reference_point] = 0;
  for (unsigned int i = 0; i < m_index_reference_point; i++) {
    m_coeff[i] = MfCoeff(0, 0);
  }
  // Set the initial unity gain at the middle of the coefficients, where
  // [0 ... m_filter_order] stands for [-(stages * 3) ... 0 ... +stages].
  m_coeff[m_index_reference_point] = MfCoeff(1, 0);
  for (unsigned int i = m_index_reference_point + 1; i < m_filter_order; i++) {
    m_coeff[i] = MfCoeff(0, 0);
  }
}

// Apply a simple FIR filter for each input.
inline IQSample MultipathFilter::single_process(const IQSample filter_input) {
  // m_state[m_state_pos] still holds the sample written m_filter_order steps
  // ago, i.e. the one leaving the window; update the running power sum with
  // it before it is overwritten.
  m_state_power += std::norm(filter_input) - std::norm(m_state[m_state_pos]);
  // Store the newest sample twice so that the newest m_filter_order samples
  // stay contiguous: the window is [m_state_pos + 1, m_state_pos + 1 + N).
  m_state[m_state_pos] = filter_input;
  m_state[m_state_pos + m_filter_order] = filter_input;
  m_window = m_state.data() + m_state_pos + 1;
  m_state_pos++;
  if (m_state_pos == m_filter_order) {
    m_state_pos = 0;
  }
  IQSample output = IQSample(0, 0);
  // VOLK calculation, equivalent to:
  // for (unsigned int i = 0; i < m_filter_order; i++) {
  //   output += m_window[i] * m_coeff[i];
  // }
  volk_32fc_x2_dot_prod_32fc(&output, m_window, m_coeff.data(), m_filter_order);
  return output;
}

// Update coefficients by complex CMA with IPNLMS per-tap step sizes.
inline void MultipathFilter::update_coeff(const IQSample result) {

  // Input instant envelope
  const double env = std::norm(result);
  // error = [desired signal] - [filter output]
  const double error = if_target_level - env;

  // Window power for the adaptation gate below. The square norm of the input
  // window is kept incrementally in single_process() and recomputed exactly
  // every resync_interval updates to bound rounding drift.
  if (++m_resync_cnt >= resync_interval) {
    m_resync_cnt = 0;
    resync_state_power();
  }
  const double state_mag_sq_sum = std::max(0.0, m_state_power);

  // Skip the adaptation while the window power per tap is outside the band
  // around the IF AGC target level. After a strong burst the IF AGC needs
  // 0.1 to 0.4 s to bring the level back to 1.0; adapting with
  // error = 1 - |y|^2 of a signal far from the target moves the coefficients
  // to a wrong solution, which then stays. The coefficients are frozen in the
  // meantime.
  const double power_per_tap =
      state_mag_sq_sum / static_cast<double>(m_filter_order);
  if (!(power_per_tap >= adapt_power_min && power_per_tap <= adapt_power_max)) {
    // m_error is kept at its last value: this error is not used for the
    // adaptation, and the divergence check must not see it.
    if (m_gated_run < stall_updates) {
      m_gated_run++;
    }
    return;
  }
  m_gated_run = 0;

  // IPNLMS gains, over the m_filter_order - 1 non-reference taps:
  //   g_i = (1 - beta) / (2 (N - 1)) + (1 + beta) |w_i| / (2 ||w||_1 + eps)
  // The pinned reference tap (|w| = 1) is excluded from ||w||_1 and gets
  // g = 0. The gains sum to 1 (slightly less with eps), so that with
  // beta = -1 the update below is the NLMS one, except that the reference
  // sample is not part of the normalizer.
  // VOLK calculation, equivalent to:
  // for (unsigned int i = 0; i < m_filter_order; i++) {
  //   m_coeff_mag[i] = std::abs(m_coeff[i]);
  // }
  volk_32fc_magnitude_32f(m_coeff_mag.data(), m_coeff.data(), m_filter_order);
  float coeff_l1 = 0;
  volk_32f_accumulator_s32f(&coeff_l1, m_coeff_mag.data(), m_filter_order);
  coeff_l1 = std::max(0.0f, coeff_l1 - m_coeff_mag[m_index_reference_point]);
  const float gain_uniform = static_cast<float>(
      (1.0 - ipnlms_beta) / (2.0 * static_cast<double>(m_filter_order - 1)));
  const float gain_proportional = static_cast<float>(1.0 + ipnlms_beta) /
                                  (2.0f * coeff_l1 + ipnlms_epsilon);
  // Plain loop: one pass, vectorized by the compiler, instead of two VOLK
  // calls (scalar multiply and scalar add).
  for (unsigned int i = 0; i < m_filter_order; i++) {
    m_gain[i] = gain_uniform + gain_proportional * m_coeff_mag[i];
  }
  m_gain[m_index_reference_point] = 0;

  // Normalization: sum(g_i * |x_i|^2). The gains change on every update, so
  // this cannot be kept incrementally like m_state_power.
  // VOLK calculation, equivalent to:
  // for (unsigned int i = 0; i < m_filter_order; i++) {
  //   gain_weighted_power += m_gain[i] * std::norm(m_window[i]);
  // }
  volk_32fc_magnitude_squared_32f(m_window_mag_sq.data(), m_window,
                                  m_filter_order);
  float gain_weighted_power = 0;
  volk_32f_x2_dot_prod_32f(&gain_weighted_power, m_gain.data(),
                           m_window_mag_sq.data(), m_filter_order);
  // The power gate above keeps sum(|x_i|^2) >= adapt_power_min *
  // m_filter_order and every non-reference gain >= gain_uniform for
  // beta < 1, so this is positive except for a window which is zero at all
  // the non-reference taps; skip the coefficient update then, but still
  // record the error for get_error().
  if (!(gain_weighted_power > 0.0f)) {
    m_error = error;
    return;
  }

  // Step size mu = m_alpha / sum(g_i * |x_i|^2), about m_alpha since
  // abs(input_signal) ~= 1.0 at reference level 1.0 and the gains sum to
  // about 1.
  const float mu = static_cast<float>(m_alpha / gain_weighted_power);

  // Calculate correlation vector
  const float factor = static_cast<float>(error * mu);
  const MfCoeff factor_times_result =
      MfCoeff(factor * result.real(), factor * result.imag());

  // g_i * x_i; g_i is real, so conj(g_i * x_i) = g_i * conj(x_i) and the
  // existing multiply-conjugate-add kernel applies the per-tap step.
  volk_32fc_32f_multiply_32fc(m_gain_times_window.data(), m_window,
                              m_gain.data(), m_filter_order);
// Recalculate all coefficients
// VOLK calculation, equivalent to:
// for (unsigned int i = 0; i < m_filter_order; i++) {
//  m_coeff[i] += factor_times_result * m_gain[i] * std::conj(m_window[i]);
// }
// Note: always check if the result and the source vectors can overlap!
// For volk_32fc_x2_s32fc_multiply_conjugate_add_32fc(),
// the overlapping issue seems to be OK.
// Note 2: from VOLK 3.1.0 the API parameter type has been changed,
// handled in the following if-else-endif clause.
#if VOLK_VERSION < 030100
  // Before 3.1.0
  volk_32fc_x2_s32fc_multiply_conjugate_add_32fc(
      m_coeff.data(), m_coeff.data(), m_gain_times_window.data(),
      factor_times_result, m_filter_order);
#else
  // 3.1.0 and later (version inclusive)
  volk_32fc_x2_s32fc_multiply_conjugate_add2_32fc(
      m_coeff.data(), m_coeff.data(), m_gain_times_window.data(),
      &factor_times_result, m_filter_order);
#endif // VOLK_VERSION
  // Set the middle (position 0) coefficient to 1+0j (unity)
  m_coeff[m_index_reference_point] = MfCoeff(1, 0);
  // Set the latest error value for monitoring
  m_error = error;
}

// Process block samples.
bool MultipathFilter::process(const IQSampleVector &samples_in,
                              IQSampleVector &samples_out) {
#ifdef DEBUG_MULTIPATH_FILTER
  // Report the configuration on the first filtered block: FmDecoder constructs
  // this object even when disabled (dummy stage count 1). One instance, so a
  // function-local flag suffices. See doc/MF_DEBUG_CODE_20260726.md.
  static bool config_reported = false;
  if (!config_reported) {
    config_reported = true;
    fmt::println(
        stderr,
        "FM multipath filter configuration: filter_order: {}, alpha: {:.4g}, "
        "IPNLMS beta: {:.4g}",
        m_filter_order, m_alpha, ipnlms_beta);
  }
#endif // DEBUG_MULTIPATH_FILTER
  const unsigned int n = samples_in.size();
  if (n == 0) {
    // Do nothing, return as successful
    return true;
  }
  samples_out.resize(n);

  // Note: this is bitmask
  // Run the update every four (4) samples to reduce CPU load
  // This still maintain 384000/4 = 96000 times/sec update rate
  const unsigned int filter_interval = 0x03;
  for (unsigned int i = 0; i < n; i++) {
    IQSample output = single_process(samples_in[i]);
    // Note well: -ffast-math DISABLES NaN processing (-menable-no-nans), so DO
    // NOT specify it! Compare the output magnitude against divergence_limit,
    // not infinity (divergence shows long before overflow); NaN is rejected
    // too. See doc/MULTIPATH_FILTER_DESIGN_20260724.md §16.2.
    if (!(std::abs(output.real()) <= divergence_limit) ||
        !(std::abs(output.imag()) <= divergence_limit)) {
      return false;
    }
    samples_out[i] = output;
    if ((i & filter_interval) == 0) {
      // Update filter coefficients here
      update_coeff(output);
      // Check the error value the same way. With if_target_level = 1.0 the
      // error cannot legitimately leave a small neighbourhood of zero.
      if (!(std::abs(m_error) <= divergence_limit)) {
        return false;
      }
    }
  }
  assert(n == samples_out.size());
  return true;
}

// end
