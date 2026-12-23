# NLMS, PNLMS and IPNLMS: how they differ

Date: 2026-12-23

This note summarizes the differences between the normalized LMS (NLMS),
proportionate NLMS (PNLMS) and improved PNLMS (IPNLMS) algorithms, based on
the papers in `work/related-pdfs/` (list at the end). The last sections map
the algorithms to `MultipathFilter` in airspy-fmradion and explain why the
variable step size NLMS of [7] is not directly relevant to it.

## Summary

- **NLMS** gives every tap the same step size. Its convergence rate does not
  depend on the shape of the impulse response being identified.
- **PNLMS** gives each tap a step size roughly proportional to the magnitude
  of its current estimate, with a floor for small taps. It converges much
  faster than NLMS when the impulse response is sparse (few large taps), and
  more slowly than NLMS when the response is dispersive (energy spread over
  many taps).
- **IPNLMS** replaces the PNLMS gain rule (a maximum of a floor and |ĥ|) with
  a weighted sum of a uniform term and a proportional term. It converges as
  fast as PNLMS on sparse responses and is not slower than NLMS on dispersive
  ones. With its parameter set to −1 it is NLMS.

All three normalize the update so that the total step is held constant. In
PNLMS and IPNLMS this normalization keeps the steady-state misadjustment equal
to that of NLMS at the same step size [3, Appendix A].

## Notation

The papers use a real-valued echo canceler. In the notation of [1]:

- L is the filter length and n the time index.
- x(n) = [x(n) … x(n−L+1)]ᵀ is the input (excitation) vector.
- ĥ(n) = [ĥ₀(n) … ĥ_{L−1}(n)]ᵀ is the estimated impulse response.
- e(n) = y(n) − ĥᵀ(n−1) x(n) is the error.
- μ is the overall step size and δ a regularization constant.

## NLMS

Update [1, eq. (2)]:

    ĥ(n) = ĥ(n−1) + μ x(n) e(n) / (xᵀ(n) x(n) + δ_NLMS),   0 < μ < 2

The method was introduced by Nagumo and Noda as "learning identification"
[4]. Bershad [5] and Slock [6] analyze its convergence. Dividing by the input
power xᵀx removes the dependence of the step on the input level, which plain
LMS has.

For white Gaussian input and noise, Duttweiler gives [3, eqs. (5), (6)]:

- convergence rate R = (10/ln 10) · (1/L) · μ(2 − μ) dB per sample, fastest at
  μ = 1;
- steady-state error power P∞ = (σ_v²/σ_x²) · μ/(2 − μ) · σ_x² + σ_v², so
  the misadjustment noise grows roughly in proportion to μ.

The rate is inversely proportional to L and the same for every tap. A long
filter therefore converges slowly even when only a few taps are nonzero.
Typical echo cancelers use μ of about 0.1 [3].

## PNLMS

Duttweiler [3] proposed PNLMS for network echo cancelers. Their impulse
responses are nonzero over about 4 ms of a 32 or 64 ms window. Its update
[3, eqs. (9)–(14)] is:

    l∞(n)  = max{|ĥ₀(n)|, …, |ĥ_{L−1}(n)|}
    l'∞(n) = max{δ_p, l∞(n)}
    γ_l(n) = max{ρ · l'∞(n), |ĥ_l(n)|}
    g_l(n) = γ_l(n) / Σ_i γ_i(n)

    ĥ(n) = ĥ(n−1) + μ G(n−1) x(n) e(n) / (xᵀ(n) G(n−1) x(n) + δ_PNLMS),
    G = diag{g₀, …, g_{L−1}}

This is the form in [1, eqs. (4)–(7)]. Duttweiler writes it per tap with
g_l / ḡ and a running power estimate σ̂_x²; the two forms are equivalent
because the g_l sum to 1.

The parameters are:

- **ρ** sets the floor for small taps as a fraction of the largest tap.
  Without it, a tap whose estimate reaches zero would stay at zero. With
  ρ ≥ 1 all gains are equal and PNLMS is NLMS. Duttweiler recommends about
  5/L [3, Section IV]; [1] uses ρ = 0.01 at L = 512.
- **δ_p** keeps the gains from being 0/0 when all taps are zero, which happens
  after every reset. It affects only the first few updates. Its value is 0.01.

Properties reported in [3]:

- **Sparse response.** Convergence is much faster than NLMS for the first
  20 dB or so. After that the large taps are accurate and the error is
  dominated by the many small taps, which get little gain; convergence
  continues at about the NLMS rate (Figs. 5 and 7).
- **ρ too small.** After the initial phase, the small taps converge more
  slowly than with NLMS. With ρ = 0.001 they get about half the NLMS gain
  (Fig. 9).
- **Dispersive response.** For a random or slowly decaying response,
  convergence is slower than NLMS (Fig. 8). Duttweiler notes that real
  telephone echo paths do not look like this.
- **Misadjustment.** With the gains held fixed, the steady-state error is the
  same as for NLMS (eq. (6)), whatever the gains are. This holds because the
  normalization is by ḡ, the L1 norm of the gains; other norms would not give
  this result.
- **Stability.** The stability limit on μ depends weakly on the gains. It is
  about 2 when all gains are equal and lowest when all the gain is on one tap.
- **Cost.** About 3L multiplies per sample against 2L for NLMS with a running
  power sum, so 50 % more. The maximum operations in the gain rule are extra
  work on a DSP. Recomputing the gains only every few samples ("strobe-down")
  does not hurt as long as each tap's gain is updated at least every 8 or so
  samples [3, Section V-A].

PNLMS++ [1, eq. (8)], from Gay [2], alternates PNLMS and NLMS updates
(G = I) on alternate samples. This makes it less sensitive to the assumption
of a sparse response. It does not help responses that are between sparse and
dispersive.

## IPNLMS

Benesty and Gay [1] argue that the maximum in the PNLMS gain rule (choosing
between |ĥ_l| and a floor) is the cause of the slow convergence on dispersive
responses. When the estimate of a tap is still wrong, the proportional gain
it receives is also wrong. They replace the maximum by a weighted sum
[1, eqs. (9)–(15)]:

    k_l(n) = (1 − α)/(2L) + (1 + α) |ĥ_l(n)| / (2‖ĥ(n)‖₁ + ε),   −1 ≤ α < 1

    ĥ(n) = ĥ(n−1) + μ K(n−1) x(n) e(n) / (xᵀ(n) K(n−1) x(n) + δ_IPNLMS),
    K = diag{k₀, …, k_{L−1}}

Here ‖ĥ‖₁ = Σ|ĥ_l| and ε is a small positive number that avoids division by
zero when all taps are zero. Without ε the k_l sum to 1.

- The first term, (1 − α)/(2L), is the same for all taps. It is an average:
  it equals (1 − α)/2 times ‖ĥ‖₁/L divided by ‖ĥ‖₁. It replaces the ρ floor
  of PNLMS. Because it does not depend on the estimate of any one tap, it is
  not affected by errors in that estimate.
- The second term is proportional to |ĥ_l|, as in PNLMS.
- **α = −1** gives k_l = 1/L for all taps: IPNLMS is NLMS.
- **α close to 1** gives an almost purely proportional rule, like PNLMS.
- **Recommended values** are α = 0 or α = −0.5.
- **Regularization.** At start-up all k_l are (1 − α)/(2L), so the
  regularization should scale the same way:
  δ_IPNLMS = (1 − α)/(2L) · δ_NLMS (eq. (16)).

The rule has no maximum operations, so the extra cost over NLMS is one L1
norm and one gain per tap. This is the same order as PNLMS.

Simulations in [1] use L = 512, 8 kHz sampling, 39 dB SNR, μ = 0.2, α = 0,
δ_p = ρ = 0.01, δ_NLMS = σ_x², δ_PNLMS = δ_NLMS/L and δ_IPNLMS = δ_NLMS/(2L),
with white noise and speech input:

- **Sparse response** (Figs. 3 and 6). PNLMS and IPNLMS converge much faster
  than NLMS, with a small advantage for IPNLMS.
- **Dispersive response** (Figs. 4 and 7). IPNLMS behaves like NLMS, and
  PNLMS is slower.
- **Echo path shifted by 12 samples after 3 s** (Fig. 5). PNLMS and IPNLMS
  track better than NLMS.
- **α swept** over −1, −0.5, 0 and 0.5 (Figs. 8 and 9). α = 0 and α = −0.5
  work well on the sparse response. On the dispersive response α = −0.5 is
  a little better than NLMS.
- **Quasi-sparse response** (Fig. 10). IPNLMS converges faster than both NLMS
  and PNLMS.

The conclusion of [1] is that IPNLMS was never worse than NLMS in these
simulations. For very sparse responses it converged as fast as PNLMS. For
responses between sparse and dispersive it was faster than both.

## Comparison

| | NLMS | PNLMS | IPNLMS |
|---|---|---|---|
| Per-tap gain | 1/L, equal | max{ρ·max(δ_p, ‖ĥ‖∞), \|ĥ_l\|}, normalized | (1−α)/(2L) + (1+α)\|ĥ_l\|/(2‖ĥ‖₁+ε) |
| Gain for small taps | 1/L | floor ρ times the largest tap | uniform share (1−α)/2 of the total |
| Uses maximum operations | no | yes, eqs. (9)–(11) of [3] | no |
| Extra parameters | none | ρ, δ_p | α, ε |
| Reduces to NLMS when | — | ρ ≥ 1 | α = −1 |
| Sparse response | slow, rate ∝ 1/L | fast initial convergence | as fast as PNLMS |
| Dispersive response | reference | slower than NLMS | about NLMS, slightly faster with α = −0.5 |
| Steady-state misadjustment | μ/(2−μ) | same as NLMS (fixed-gain analysis) | same normalization as PNLMS |
| Multiplies per sample | 2L (running power) | about 3L, plus maxima | about 3L, plus one L1 norm |

## Mapping to MultipathFilter

`MultipathFilter` (`sfmbase/MultipathFilter.cpp`, `update_coeff()`) uses
IPNLMS with these changes from [1]:

- **Complex CMA error.** The error is if_target_level − |y|² (CMA with target
  1), not an echo-canceler error. The update is
  w_i += μ g_i e y conj(x_i).
- **Parameter names.** The code calls the IPNLMS mixing parameter β
  (`MF_IPNLMS_BETA`, default 0), because α is already the step-size numerator
  (`MF_ALPHA`, 0.1). The paper's α is the code's β, and the paper's μ
  corresponds to the code's α_eff = min(α · N/145, 0.5).
- **Reference tap.** The reference tap is pinned to 1 + 0j. It gets g = 0 and
  is left out of ‖w‖₁, so L in the gain formula becomes N − 1.
- **Regularization.** ε = 1e-3. There is no δ term in the normalizer.
  Instead, the update is skipped while the window power per tap is outside the
  gate around the IF AGC target, and when Σ g_i |x_i|² is not positive.
- **Update rate.** The gains are recomputed at every coefficient update. The
  coefficients are updated every 4 samples, which is within the strobe-down
  interval that Duttweiler found harmless [3, Section V-A].
- **β = −1.** This is NLMS except that the reference sample is not in the
  normalizer.

β = 0 is one of the two values recommended in [1].

The following is not stated in the papers; it is an inference about this
project. The inverse of a two-ray FM multipath channel is not reliably
sparse. For a non-minimum-phase channel it spreads over many taps. PNLMS could
then be slower than NLMS (as in [3, Fig. 8]), while IPNLMS with β = 0 keeps
half of the step uniform. doc/IPNLMS_20261222.md reports the measured result
on the synthetic two-ray channels: a mean post-discriminator SNR of 54.87 dB
with IPNLMS at α = 0.1, against 53.64 dB with NLMS, and a worst case of
0.29 dB below NLMS.

### Why NPVSS-NLMS is not directly relevant

The nonparametric variable step size NLMS (NPVSS-NLMS) of [7] keeps the
equal per-tap step of NLMS and scales the overall step by
1 − σ_v/σ̂_e(n), where σ_v² is the system noise power and σ̂_e²(n) a running
estimate of the error power. The step is set to 0 when σ̂_e(n) < σ_v.

`MultipathFilter` uses a fixed overall step α_eff. It has no variable step
size. The power gate stops the adaptation while the input level is outside
the band around the IF AGC target, but it does not change the step size
while the filter adapts.

The following points are not stated in [7]; they are inferences about this
project and have not been tested.

- **The noise power is not available.** NPVSS-NLMS needs σ_v², the power the
  error would have with a perfect filter. [7] estimates it during silences
  of the far-end speech. An FM broadcast carrier has no such pauses. The
  error power of a converged CMA equalizer depends on the SNR and the
  interference, which change while the receiver moves, so σ_v² would need a
  separate estimator.
- **The model does not match.** [7] derives the step from the supervised
  model y = hᵀx + v with white noise v. The CMA error 1 − |y|² is not the
  difference between a desired signal and the filter output, so the step
  formula of [7, eq. (9)] does not follow from it directly.
- **Overestimating σ_v stops the adaptation.** The step is 0 whenever
  σ̂_e < σ_v. If σ_v is set too high, the coefficients freeze as they do
  under the power gate, and the filter no longer follows a changing
  multipath channel.
- **What it could give.** If a usable σ_v estimate existed, a variable step
  could combine the fast start of a large α with the low misadjustment of a
  small α. In the simulation reported in doc/IPNLMS_20261222.md, α = 0.2
  converged faster, but the post-discriminator SNR scores there did not
  favor it over α = 0.1.
- **A lower error is not the target.** NPVSS-NLMS drives the error power
  down to σ_v². §17.1 of the multipath filter design document found that a
  lower CMA error does not mean better audio, so the benefit would have to
  be measured with the same SNR method.

## Sources

1. J. Benesty and S. L. Gay, "An improved PNLMS algorithm," Proc. IEEE
   ICASSP 2002, pp. II-1881–II-1884. doi:10.1109/ICASSP.2002.5744994.
   The paper itself lists the second author as Steven L. Gay (Bell
   Laboratories). The Scholars' Mine cover page lists him as Steven L.
   Grant.
2. (Cited in [1]) S. L. Gay, "An efficient, fast converging adaptive filter
   for network echo cancellation," Proc. Asilomar, 1998.
3. D. L. Duttweiler, "Proportionate normalized least-mean-squares adaptation
   in echo cancelers," IEEE Trans. Speech Audio Process., vol. 8, no. 5,
   pp. 508–518, Sept. 2000.
4. J. Nagumo and A. Noda, "A learning method for system identification,"
   IEEE Trans. Autom. Control, vol. AC-12, no. 3, pp. 282–287, June 1967.
5. N. J. Bershad, "Analysis of the normalized LMS algorithm with Gaussian
   inputs," IEEE Trans. Acoust., Speech, Signal Process., vol. ASSP-34,
   no. 4, pp. 793–806, Aug. 1986.
6. D. T. M. Slock, "On the convergence behavior of the LMS and the normalized
   LMS algorithms," IEEE Trans. Signal Process., vol. 41, no. 9,
   pp. 2811–2825, Sept. 1993.
7. J. Benesty, H. Rey, L. Rey Vega and S. Tressens, "A nonparametric VSS NLMS
   algorithm," IEEE Signal Process. Lett., vol. 13, no. 10, pp. 581–584,
   Oct. 2006. doi:10.1109/LSP.2006.876323.

The IPNLMS paper is a scanned image after its cover page. Its equations and
figures were read from page images rendered from the PDF, not from extracted
text. The NPVSS-NLMS paper has a text layer, but its equations do not
extract, so they were also read from rendered pages.
