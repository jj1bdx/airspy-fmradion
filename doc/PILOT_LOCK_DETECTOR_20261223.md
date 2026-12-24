# Design statement: coherence-based pilot lock detector

2026-12-23 · Kenji Rikitake

## Summary

The 19 kHz pilot lock decision in [airspy-fmradion](https://github.com/jj1bdx/airspy-fmradion) should use the phase coherence of the pilot, not its level. In simulation, the old level-based detector reported stereo 98% of the time on noise alone. The coherence-based detector never did, and it locked onto real pilots in about 71 ms instead of 203 ms.

Status: simulated, then integrated into `PilotPhaseLock` on 2026-12-24 as `include/PilotLockDetector.h`. Of the acceptance tests listed under "Limits and acceptance tests", the `piano_iqtest.wav` run and the empty-channel test are done, and the fading and mono tests are partly done; see the list for what is still open. The PLL loop itself does not change.

## Problem

The old `locked()` accepted strong noise as a pilot. In `PilotPhaseLock` at commit b643f00, it returned true when `2 * m_pilot_level` had stayed above `minsignal` (0.001) for 0.2 s, checked once per block.

The pilot level is the magnitude of the filtered I/Q phasor, so it grows with noise as well as with a pilot. With no pilot at 0 dB CNR, the simulated level averaged 0.019, which is 19 times the threshold. A fixed level threshold cannot separate the two cases reliably, because the noise level depends on reception conditions.

This had two effects:

- Weak mono stations and empty channels were decoded as stereo, which added L−R noise to the audio.
- PPS events continued after the signal was lost, because lock was rarely dropped.

## Requirements

The design meets all six proposed requirements in simulation.

| ID | Requirement | Simulated result |
| --- | --- | --- |
| R1 | No false lock without a pilot, at any CNR | 0% locked in 8 conditions |
| R2 | Continuous lock on a 0.1-level pilot down to 4 dB CNR | 100% locked, down to 0 dB |
| R3 | Lock faster than the old detector's 203 ms at 4 dB CNR or better | 71–76 ms |
| R4 | Unlock within 100 ms after the pilot or signal disappears | 17–36 ms |
| R5 | No change to PLL coefficients or loop dynamics | Detector only reads PLL signals |
| R6 | No added trigonometric calls per sample | Reuses `psin` and `pcos` |

CNR is measured over the full 384 kHz complex bandwidth. Times are medians of 16 runs.

Judging stereo audio quality, blending to mono and replacing the PLL are outside this design.

## Design

The detector measures how much of the signal power near 19 kHz is in phase with the PLL. A locked pilot gives a steady I and a zero-mean Q, while noise gives both a random sign.

```mermaid
flowchart TD
    PLL["Existing PilotPhaseLock loop (unchanged)"]
    MIX["Mix<br/>I = psin × x<br/>Q = pcos × x"]
    DEC["Decimate<br/>3rd-order CIC to 1 kHz"]
    AVG["Average<br/>I and I² + Q² over 50 ms"]
    COH["Coherence C<br/>mean(I)² / mean(I² + Q²)"]
    DCD["Decide<br/>hysteresis on C, level check"]
    PLL -->|"psin, pcos, x at 384 kHz"| MIX
    MIX --> DEC --> AVG --> COH --> DCD
    COH --> OUT1["coherence(), snr()"]
    DCD --> OUT2["locked()"]
```

*Pilot lock detector signal path. The detector reads the PLL signals and feeds nothing back.*

### Coherence

```math
C = \frac{\overline{I}^{\,2}}{\overline{I^2 + Q^2}}, \qquad 0 \le C \le 1
```

C is close to 1 for a clean pilot in phase with the PLL, and close to 0 for noise. Scaling the input does not change it. If mean I is negative, C is set to 0, because the PLL is not at its correct phase.

The pilot-to-noise power ratio in a 550 Hz band centered on 19 kHz follows as `snr()` = C / (1 − C). The 550 Hz is the noise bandwidth of the decimation filter, described below.

### Lock rule

| Transition | Coherence | Level (mean I) |
| --- | --- | --- |
| Unlocked to locked | C > 0.7 | and mean I > 0.02 |
| Locked to unlocked | C ≤ 0.3 | or mean I ≤ 0.01 |

Mean I is scaled to equal the pilot amplitude. The gap between the two thresholds prevents rapid switching.

The unlock threshold was 0.5 in the simulation and was lowered to 0.3 on 2026-12-24, before any fading test. All simulated results in this memo, including the unlock times under R4 and in Verification, were measured with 0.5 and have not been remeasured with 0.3. A lower threshold can make unlocking slower.

The lock threshold C > 0.7 corresponds to a pilot-to-noise ratio of +3.7 dB in the 550 Hz band, and the unlock threshold C ≤ 0.3 to −3.7 dB. On a weak off-air stereo station (76.5 MHz, 2026-12-24, carrier-to-noise ratio about 9.6 dB with another station 100 kHz below), the pilot was about −2.7 dB above the noise in this band, so the detector locked only briefly and decoded the station almost entirely in mono. The old level-based detector reported stereo 99.3% of the time, with the same pilot level as on an empty channel. The station is too weak to be listened to in stereo, so mono is the intended result, and the lock threshold stays at 0.7.

### Parameters

| Constant | Value | Purpose |
| --- | --- | --- |
| `rate` | 384 samples | Gives a 1 ms update; the filter nulls include the 38 kHz mixing image |
| CIC order | 3 | Rejects program audio, which is much stronger than the pilot |
| `alpha` | 0.02 per update | Sets a 50 ms averaging time constant |
| `c_on`, `c_off` | 0.7, 0.3 | Lock and unlock thresholds |
| `min_level` | 0.02 | Secondary check against weak coherent tones |

Both averages start at zero, so C also rises from zero. For a clean, locked pilot it reaches 0.7 after about 60 ms, which provides the confirmation delay without a separate counter.

### Decimation filter: 3-stage CIC

After mixing with the PLL's `psin` and `pcos`, the pilot is at 0 Hz and every other part of the MPX signal is at least 4 kHz away from it. The decimation filter keeps the band around 0 Hz, removes the rest, and reduces the rate from 384 kHz to 1 kHz. The decimation factor is R = 384 input samples per output, the constant `rate` in the code. The I and Q paths use the same filter.

**What a 3-stage CIC is.** A third-order CIC (cascaded integrator-comb) filter is three moving-sum filters of length R in series. Each moving sum is a boxcar window of R samples, so the three together have an impulse response 3R samples long, shaped like a quadratic spline: a rising parabola over the first R samples, a rounded top over the middle R, and a falling parabola over the last R. A conventional implementation uses three integrators at the input rate and three differencing (comb) stages at the output rate.

**How the class computes it.** `push()` applies the 3R-sample window directly, without integrators. Output windows advance by R samples and are 3R samples long, so every input sample belongs to three output windows. At position n in a block of R samples (`m_n`), with u = n/R and v = 1 − (n + 1)/R, the sample is added to three accumulators with these weights:

| Accumulator | Weight | Part of the window | Output it belongs to |
| --- | --- | --- | --- |
| `m_i[0]`, `m_q[0]` | w0 = v²/2 | Falling edge | The output at the end of this block |
| `m_i[1]`, `m_q[1]` | w1 = (1 + 2uv)/2 | Top | The output one block later |
| `m_i[2]`, `m_q[2]` | w2 = u²/2 | Rising edge | The output two blocks later |

At the end of each block, the output is `m_i[0]` plus the partial sums carried from the two previous blocks (`m_ci1`, and `m_cq1` for Q), multiplied by 2/R. The partial sums for the next two outputs are then shifted into `m_ci1` and `m_ci2`, and the accumulators are cleared. The state is five values per path and no sum grows without bound, unlike the integrators of a conventional CIC in floating point. The cost per input sample is the three weights, the two mixing products and six multiply-adds.

**Properties.** These follow from the weights and were checked numerically:

- The window is symmetric, so the filter has linear phase with a delay of 1.5 output samples (1.5 ms).
- The three weights of every input sample add up to the same value, (1 + (1 − 1/R)²)/2. Because of this, a tone at any multiple of 1 kHz gives an output of exactly zero. These nulls include 38 kHz, where the pilot's mixing image and RDS land.
- The weights are samples of the continuous quadratic spline, not the exact convolution of three discrete boxcars. The two windows differ by at most 0.09% of the peak value, and their sidelobe peaks agree within 0.003 dB. The nulls are simple zeros, whereas the exact CIC has triple zeros. This makes no practical difference, because both are below −140 dB within ±100 Hz of 38 kHz.
- The DC gain is 1.9948. The mixed pilot A sin θ × sin θ has a DC term of A/2, so mean I equals the pilot amplitude A to within 0.26% (−0.023 dB).
- The equivalent noise bandwidth at the filter output is 550 Hz (two-sided). At the input, this is a 550 Hz wide band centered on 19 kHz. `snr()` is the pilot-to-noise ratio in this band.

![Window and magnitude response of the PilotLockDetector decimation filter](pilot-lock-detector-cic-response.png)

*Decimation filter. Top left: the 3R-sample window, built from the three weights. Top right: magnitude response from 0 to 5 kHz. Bottom: magnitude response from 0 to 80 kHz, with the regions where parts of the MPX signal land after mixing with 19 kHz. Computed from the weights in `push()` by `pilot-lock-detector-cic-response.py`.*

| Frequency after mixing | Origin in the MPX signal | Response |
| --- | --- | --- |
| 0 Hz | Pilot (wanted) | 0 dB |
| 262 Hz | – | −3 dB |
| 366 Hz | – | −6 dB |
| 500 Hz | – (output Nyquist frequency) | −11.7 dB |
| 1.43 kHz, 2.46 kHz, 3.47 kHz | – (first three sidelobes) | −39.8, −53.5, −62.4 dB |
| 4 to 34 kHz | L+R audio (0 to 15 kHz), lower image of the L−R subcarrier | −69.0 dB or less |
| 38 kHz ±100 Hz | Mixing image of the pilot, RDS (57 kHz) | −147 dB or less |
| 42 to 72 kHz | Upper image of the L−R subcarrier | −127 dB or less |
| 76 kHz ±100 Hz | RDS upper image | −159 dB or less |

The third order is needed because program audio is much stronger than the pilot: the worst case, at 4.48 kHz, is still 69 dB down. A first-order filter (a single boxcar) would have sidelobes only about 13 dB down at 1.5 kHz and about 23 dB down at 4.5 kHz.

At 500 Hz, the response is only 11.7 dB down, so noise between 500 Hz and 1 kHz aliases into the 1 kHz output. This does not bias C, because aliasing moves noise power in frequency without changing it, and C uses the total power I² + Q². The frequencies that would alias to near 0 Hz, which are the multiples of 1 kHz, are at the nulls.

## Integration

The detector is one header-only class, `PilotLockDetector`, owned by `PilotPhaseLock` as `m_lock_detector`. Its input is one call per MPX sample, placed after `psin`, `pcos` and `x` are computed:

```cpp
m_lock_detector.push(psin, pcos, x);
```

1. Return `m_lock_detector.locked()` from `PilotPhaseLock::locked()`.
2. Set `was_locked` from `locked()` at the start of each block.
3. Remove the `m_lock_cnt` update, together with `m_lock_cnt`, `m_lock_delay` and `minsignal`.
4. Change the PPS reset condition to `if (!locked())`.

These steps were applied on 2026-12-24. `get_pilot_level()` and the 38 kHz output stay as they are. `PilotLockDetector` also provides `coherence()` for logging and `snr()` for a possible stereo/mono decision, and `PilotPhaseLock` and `FmDecoder` pass them on as `get_pilot_coherence()` and `get_pilot_snr()`. Both return the latest value, which is updated every 1 ms. The detector also keeps the lowest coherence at its 1 ms rate, read with `coherence_min()` and restarted with `reset_coherence_min()`; `PilotPhaseLock` and `FmDecoder` pass these on as `get_pilot_coherence_min()` and `reset_pilot_coherence_min()`. The FM status line shows `C=` after the pilot level, for example `Pilot= 0.103847:C= 0.9996`: `main.cpp` reads the lowest coherence and restarts it at each status update, so a dip within a block is shown regardless of the block length. With `-M` (stereo disabled) the pilot PLL does not run and `C=` shows 0. `snr()` is not shown.

## Verification

The two cases separate clearly: without a pilot, C never exceeded 0.13 in about 15 minutes of simulated signal. With a pilot, it stayed above 0.93 at 4 dB CNR or better.

| CNR | Pilot present, lowest C | No pilot, highest C |
| --- | --- | --- |
| 40 dB | 1.000 | 0.059 |
| 20 dB | 1.000 | 0.103 |
| 10 dB | 0.997 | 0.099 |
| 6 dB | 0.978 | 0.118 |
| 4 dB | 0.933 | 0.113 |
| 2 dB | 0.801 | 0.095 |
| 0 dB | 0.512 | 0.119 |
| Noise only | – | 0.132 |

*Worst-case coherence over 16 runs of 8 s, measured after the first second.*

### Comparison with the old detector

| CNR | False lock, old | False lock, new | Lock time, old | Lock time, new |
| --- | --- | --- | --- | --- |
| 20 dB | 0% | 0% | 203 ms | 71 ms |
| 6 dB | 6% | 0% | 203 ms | 71 ms |
| 4 dB | 50% | 0% | 203 ms | 76 ms |
| 2 dB | 79% | 0% | 203 ms | 92 ms |
| 0 dB | 91% | 0% | 203 ms | 213 ms |

False lock is the fraction of time locked with no pilot, after the first second. On noise with no FM signal, the old detector was locked 98% of the time and the new one 0%. With a pilot, both stayed locked at every CNR in the table.

| Event at 20 dB CNR | Unlock time, old | Unlock time, new |
| --- | --- | --- |
| Pilot turned off, FM signal remains | 21 ms | 36 ms |
| Signal lost, noise only | 3 of 16 runs unlocked within 3 s | 17 ms |

### Method

The test compiled the real `PilotPhaseLock` class from commit b643f00. Each signal was a full FM modulation and demodulation at 384 kHz with noise-like stereo audio. The pilot had a level of 0.1, a 1 Hz frequency offset and a random starting phase. The simulation had no IF filter, multipath or fading.

## Alternatives considered

Coherence was chosen because it needs no absolute noise calibration and works with the existing PLL.

| Alternative | Reason not chosen |
| --- | --- |
| Raise the level threshold | Noise level varies with reception, so any fixed value can fail; also rejects weak pilots |
| Compare pilot amplitude with the noise measured by a Kalman tracker | Separates pilot from noise in simulation, but requires a new tracker |
| Replace the PLL with a Kalman tracker | Faster lock and lower jitter in simulation, but a larger change that the false stereo problem does not require |

## Limits and acceptance tests

Fading is the main untested risk, because it could push C below the 0.3 unlock threshold on a usable station.

- **Coherent interference:** a steady spurious tone at 19 kHz also gives high coherence. Only the level check can reject it.
- **Weak pilots:** a station with a pilot level below 0.02 never locks. The nominal level is 0.1.
- **Lock is not audio quality:** at 0 dB CNR the pilot is detectable, but L−R audio will be very noisy.
- **Phase at lock:** at 6 dB CNR or better, the PLL was still up to 0.11 rad off when lock was declared. It then continues to settle.
- **Sample rate:** the decimation and time constants assume 384 kHz. A `static_assert` in `PilotPhaseLock.h` stops the build if `PilotPhaseLock::sample_rate_if` differs from 384 kHz. It does not check `FmDecoder::sample_rate_if`, which is a separate constant.

Before merging:

- [x] Run on `piano_iqtest.wav` and confirm continuous lock (2026-12-24: one lock, no loss, with `c_off` = 0.5 and 0.3)
- [ ] Run on a recording with multipath or fading, and log the lowest `coherence()` (2026-12-24: four off-air stations received with an Airspy HF+, 120 s each, stayed locked with a lowest C of 0.558, but no fade of 6 dB or more occurred; a fifth, weak station at 76.5 MHz had no fade either, and stayed mostly in mono, as intended; see "Lock rule")
- [x] Run on an empty channel through the real IF filter, and confirm no lock (2026-12-24: 97.0 MHz with an Airspy HF+, 120 s: no lock, highest C 0.113; the old detector was locked 98.0% of the time. The noise was impulsive local interference, not Gaussian noise)
- [ ] Run on a mono station, and confirm no lock (2026-12-24: an unmodulated 100 MHz carrier from a GPSDO gave no lock in 120 s, highest C 0.119, but the old detector did not lock on it either; a weak or noisy mono signal is still to be tested)
- [ ] Confirm that PPS events stop on signal loss and restart after relock (passed in a synthetic test with 2048-sample blocks; not yet run on a recording)
- [ ] Measure the added CPU load (about 2 ns per sample in an isolated benchmark on arm64; not yet measured in the running decoder)

`c_off` has already been lowered from 0.5 to 0.3 for fading, before the fading test. 0.3 is still above the 0.13 maximum seen without a pilot. If fading still causes unwanted unlocks, log C and mean I at each unlock to see which of the two conditions caused it.

## Source code: include/PilotLockDetector.h

This is the class in `include/PilotLockDetector.h`, without the file's license header and include guard. It has no dependencies beyond the C++ language. It differs from the class used in the simulation in these ways, none of which changes the computation except `c_off`: the names `signal_i`, `signal_q` and `rate` (`I`, `Q` and `R` in the simulation), `inline` on all methods, clang-format formatting, corrected comments, and `c_off` = 0.3 (0.5 in the simulation).

```cpp
// Pilot lock detector: coherence of the pilot in a 550 Hz band around
// 19 kHz, relative to the PLL phase. Call push() once per MPX sample, with the
// PLL's own sin/cos. Independent of signal level. Assumes a 384 kHz sample
// rate.
class PilotLockDetector {
public:
  static constexpr int rate = 384; // input samples per output (1 ms update)
  static constexpr double alpha = 0.02;     // 50 ms averaging
  static constexpr double c_on = 0.7;       // declare lock above this
  static constexpr double c_off = 0.3;      // drop lock below this
  static constexpr double min_level = 0.02; // nominal pilot level is 0.1

  inline void push(double psin, double pcos, double x) {
    // Close to a third-order CIC response: three overlapping windows sampled
    // from a quadratic spline, with nulls at multiples of 1 kHz, so audio and
    // the 38 kHz image are rejected.
    const double u = m_n * (1.0 / rate), v = 1 - (m_n + 1) * (1.0 / rate);
    const double w[3] = {0.5 * v * v, 0.5 * (1 + 2 * u * v), 0.5 * u * u};
    const double i = psin * x, q = pcos * x;
    for (int k = 0; k < 3; k++) {
      m_i[k] += w[k] * i;
      m_q[k] += w[k] * q;
    }
    if (++m_n < rate) {
      return;
    }
    m_n = 0;
    const double signal_i = (m_ci1 + m_i[0]) * (2.0 / rate);
    const double signal_q = (m_cq1 + m_q[0]) * (2.0 / rate);
    m_ci1 = m_ci2 + m_i[1];
    m_ci2 = m_i[2];
    m_cq1 = m_cq2 + m_q[1];
    m_cq2 = m_q[2];
    for (int k = 0; k < 3; k++) {
      m_i[k] = m_q[k] = 0;
    }
    // Both averages start at 0, so the ratio also ramps from 0: this gives
    // the confirmation delay without a separate counter.
    m_mean_i += alpha * (signal_i - m_mean_i);
    m_power += alpha * (signal_i * signal_i + signal_q * signal_q - m_power);
    const double c = coherence();
    if (c < m_coherence_min) {
      m_coherence_min = c;
    }
    if (m_locked) {
      m_locked = c > c_off && m_mean_i > 0.5 * min_level;
    } else {
      m_locked = c > c_on && m_mean_i > min_level;
    }
  }

  // 1: clean pilot in phase; near 0: noise or no lock.
  inline double coherence() const {
    return (m_mean_i > 0 && m_power > 0) ? m_mean_i * m_mean_i / m_power : 0;
  }
  // Pilot power / noise power in the 550 Hz band around 19 kHz (linear).
  inline double snr() const {
    const double c = coherence();
    return c < 1 ? c / (1 - c) : 1e12;
  }
  inline bool locked() const { return m_locked; }
  // Lowest coherence since the last reset_coherence_min(); 1 if no update.
  // Only one reader (the status line) should reset it.
  inline double coherence_min() const { return m_coherence_min; }
  // Start a new interval for coherence_min().
  inline void reset_coherence_min() { m_coherence_min = 1.0; }

private:
  int m_n = 0;
  double m_i[3] = {}, m_q[3] = {};
  double m_ci1 = 0, m_ci2 = 0, m_cq1 = 0, m_cq2 = 0;
  double m_mean_i = 0, m_power = 0;
  double m_coherence_min = 1.0;
  bool m_locked = false;
};
```
