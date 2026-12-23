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

#ifndef INCLUDE_MULTIPATHFILTER_H
#define INCLUDE_MULTIPATHFILTER_H

#include "SoftFM.h"

// MfCoeff = IQSample
using MfCoeff = std::complex<float>;
// MfCoeffVector = IQSampleVector with VOLK aligned allocator
using MfCoeffVector = volk::vector<MfCoeff>;
// Real-valued per-tap vectors (IPNLMS gains and work buffers)
using MfGainVector = volk::vector<float>;

// Multipath equalizer FIR filter, adapted by the constant modulus algorithm
// (CMA) with the improved proportionate NLMS (IPNLMS) per-tap step size.

class MultipathFilter {
public:
  // IF AGC target level is 1.0. For memorandum only: IfSimpleAgc ASSUMES a
  // reference level of 1.0.
  static constexpr double if_target_level = 1.0;

  // Step numerator at the reference order. With the IPNLMS gains g_i (sum just
  // below 1), mu = alpha / sum(g_i * |state_i|^2) ~ alpha (IF AGC keeps
  // |state| ~ 1), and the step of tap i is mu * g_i. With uniform gains this is
  // the NLMS step alpha / sum(|state|^2), except that the reference sample is
  // not part of the sum. alpha scales with the order.
  // Normalized CMA: the NLMS 0 < alpha < 2 bound does NOT apply; alpha = 1.0
  // diverges. See doc/MULTIPATH_FILTER_DESIGN_20260724.md §15.
  // 0.1 was chosen by post-discriminator SNR on the synthetic two-ray
  // channels; see doc/IPNLMS_20261222.md, "Choice of α". With IPNLMS,
  // 0.1 to 0.2 differ by 0.1 dB on average, and 0.2 is up to 1 dB worse on
  // the non-minimum-phase channel.
  // 0.4 at order 145 misconverged in simulation with both NLMS and IPNLMS.
#ifndef MF_ALPHA
#define MF_ALPHA 0.1
#endif
  static constexpr double alpha = MF_ALPHA;

  // Filter order at which alpha was tuned (stages = 36).
  static constexpr unsigned int alpha_reference_order = 145;

  // Upper bound on the scaled alpha, kept well below the measured divergence
  // point of 1.0. Binds from stages 181 upward (from 91 with alpha = 0.2).
#ifndef MF_ALPHA_MAX
#define MF_ALPHA_MAX 0.5
#endif
  static constexpr double alpha_maximum = MF_ALPHA_MAX;

  // IPNLMS proportionality parameter, -1 <= beta < 1.
  // beta = -1: uniform gains; NLMS, except that the reference sample is not
  // part of the normalizer.
  // beta = 0: half of the step spread uniformly, half in proportion to |w_i|.
  // Larger beta concentrates the step on the large taps (sparse echoes).
  // Reference: J. Benesty and S. L. Gay, "An improved PNLMS algorithm," Proc.
  // IEEE ICASSP 2002, pp. II-1881-II-1884, doi:10.1109/ICASSP.2002.5744994
#ifndef MF_IPNLMS_BETA
#define MF_IPNLMS_BETA 0.0
#endif
  static constexpr double ipnlms_beta = MF_IPNLMS_BETA;
  static_assert(ipnlms_beta >= -1.0 && ipnlms_beta < 1.0,
                "MF_IPNLMS_BETA must be in [-1, 1)");

  // Regularization of the L1 norm in the IPNLMS gain denominator, so that the
  // gains stay finite while all the non-reference taps are still zero (after
  // initialize_coefficients()). Small against the L1 norm of a converged
  // filter (~0.5 or more for a -6 dB echo).
  static constexpr float ipnlms_epsilon = 1e-3f;

  // Number of coefficient updates between exact recomputations of the
  // incrementally-maintained state power sum.
  static constexpr unsigned int resync_interval = 65536;

  // Divergence threshold for process() on the filter output components and the
  // error value (near 1 and 0 with the IF AGC); 10 trips ~6 orders of magnitude
  // before isfinite(). See doc/MULTIPATH_FILTER_DESIGN_20260724.md §16.2.
  static constexpr float divergence_limit = 10.0f;

  // Coefficient adaptation runs only while the window power per tap (the mean
  // of |x|^2 over the window; 1.0 with the IF AGC at its target) is within
  // [adapt_power_min, adapt_power_max]: -10 dB to +10 dB. Outside it, the
  // coefficients are frozen.
  static constexpr double adapt_power_min = 0.1;
  static constexpr double adapt_power_max = 10.0;

  // The adaptation is stalled when this many consecutive coefficient updates
  // (one per 4 samples: 1000 updates = 10.4 ms at 384 kHz) were skipped.
  static constexpr unsigned int stall_updates = 1000;

  // Construct multipath filter.
  // Note: the reference level is fixed to 1.0.
  // stages :: number of filter stages
  MultipathFilter(unsigned int stages);

  // Initialize filter coefficients.
  void initialize_coefficients();

  // Clear the delay line. Required after a divergence reset, otherwise the
  // non-finite sample which caused the reset stays in the delay line and
  // keeps poisoning the output until it ages out.
  void reset_state();

  // Process IQ samples and return filtered IQ samples. Return true on success
  // (or empty input), false if the output or error left divergence_limit
  // (including NaN and inf).
  bool process(const IQSampleVector &samples_in, IQSampleVector &samples_out);

  // True if the coefficient updates have been skipped for stall_updates
  // consecutive updates, that is, the level has been out of the adaptation
  // band for a while (a strong burst, or a long deep fade). The caller should
  // bypass the filter until the level is back. reset_state() clears it.
  bool is_adaptation_stalled() const { return m_gated_run >= stall_updates; }

  // Obtain the latest error value.
  double get_error() const { return m_error; }

  // Obtain the internal filter coefficient.
  const MfCoeffVector &get_coefficients() const { return m_coeff; }

  // Obtain the IPNLMS per-tap gains of the latest coefficient update (sum just
  // below 1 because of ipnlms_epsilon; the reference tap is 0). Not changed by
  // reset_state() or by updates skipped by the power gate.
  const MfGainVector &get_gains() const { return m_gain; }

  // Note: there is no get_reference_level(). The reference tap is pinned to
  // 1+0j at the end of every update, so such an accessor could only ever
  // return 1.0. If the constraint is ever softened, add it back.

private:
  // Process single value.
  inline IQSample single_process(const IQSample filter_input);

  // Update coefficient.
  inline void update_coeff(const IQSample result);

  // Recompute the state power sum from scratch, to bound the drift of the
  // incrementally-maintained m_state_power.
  void resync_state_power();

  // Data members.
  const unsigned int m_stages;
  const unsigned int m_index_reference_point;
  const unsigned int m_filter_order;
  const double m_alpha;
  MfCoeffVector m_coeff;
  // IPNLMS per-tap gains g_i, recomputed on every coefficient update.
  MfGainVector m_gain;
  // Work buffers for update_coeff(), allocated once: |w_i|, |x_i|^2, and
  // g_i * x_i.
  MfGainVector m_coeff_mag;
  MfGainVector m_window_mag_sq;
  MfCoeffVector m_gain_times_window;
  // Ring buffer of 2 * m_filter_order elements holding each input sample
  // twice, so that the newest m_filter_order samples are always readable as
  // one contiguous span (m_window) without shifting the whole vector.
  MfCoeffVector m_state;
  const MfCoeff *m_window;
  unsigned int m_state_pos;
  // Running sum of |m_state[i]|^2 over the window, maintained incrementally.
  double m_state_power;
  unsigned int m_resync_cnt;
  // Number of consecutive coefficient updates skipped by the power gate.
  unsigned int m_gated_run;
  double m_error;
};

#endif
