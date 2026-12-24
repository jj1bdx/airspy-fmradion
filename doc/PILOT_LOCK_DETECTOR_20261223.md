# Design statement: coherence-based pilot lock detector

2026-12-23 · Kenji Rikitake

## Summary

The 19 kHz pilot lock decision in [airspy-fmradion](https://github.com/jj1bdx/airspy-fmradion) should use the phase coherence of the pilot, not its level. In simulation, the old level-based detector reported stereo 98% of the time on noise alone. The coherence-based detector never did, and it locked onto real pilots in about 71 ms instead of 203 ms.

Status: simulated, then integrated into `PilotPhaseLock` on 2026-12-24 as `include/PilotLockDetector.h`. Of the acceptance tests listed under "Limits and acceptance tests", the `piano_iqtest.wav` run, the empty-channel test and the CPU load measurement are done, and the fading, mono and PPS tests are partly done; see the list for what is still open, "Off-air tests" and "Off-air PPS test" for the results with an Airspy HF+, and "CPU usage test" for the CPU load. The PLL loop itself does not change.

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

The lock threshold C > 0.7 corresponds to a pilot-to-noise ratio of +3.7 dB in the 550 Hz band, and the unlock threshold C ≤ 0.3 to −3.7 dB. On a weak off-air stereo station (76.5 MHz, 2026-12-24, carrier-to-noise ratio about 9.6 dB with another station 100 kHz below), the pilot was about −2.7 dB above the noise in this band, so the detector locked only briefly and decoded the station almost entirely in mono. The old level-based detector reported stereo 99.3% of the time, with the same pilot level as on an empty channel. The station is too weak to be listened to in stereo, so mono is the intended result, and the lock threshold stays at 0.7. See "Weak stereo station: 76.5 MHz" under "Off-air tests".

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

## Off-air tests

On 2026-12-24, the coherence-based pilot lock detector (`e4698e9`, `c_off` = 0.3) was compared with the old level-based detector (`0a0a94e`) on four FM stations received with the Airspy HF+: 82.5 and 89.7 MHz (stable), and 81.9 and 85.1 MHz (less stable), on an empty channel at 97.0 MHz, and on an unmodulated 100 MHz carrier from a GPSDO in place of a mono station. Each was recorded once for 120 s, and both builds decoded the same recording.

- Neither detector lost lock after the first lock, at any station.
- The new detector locked in 63 to 101 ms; the old one in 202 ms.
- The lowest coherence C was 0.558 (81.9 MHz). No block came near the unlock threshold of 0.3, and none went below the old threshold of 0.5.
- After both builds had locked (0.19 s), the decoded audio of the two builds was byte-identical at every station.
- **No fading occurred during the recordings.** No station had a fade of 6 dB or more. This test therefore does not answer whether the detector holds lock through deep fades; it shows only that it does not unlock on these stations under the conditions at the time.
- Most of the dips in C below 0.7 were caused by splices in the recordings (lost or repeated blocks of samples), not by the radio channel. The detector stayed locked through all of them.
- **Empty channel (97.0 MHz):** the old detector reported stereo 98.0% of the time and the new one never did. The highest C was 0.113. The noise on this channel was impulsive local interference, not a Gaussian noise floor.
- **Mono carrier (100.0 MHz, GPSDO):** neither detector locked, and the decoded audio of the two builds was byte-identical. The highest C was 0.119. The signal was so clean that the old detector's level stayed far below its threshold too, so this case does not separate the two detectors.
- **Weak stereo station (76.5 MHz), tested later with `74a6604`:** the station was received at a C/N of about 9.6 dB, at the FM threshold, with a second stereo station 100 kHz below it. Again no fade of 6 dB or more occurred. The pilot is present, but at about −2.7 dB SNR in the detector's 550 Hz band, so C stayed mostly below 0.3. The new detector reported stereo on 1.1% of the status lines and the old one on 99.3%, with a pilot level equal to that of the empty channel. The new detector decodes this station almost entirely in mono. The station is too weak to be listened to in stereo, so mono is the intended result, and the lock threshold stays at C > 0.7.

### Setup

| Item | Value |
| --- | --- |
| Receiver | Airspy HF+, firmware R6.0.1-CD, libairspyhf 1.8.1 |
| Recording | `airspyhf_rx -z -a 768000 -n 92160000` (120 s, float32 IQ) |
| Tuning | 192 kHz (Fs/4) below the station, as `AirspyHFSource` tunes at 768 kS/s |
| Time | 2026-12-24, 01:58:43 to 02:06:45 UTC, one station after another; 97.0 MHz at 02:20:01 to 02:22:01 UTC; 100.0 MHz ending at 02:32:22 UTC |
| Old build | `0a0a94e` (level-based lock detector) |
| New build | `e4698e9` (coherence-based lock detector, `c_off` = 0.3) |
| Decoding | `-m fm -t filesource -c filename=...,freq=<tuned Hz>,srate=768000,raw,format=FLOAT,zero_offset,blklen=4096 -q -R <file>` |

`-z` stops `airspyhf_rx` from sending AGC and LNA commands. airspy-fmradion does not send them either.

Notes on the method:

- The stations were recorded and then decoded, instead of being decoded live, so that both builds received exactly the same signal. With live decoding, the two builds would have run at different times and seen different conditions.
- `zero_offset` makes the file source use the same Fs/4 converter as the live HF+ path.
- `blklen=4096` gives blocks of 4096 input samples (2048 IF samples, 5.33 ms), the block size of the live HF+. Lock is checked once per block.
- The multipath filter (`-E`) was not used.

Both builds were compiled separately, with logging added for this test only. The logging is not committed and does not change the computation.

- **Both builds:** at the end of every block, `PilotPhaseLock::process()` prints the time, the lock state and the pilot level.
- **New build only:** the block line also gives the lowest and highest C within the block and the latest C and mean I. A separate line is printed at every lock or unlock, with the condition that caused it.

The received channel level was measured from the recordings. The station was shifted to 0 Hz, low-pass filtered at 100 kHz (255-tap Kaiser-windowed sinc), and averaged over the same 4096-sample blocks. The noise reference is a 50 kHz band 228 kHz below the station, where the band was clear.

### Results

#### Signal conditions

| | 82.5 MHz | 89.7 MHz | 81.9 MHz | 85.1 MHz |
| --- | --- | --- | --- | --- |
| Channel level, median (dBFS) | −14.3 | −14.5 | −45.2 | −39.4 |
| Channel minus noise reference (dB) | 70.3 | 71.4 | 35.8 | 42.1 |
| Standard deviation of the level (dB) | 0.13 | 0.23 | 0.67 | 0.70 |
| Peak-to-peak in 1 s, median / maximum (dB) | 0.51 / 1.02 | 1.05 / 1.46 | 2.84 / 4.41 | 2.34 / 3.64 |
| Fades of 6 dB or more / 10 dB or more | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |

The 81.9 MHz maximum leaves out the first block, which is a startup transient 13 dB above the median.

The two less stable stations had a lower signal-to-noise ratio and three to five times the level variation of the stable ones. None of them faded deeply.

The level variation is not pure propagation fading. On all four stations, the channel level is strongly anti-correlated with the PLL pilot level (r = −0.84 to −0.97). It is flat during quiet passages and busy otherwise, so it appears to follow the modulation. The cause was not determined.

#### Lock behavior

C and mean I are taken from 1 s after the first lock to the end.

| | 82.5 MHz | 89.7 MHz | 81.9 MHz | 85.1 MHz |
| --- | --- | --- | --- | --- |
| First lock, old / new (ms) | 202 / 63 | 202 / 101 | 202 / 101 | 202 / 101 |
| Unlocks after first lock, old / new | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 |
| Lowest C (time, s) | 0.667 (70.47) | 0.644 (93.56) | 0.558 (107.37) | 0.950 (43.75) |
| C, 0.1 / 1 / 50 percentiles | 0.932 / 0.996 / 1.000 | 0.714 / 0.992 / 0.997 | 0.784 / 0.959 / 0.990 | 0.959 / 0.972 / 0.992 |
| Blocks with C < 0.7 / < 0.5 / ≤ 0.3 | 3 / 0 / 0 | 17 / 0 / 0 | 12 / 0 / 0 | 0 / 0 / 0 |
| Lowest mean I | 0.087 | 0.078 | 0.063 | 0.081 |
| Lowest pilot level | 0.058 | 0.055 | 0.048 | 0.074 |

"Blocks" are the 22500 blocks of 5.33 ms in each recording. A block's C is the lowest value within the block.

The lowest mean I was 0.063, six times the unlock level of 0.01, so the level condition never came close to causing an unlock. The pilot level reported by the PLL was the same in both builds.

![Channel level and pilot coherence of the four stations](pilot-lock-detector-offair-levels.png)

*Channel level relative to its median (upper panel of each pair) and the lowest C per block in the new build (lower panel), with the lock (0.7) and unlock (0.3) thresholds.*

On 81.9 and 85.1 MHz, C varies between about 0.93 and 1.0 with the channel level, but this variation is far from either threshold.

#### Decoded audio

The `-R` output is 16-bit stereo at 48 kHz, 23,038,988 bytes per station for both builds. At every station, the two outputs differ only in the first 36,876 bytes (0.192 s). In that interval the new detector has already locked and decodes stereo, but the old one has not. From then on, the outputs are byte-identical. On these signals, the new detector changes nothing in the PLL or the stereo decoding except the time of the first lock.

#### Coherence dips and recording splices

Every block with C below 0.7 falls within 10 to 15 ms after a step of about 120 degrees in the pilot phase. None of them coincides with a drop in the channel level: the lowest 1% of C blocks had a channel level within −2.2 dB of the station median.

A search of the IQ data for discontinuities found splices at exact multiples of 2048 samples:

| Station | Splice (s) | Dip in C |
| --- | --- | --- |
| 82.5 MHz | 70.453 | Yes, lowest C 0.667 |
| 89.7 MHz | 26.261, 91.861 | Yes |
| 81.9 MHz | 107.243, 107.355 | Yes, lowest C 0.558 |
| 85.1 MHz | 28.675 | No pilot phase step, no dip |

Losing 2048 samples at 768 kS/s shifts the 19 kHz pilot by 120 degrees, which matches the observed phase steps. A loss of 6144 samples would shift it by 360 degrees, which could explain the splice at 85.1 MHz without a dip. The splices are probably lost USB transfers during the recording, but this was not verified. The recording script kept only the last three lines of `airspyhf_rx` output, so any drop message was discarded. For the later 97.0 MHz recording, the full output was kept and `airspyhf_rx` printed no drop or error message; whether it reports dropped transfers at all was not checked.

Two dips at 89.7 MHz, at about 14.45 s and 93.56 s, show the same phase step, but no splice was found in the IQ data. Their cause is unknown.

A phase step of this size is a harder test than most fading, because the PLL must re-acquire the phase. C stayed above 0.55 in every case. A live decode would probably see such steps too, if the USB stream lost data.

#### Empty channel: 97.0 MHz

97.0 MHz carries no station here. The averaged spectrum shows no station in the ±100 kHz channel and no adjacent station whose pilot could fall into it. Within 100 Hz of the channel center and of ±19 kHz, the spectrum is at most 4.2 dB above the local floor, which is less than the interference lines described below.

| | Channel (±100 kHz) | Noise reference (50 kHz, 228 kHz below) |
| --- | --- | --- |
| Level, median (dBFS) | −67.2 | −74.0 |
| Standard deviation (dB) | 3.1 | 3.0 |
| Minimum / maximum (dBFS) | −77.1 / −62.2 | −82.9 / −68.5 |

The 6.8 dB between the two is about what the bandwidth ratio (4:1, 6 dB) gives, so the channel holds noise only. Its level is 52.9 dB below 82.5 MHz and 22.0 dB below 81.9 MHz; the receiver gain at each frequency was not checked, so these differences may include gain differences.

The noise is not Gaussian. Its fourth moment E|x|⁴ / (E|x|²)² is 40.6, where Gaussian noise gives 2, and its peak is 18 times its rms. It repeats every 49 samples, which gives lines about 6 dB above the floor every 15.6 kHz across the band, and its envelope has components at 38, 50 and 114 Hz. This looks like local electrical interference, for example from a switching power supply or a display; the source was not identified.

| From 1 s to the end | Old build | New build |
| --- | --- | --- |
| Time locked (stereo) | 98.0% | 0% |
| Lock events | 13 (first at 0.202 s) | 0 |
| Longest locked period | 30.2 s (from 45.4 s) | – |
| Pilot level, mean / maximum | 0.042 / 0.165 | 0.042 / 0.165 (identical) |
| Highest C (time) | – | 0.113 (70.54 s) |
| C, 50 / 99 / 99.9 percentiles of the per-block maximum | – | 0.0004 / 0.055 / 0.091 |
| Blocks with C > 0.13 / > 0.3 / > 0.5 / > 0.7 | – | 0 / 0 / 0 / 0 |
| Highest mean I (time) | – | 0.037 (29.79 s) |

The PLL pilot level on noise averaged 0.042, 42 times the old threshold of 0.001. The old detector unlocked only in the 12 blocks (0.054% of all blocks) where the level fell below 0.001, and each time it locked again 0.203 s later. These are the effects described in the design document: an empty channel decoded as stereo, with lock rarely dropped.

The new detector's C stayed below the 0.13 that the simulation found without a pilot, and far below the lock threshold of 0.7. Mean I, however, was above 0.01 in 17% of the blocks and reached 0.037, above the 0.02 lock level. On this noise the level condition alone would not have prevented a false lock; the coherence condition did.

The decoded audio of the two builds differs in 22,275,572 of 23,038,988 bytes, because the old build decoded the noise as stereo and the new one as mono.

![Empty channel at 97.0 MHz: channel level, lock state, coherence and pilot level](pilot-lock-detector-offair-empty.png)

*97.0 MHz, from top: channel level and noise reference; lock state of the old and new builds; the highest C per block in the new build, with the lock (0.7) and unlock (0.3) thresholds and the simulation maximum without a pilot (0.13); the PLL pilot level, with the old threshold (0.001).*

No splice search was possible on this recording: the impulses produce as many discontinuity scores at block boundaries as elsewhere.

#### Mono carrier: 100.0 MHz from a GPSDO

No mono FM station can be received here, so a GPSDO's 100 MHz output was connected to the HF+ through an attenuator. It stands in for a mono station with virtually zero modulation and no pilot. Before recording, a 5 s live run of airspy-fmradion (built from `3b1511b`; audio to `/dev/null`) showed an IF level of −14.9 dB, an audio level of about −91 dB and no stereo detection.

| Item | Value |
| --- | --- |
| Carrier level | −14.9 dBFS, within −14.883 to −14.856 dBFS after the first 69 ms |
| Largest sample, \|I+jQ\| | 0.554 of full scale; no sample above 0.9 |
| Carrier frequency | +2.27 Hz from nominal (0.023 ppm), drifting from +2.49 to +2.14 Hz |
| Carrier to noise in ±100 kHz | 56.5 dB (all power other than the carrier) |
| Strongest spurs | ±2737 Hz at −75 to −77 dBc; ±10.25 Hz at −76 to −77 dBc |
| Spurs near ±19 kHz / ±38 kHz | −100 dBc / −96 to −97 dBc |
| Residual FM, rms | 64.3 Hz in ±100 kHz; 4.69 Hz in 1 Hz to 15 kHz |
| Demodulated 19 kHz line | 0.40 Hz peak deviation, −105.5 dB relative to 75 kHz |
| Demodulated 38 kHz line | 1.30 Hz peak deviation, −95.2 dB relative to 75 kHz |

The input did not saturate, and the level did not fade. The 0.023 ppm offset agrees with the −0.026 ppm that airspy-fmradion showed live. The first 69 ms are up to 8 dB high, a startup transient. The 19 kHz line in the demodulated signal is about 85 dB weaker than a nominal 7.5 kHz pilot; its source, and that of the 38 kHz line, was not identified.

| From 1 s to the end | Old build | New build |
| --- | --- | --- |
| Time locked (stereo) | 0% | 0% |
| Lock events, including the first second | 0 | 0 |
| Pilot level, mean / maximum | 0.00002 / 0.00016 | 0.00002 / 0.00016 (identical) |
| Highest C (time) | – | 0.119 (41.37 s) |
| C, 50 / 99 / 99.9 percentiles of the per-block maximum | – | 0.0009 / 0.063 / 0.098 |
| Blocks with C > 0.13 / > 0.3 / > 0.5 / > 0.7 | – | 0 / 0 / 0 / 0 |
| Highest mean I | – | 0.00002 |

Neither build locked at any time, and the decoded audio of the two builds is byte-identical. The new detector's C stayed below the 0.13 found in simulation without a pilot, though 0.119 is close to it. Mean I was 1000 times below the 0.02 lock level.

The old detector did not lock either, because the demodulated signal was almost silent: its pilot level stayed below 0.00016, at most a sixth of its 0.001 threshold. The old detector's false locks need noise in the demodulated signal, as on the empty channel, which a clean, strong carrier does not produce. A weak mono station would produce such noise and would be the case where the two detectors differ; it could not be tested here.

No drop was found in this recording. Dropping 2048 samples would shift the carrier phase by about 2.1 degrees, against a normal scatter of 0.13 degrees rms between blocks. The only larger steps were within the first 45 ms.

![Unmodulated 100 MHz carrier: channel level, lock state, coherence and pilot level](pilot-lock-detector-offair-mono.png)

*100.0 MHz GPSDO carrier, in the same layout as the empty-channel figure. The rise of the noise reference in the last block is an edge effect of the analysis filter, not part of the recording.*

#### Weak stereo station: 76.5 MHz

This station was recorded and decoded after the change that tracks the lowest coherence in the detector (`d1f15f4`), so the new build is `74a6604`, unmodified. Its status line shows `C=`, the lowest coherence since the previous status line, tracked every 1 ms. No test-only logging was used in either build. The old build is `0a0a94e`, unmodified.

| Item | Value |
| --- | --- |
| Time | 2026-12-24, 03:44:07 to 03:46:08 UTC |
| Recording | as above, tuned to 76.308 MHz; 737,280,000 bytes, no error reported |
| Decoding | as above, with the status line on (no `-q`); `-f default`, also `-f medium` and `-f narrow` |
| Status interval | `stat_rate` = 41 blocks of 4096 samples at 768 kS/s, 218.7 ms |

The lock state is known only at the status lines. `main.cpp` samples the stereo state once per status line, so a lock and unlock between two lines is not reported. The pilot level on the old build's status line is a running average that is reset at each acquisition, so its zeros mark re-acquisitions.

The analysis of the recording uses the same level method as above: the station shifted to 0 Hz and low-pass filtered to ±100 kHz, blocks of 4096 samples, and noise from a 50 kHz band 228 kHz below the station, which was clear here (−126.7 dB/Hz). The multiplex was FM-demodulated at 384 kHz without an IF filter, as the decoder's default does, and also with ±100 and ±60 kHz filters. The pilot-to-noise ratio was measured in the detector's 550 Hz band, with an ideal phase reference in place of the PLL.

**Signal.**

| Item | Value |
| --- | --- |
| Channel level (±100 kHz) | median −63.7 dBFS; 1st to 99th percentile −65.7 to −61.3 dBFS |
| C/N in 197 kHz | median 9.6 dB; 1st to 99th percentile 7.2 to 12.1 dB; 10.7 dB in ±75 kHz |
| Fades | none of 6 dB or more in ±100 kHz; the 1 s means stay within about 1 dB |
| Adjacent signal | a stereo station 100.1 kHz below, 11 to 12 dB weaker, inside the decoder's default bandwidth |
| Splices | none found |

The station is weak: a C/N of 9.6 dB is at the FM threshold of 10 to 12 dB. The multiplex noise floor is flat from 16 to 100 kHz instead of rising with frequency, as it does below the threshold. In the band below the pilot, the noise has a kurtosis of 4.7, against 3 for Gaussian noise. The RF noise itself was Gaussian in about 98% of 10 ms windows. Interpretation: the multiplex noise is mainly FM threshold clicks, from thermal noise and the adjacent station. Unlike 97.0 MHz, there was no 15.6 kHz comb.

**Pilot and stereo content.**

| Item | No IF filter (decoder default) | ±100 kHz | ±60 kHz |
| --- | --- | --- | --- |
| Pilot deviation | 3.1 kHz | 3.3 kHz | 2.9 kHz |
| Pilot SNR in 550 Hz | −2.7 dB | −0.8 dB | 0.0 dB |
| Expected C = SNR / (1 + SNR) | 0.35 | 0.45 | 0.50 |

The pilot line is at 19 kHz, 22 to 24 dB above the local noise at 1 Hz resolution. Its deviation is about half the usual 6 to 7.5 kHz, which is consistent with signal suppression below the threshold. An L−R signal around 38 kHz is present. RDS at 57 kHz was not detected. Over 1 s steps, the pilot SNR without an IF filter ranged from −5.0 to −0.7 dB. The lock threshold C > 0.7 corresponds to +3.7 dB, and the unlock threshold C ≤ 0.3 to −3.7 dB.

**Lock behavior.**

| Build | IF filter | Stereo (status lines after 1 s) | got / lost | `C=` mean, max |
| --- | --- | --- | --- | --- |
| Old | default | 99.3% | 5 / 4 | |
| New | default | 1.1% | 5 / 4 | 0.170, 0.463 |
| Old | medium (±156 kHz) | 100.0% | 1 / 0 | |
| New | medium (±156 kHz) | 0.9% | 4 / 4 | 0.178, 0.455 |
| Old | narrow (±121 kHz) | 99.8% | 2 / 1 | |
| New | narrow (±121 kHz) | 2.4% | 7 / 6 | 0.228, 0.503 |

- **Old build:** stereo almost throughout, with four re-acquisitions at about 11, 26, 50 and 119 s. Its pilot level averaged 0.042, the same as on the empty channel at 97.0 MHz and less than half of the 0.084 to 0.108 of the four stronger stations.
- **New build:** mono until 78.9 s, then five short locks of one or two status lines each, the last of which lasted until the end of the recording. The `C=` minima tracked the emulated detector with a correlation of 0.85. The locks coincided with C/N about 0.2 to 1 dB above the median. They are short rises of C above 0.7, not changes of the signal.
- **IF filter:** the emulation predicted stereo 13% of the time with a ±100 kHz filter and 36% with ±60 kHz. The decoder's `medium` and `narrow` filters are wider and still pass part of the adjacent station, and they changed the result only slightly.
- **Audio:** the two decodes differ from 0.192 s on, because the old build decodes in stereo and the new one almost entirely in mono.

![76.5 MHz weak stereo station: level, C/N, pilot level, coherence, pilot SNR and multiplex spectrum](pilot-lock-detector-offair-weak.png)

*76.5 MHz, 120 s. (a) Channel level and C/N per block and as 1 s means. (b) The old build's pilot level, with the empty-channel and stereo-station levels for reference. (c) The new build's `C=` (lowest C per status interval), with the lock and unlock thresholds and the stereo state of both builds at each status line. (d) Pilot SNR in 550 Hz per 1 s, without an IF filter and with ±100 and ±60 kHz filters. (e) Multiplex spectrum, averaged over 120 s. The first two panels are both labeled (a).*

Interpretation: on this station, the old detector's stereo decision cannot be told apart from its decision on noise alone, because the pilot level is the same. The new detector finds the pilot but below its lock threshold, so it decodes in mono.

**Decision (2026-12-24):** the station is too weak to be listened to in stereo, so mono is the right result, and the lock threshold stays at C > 0.7. The audio was not compared by measurement (for example the noise in L−R).

### What the tests show and do not show

Shown, on these signals at the time of the tests:

- no unwanted unlock, with a margin of 0.26 or more above `c_off` = 0.3;
- the level condition (mean I ≤ 0.01) was never close to triggering;
- lock is 2.0 to 3.2 times faster than with the old detector (63 to 101 ms against 202 ms);
- the decoded audio is unchanged once both detectors are locked;
- the detector stays locked through 120-degree pilot phase steps;
- on an empty channel with impulsive interference, the new detector never locks, where the old one reported stereo 98.0% of the time;
- on an unmodulated carrier without a pilot, neither detector locks, and the new one leaves the audio unchanged;
- on a weak stereo station at the FM threshold (76.5 MHz, pilot SNR about −2.7 dB in 550 Hz), the new detector stays mostly in mono, where the old one reports stereo with a pilot level equal to that on noise alone.

Not shown:

- **Deep fading.** No fade of 6 dB or more occurred, at 76.5 MHz either, so the acceptance test "Run on a recording with multipath or fading" in "Limits and acceptance tests" is still open.
- **Unlock when the pilot or signal is lost.**
- **A weak or noisy mono station.** The mono test used a clean, strong carrier, on which the old detector does not false-lock either.
- **An empty channel with Gaussian noise.** The only empty channel tested had impulsive interference. The simulation covered Gaussian noise.
- **PPS events.** `-T` was not used in these tests; see "Off-air PPS test".
- **A measurement of the stereo audio quality at a low pilot SNR.** For 76.5 MHz, the station was judged too weak for stereo by listening, and C > 0.7 was kept; the L−R noise was not measured.
- **Other times and conditions.** There was one 2-minute recording per station, at one time of day.
- **`c_off` = 0.5.** The simulated value was not tested here. With a lowest C of 0.558 it would also have held lock, but with a margin of only 0.058.

### Next steps

- Find out whether `airspyhf_rx` reports dropped transfers (the full output of the 97.0 MHz recording showed no message), and repeat the station recordings to see whether the splices recur. Record to a fast local disk, or record shorter segments.
- Record the less stable stations at times or places where fading is known to occur, for example with a different antenna position or during movement, and repeat the comparison.
- Repeat the mono test with the GPSDO carrier attenuated until the demodulated noise is comparable to that of the empty channel (for example a carrier-to-noise ratio of 10 to 20 dB), and with modulation if a signal generator is available. That is the case where the old detector false-locks.
- Test an empty channel away from the local interference, for example with the antenna or the receiver moved, to check the Gaussian-noise case.

The recordings were deleted after the analysis.

## Off-air PPS test

On 2026-12-24, the PPS (pulse-per-second) output (`-T`) of the coherence-based pilot lock detector (`74a6604`, the same code as `d1f15f4`) was compared with that of the old level-based detector (`0a0a94e`) on two FM stations received with the Airspy HF+. 82.5 MHz is a strong, stable station. 76.5 MHz is a weak station near the FM threshold. Each station was recorded once for 120 s, and both builds decoded the same recording.

- **82.5 MHz:** both builds wrote 119 PPS events in one run with no restart. The intervals between events are identical in the two builds (mean 383999.695 samples at 384 kHz, all 383999 or 384000). The new build's events come 51213 or 51214 samples (133.37 ms) earlier, because it locks earlier. The offset is constant to within 1 sample for the whole recording. This is 2534.0 pilot cycles, so the two builds count from different pilot cycles.
- **76.5 MHz:** the new build wrote no PPS event. It reported stereo on 39 short episodes, the longest 0.875 s, and an event needs 1 s of continuous lock. The old build wrote 116 events in 6 runs; it lost lock 6 times, and the PPS count restarted at 0 after each relock, 0.83 to 0.98 s after the stereo episode started.
- The old build's PPS events on 76.5 MHz did follow the station's pilot. Their mean interval (+24 to +25 ppm against 384000 samples) agrees with the pilot frequency measured from the IQ data (18999.538 Hz, −24.3 ppm against the HF+ clock). The scatter is larger than on 82.5 MHz: an RMS residual of 3.1 to 32.8 µs per run (0.75 µs on 82.5 MHz), and up to 106 µs at one event.
- After both builds had locked on 82.5 MHz (0.192 s), the decoded audio of the two builds was byte-identical.
- The 76.5 MHz recording probably lost one block of 2048 input samples at 67.88 s (a pilot phase step of about −122 degrees; one lost block gives −120). The old build stayed locked through it. The new build was not locked at that time, so this recording does not test the new build against a splice.
- **What is not yet shown:** the new build did not lose lock after a PPS run on either station, so "PPS events stop on signal loss and restart after relock" is confirmed on a real signal only for the old build. For the new build, this test shows only that a weak pilot produces no PPS events at all.

### Setup

| Item | Value |
| --- | --- |
| Receiver | Airspy HF+, firmware R6.0.1-CD, libairspyhf 1.8.1 |
| Recording | `airspyhf_rx -z -a 768000 -n 92160000` (120 s, float32 IQ) |
| Tuning | 192 kHz (Fs/4) below the station: 82.308 and 76.308 MHz |
| Time | 82.5 MHz: 05:40:28 to 05:42:28 UTC; 76.5 MHz: 05:42:33 to 05:44:33 UTC (2026-12-24) |
| Old build | `0a0a94e` (level-based lock detector), unmodified, built in a scratch worktree |
| New build | `74a6604` (coherence-based lock detector, `c_on` = 0.7, `c_off` = 0.3) |
| Decoding | `-m fm -t filesource -c filename=...,freq=<tuned Hz>,srate=768000,raw,format=FLOAT,zero_offset,blklen=4096 -R <audio> -T <pps file>` |

`airspyhf_rx` printed no drop or error message for either recording. Its full output was checked.

Neither build had test logging added this time. The results come from the PPS files, the status lines on stderr (one every 41 blocks, 0.219 s), the decoded audio, and the IQ recordings.

#### The PPS file

Each line of the `-T` file is `pps_index sample_index unix_time if_level`.

- `sample_index` counts demodulator samples at 384 kHz from the start of the file.
- An event is emitted every 19000 pilot cycles counted by the PLL (nominally 1 s), and only while the pilot is locked.
- After a loss of lock, `pps_index` and the pilot cycle count restart at 0, so the first event of a new run comes about 1 s after the relock.
- `unix_time` is the wall clock at decoding time. With a file source it does not relate to the time of reception, so it was not used.

The PLL is the same in both builds. Only the lock decision differs, and the lock decision sets when PPS counting starts and when it is reset.

### Results

#### PPS runs

| | Events | Runs | First event (s) | Last event (s) |
| --- | --- | --- | --- | --- |
| 82.5 MHz, new | 119 | 1 | 1.063 | 119.063 |
| 82.5 MHz, old | 119 | 1 | 1.197 | 119.197 |
| 76.5 MHz, new | 0 | 0 | | |
| 76.5 MHz, old | 116 | 6 | 1.197 | 119.072 |

Runs of the old build on 76.5 MHz:

| Run | First to last event (s) | Events | Gap from previous run (s) | Stereo episode (s) | First event after episode start (s) |
| --- | --- | --- | --- | --- | --- |
| 0 | 1.197 to 60.198 | 60 | | 0.219 to 60.571 | 0.978 |
| 1 | 61.725 to 78.725 | 18 | 1.527 | 60.789 to 79.595 | 0.935 |
| 2 | 80.754 to 92.754 | 13 | 2.029 | 79.813 to 92.933 | 0.941 |
| 3 | 94.135 to 97.136 | 4 | 1.381 | 93.152 to 97.525 | 0.983 |
| 4 | 98.610 to 100.610 | 3 | 1.475 | 97.744 to 101.024 | 0.866 |
| 5 | 102.071 to 119.072 | 18 | 1.461 | 101.243 to 119.611 | 0.829 |

Each run lies within one stereo episode. A seventh episode (119.829 s to the end) was too short for an event. The episode times have the 0.219 s resolution of the status lines, so the delays in the last column are uncertain by that much.

#### PPS intervals

Intervals between consecutive events within a run, in samples at 384 kHz:

| | Count | Mean | Std | Min | Max | Mean vs 384000 (ppm) |
| --- | --- | --- | --- | --- | --- | --- |
| 82.5 MHz, new | 118 | 383999.695 | 0.462 | 383999 | 384000 | −0.794 |
| 82.5 MHz, old | 118 | 383999.695 | 0.462 | 383999 | 384000 | −0.794 |
| 76.5 MHz, old, all runs | 110 | 384009.591 | 5.615 | 383985 | 384049 | +24.976 |

Linear fit of `sample_index` against `pps_index`, per run:

| | Slope (ppm vs 384000) | RMS residual (µs) | Max residual (µs) |
| --- | --- | --- | --- |
| 82.5 MHz, new | −0.793 | 0.76 | 1.34 |
| 82.5 MHz, old | −0.793 | 0.75 | 1.26 |
| 76.5 MHz, old, run 0 (60 events) | +24.320 | 4.40 | 12.53 |
| run 1 (18) | +24.902 | 13.47 | 46.74 |
| run 2 (13) | +23.895 | 3.90 | 6.78 |
| run 3 (4) | +42.708 | 8.26 | 13.80 |
| run 4 (3) | +24.740 | 3.07 | 4.34 |
| run 5 (18) | +23.884 | 32.78 | 106.45 |

On 82.5 MHz, the PPS timing scatter is below one sample (2.6 µs), the resolution of `sample_index`. The ppm figures compare the station's pilot with the HF+ sample clock; this test cannot tell which of the two is off. The 76.5 MHz pilot is about 25 ppm (0.47 Hz) lower than the 82.5 MHz pilot against the same clock, which is within the ±2 Hz allowed for the pilot. PPS markers taken from that station would therefore run about 25 ppm slow if the 82.5 MHz pilot is accurate.

Two intervals of the old build on 76.5 MHz differ from the median (384009) by more than 20 samples: −24 samples at 104.07 to 105.07 s and +40 samples at 118.07 to 119.07 s. The IQ data shows no splice at either time; the pilot phase there varies within its noise.

![PPS interval deviation from 384000 samples](pilot-lock-detector-pps-intervals.png)

#### 82.5 MHz: old against new

Pairing the events by `pps_index` (0 to 118 in both files), the old build's `sample_index` minus the new build's is 51213 (67 events) or 51214 (52 events): mean 51213.437 samples, 133.368 ms, or 2533.998 pilot cycles. The intervals of the two builds are the same, so the PLL ran identically in both builds after lock, and only the start of PPS counting differs.

The new build's first event at 1.063 s matches its lock at 63 ms, found in "Off-air tests". The old build locks after a fixed 0.2 s, so its first event is at 1.197 s on both stations.

#### 76.5 MHz: stereo state and coherence

| | Status lines in stereo | Episodes | Longest episode | Median episode |
| --- | --- | --- | --- | --- |
| 82.5 MHz, new | 548 of 549 (99.8%) | 1 | 119.8 s | |
| 82.5 MHz, old | 548 of 549 (99.8%) | 1 | 119.8 s | |
| 76.5 MHz, new | 63 of 549 (11.5%) | 39 | 0.875 s (4 lines) | 0.219 s (1 line) |
| 76.5 MHz, old | 542 of 549 (98.7%) | 7 | 60.4 s | 13.1 s |

`C=` on the new build's 76.5 MHz status lines (the lowest coherence since the previous line):

| | 1% | 10% | 50% | 90% | 99% | Max |
| --- | --- | --- | --- | --- | --- | --- |
| All 549 lines | 0.000 | 0.020 | 0.131 | 0.310 | 0.839 | 0.950 |
| 63 lines in stereo | 0.089 | 0.165 | 0.353 | 0.787 | 0.945 | 0.950 |

8 lines had `C=` above 0.7 and 61 above 0.3. A line in stereo can show a value from 0.3 to 0.7, because lock is kept until C falls to 0.3. It can also show a value of 0.3 or less, because `C=` is the lowest value over 0.219 s and the detector updates its lock state every 1 ms: the lowest value came before the lock within that interval. On 82.5 MHz, `C=` stayed at 0.9969 or higher from the fourth status line on.

In the earlier recording of 76.5 MHz in "Off-air tests", made at another time, the new build reported stereo on 1.1% of the status lines; here it reported 11.5%. The C/N of this recording was not measured, so the difference is not explained.

![76.5 MHz: stereo state, old PPS events and coherence](pilot-lock-detector-pps-765.png)

#### Decoded audio

- 82.5 MHz: the two builds differ only from 0.059 to 0.192 s, while the new build was in stereo and the old one not yet. The files are identical after 0.192 s.
- 76.5 MHz: 4993919 of 5759747 frames differ, from 0.192 s to 119.845 s, because the old build decodes in stereo almost all the time and the new one mostly in mono.

#### Pilot phase steps in the IQ data

The pilot was extracted from the FM-demodulated IQ data and searched for phase steps.

- 82.5 MHz: no step over 30 degrees. The largest change was 24.5 degrees over 2 ms, 1.5 degrees over 10 ms windows and 0.9 degrees over 0.5 s windows.
- 76.5 MHz: over short windows (2 and 10 ms), the noise crosses 30 degrees hundreds of times, so these windows are not usable. Over 0.5 s windows, with the pilot frequency offset removed, only one step exceeds 60 degrees: −132 degrees at 67.91 s. A fit with a common slope on both sides gives −121.6 to −126.7 degrees at 67.88 s (fit spans of ±5 to ±20 s). One lost block of 2048 input samples shifts the pilot by −120 degrees, so this is probably a lost block. The PPS interval containing it (67.725 to 68.725 s) was 384018 samples, 9 above the median, and the old build did not lose lock.

A lost or repeated block does not change a PPS interval by the length of the block. The PLL counts received pilot cycles, so only the fraction of a cycle lost shows in the interval (about 6.7 samples for one block of 2048 input samples). In a live decode, the same loss would also put the PPS events 2.67 ms late against real time; the `unix_time` column could show that, `sample_index` cannot. A loss of exactly 3 blocks (6144 samples, 152 whole pilot cycles) leaves no phase step and cannot be found with this method.

### What the test shows and does not show

- On a strong, stable station, the new detector gives the same PPS intervals as the old one, starts 133 ms earlier, and does not restart the count.
- On a weak station, the new detector produces no PPS events. The old one produced events that followed the pilot, with 3 to 33 µs RMS scatter per run, and restarted the count 6 times in 120 s.
- The new build's behavior at a loss of lock in the middle of a PPS run was not observed on a real signal. It passed in a synthetic test with 2048-sample blocks. A test needs a station that the new detector holds for more than 1 s and then loses, for example a deep fade or a signal switched off during a live run.
- The channel level was not measured this time, so whether a fade of 6 dB or more occurred is not known.
- The splice at 67.88 s in the 76.5 MHz recording fell where the new build was unlocked, so it does not test the new build.

The recordings were deleted after the analysis.

## CPU usage test

On 2026-12-24, the CPU usage of the coherence-based pilot lock detector (`74a6604`, the same code as `d1f15f4`) was compared with that of the old level-based detector (`0a0a94e`). Both builds decoded the three off-air FM station recordings in `test-files/`, in stereo and with `-M` (mono), three times each.

- **Stereo:** the new build retired 7.7 to 8.3% more instructions than the old one: 42 to 45 instructions per 384 kHz input sample. Its user CPU time was 5.9 to 7.9% higher: 10 to 14 ns per sample, or 0.40 to 0.54% of one CPU core.
- **Mono (`-M`), the control:** the pilot PLL does not run, so the detector does not either. The two builds differed by −0.8 to +0.5% in instructions and −0.9 to +0.6% in user CPU time, which is the noise of the measurement.
- In stereo, the user CPU time of the whole decoder was 6.8 to 6.9% of one core with the old build and 7.2 to 7.4% with the new one.
- The decode time per block, as reported by the decoder, was 0.4 ms in stereo for both builds (0.1 ms resolution), against a block period of 5.3 ms.
- The added user CPU time per sample is about 5 to 7 times the 2 ns per sample of the earlier isolated benchmark. The cause was not determined. The benchmark ran the detector alone in a tight loop; here it runs inside the PLL loop, in processes that macOS may place on performance or efficiency cores.

### Setup

| Item | Value |
| --- | --- |
| Computer | Apple M2 Pro (6 performance and 4 efficiency cores), macOS (Darwin 27.3.0) |
| Old build | `0a0a94e`, built in a scratch worktree with the same CMake configuration as the new build (no build type) |
| New build | `74a6604` |
| Compiler flags | Identical in both builds: `-Wall -std=c++20 -Wextra -O3 -ftree-vectorize ...` |
| Decoding | `-m fm -t filesource -c filename=test-files/<file>,format=FLOAT,srate=384000,freq=<Hz> -R /dev/null`, with and without `-M` |
| Measurement | `/usr/bin/time -l`: user and system CPU time, instructions retired, cycles elapsed; and the decoder's own `Summary: decode` line |

The recordings:

| Tag | File | Length | `freq` given |
| --- | --- | --- | --- |
| 89.7 | `AirSpy_20260727_125800Z_89700kHz_IQ.wav` | 200 s | 89700000 |
| InterFM | `interfm-20260724102822z-iq.wav` | 100 s | 89700000 |
| JOAK-FM | `joakfm-20260715045930z-iq.wav` | 60 s | 82500000 |

All three are 384 kHz float32 IQ WAV files, so the IF rate is 384 kHz and no IF decimation is done. `freq` is used only for display.

Method:

- Each repeat ran all 12 decodes (3 files × 2 builds × stereo and mono) at the same time, so the two builds ran under the same load. Three repeats were run, one after another.
- The file source paces decoding in real time, so each decode takes as long as its recording. CPU usage is therefore given as CPU time per second of signal and per input sample, not as decoding speed.
- The status line was left on (no `-q`), because `-q` also suppresses the decoder's summary lines. It costs the same in both builds.
- The multipath filter (`-E`) was not used. The IPNLMS changes to `MultipathFilter` between the two commits therefore do not run in this test. The remaining code differences are the detector in `PilotPhaseLock` and the `C=` status field.

#### Repeat 1 was left out

In repeat 1, every run of the new build had 3807 to 15185 voluntary context switches, about 75 per second of signal, and 0.2 to 0.9 s more system time than in repeats 2 and 3. The old build had at most 4 in the same repeat, and both builds had at most 57 in repeats 2 and 3. The mono runs of the new build were affected too, so the cause is not the detector. It may have been reading the recordings for the first time since they were last in the file cache, but this was not verified (`/usr/bin/time` reported no block input operations for any run). Repeat 1 also raised the instruction count of the new build's mono runs by 5 to 7%, which shows that instructions retired include work done in the kernel. The results below use repeats 2 and 3. With all three repeats, the stereo differences are 8.4 to 9.0% in instructions and 5.0 to 5.9% in user CPU time.

### Results

Means of repeats 2 and 3. "Per sample" divides by the number of input samples at 384 kHz (76.8, 38.4 and 23.04 million).

#### Instructions retired

| | Old (G) | New (G) | Difference | Per sample |
| --- | --- | --- | --- | --- |
| 89.7, stereo | 41.810 | 45.279 | +8.30% | +45.2 |
| InterFM, stereo | 20.972 | 22.713 | +8.30% | +45.3 |
| JOAK-FM, stereo | 12.724 | 13.701 | +7.68% | +42.4 |
| 89.7, mono | 15.847 | 15.867 | +0.13% | +0.3 |
| InterFM, mono | 7.978 | 8.017 | +0.49% | +1.0 |
| JOAK-FM, mono | 4.887 | 4.849 | −0.79% | −1.7 |

#### User CPU time

| | Old (s) | New (s) | Difference | Per sample (ns) | Share of one core |
| --- | --- | --- | --- | --- | --- |
| 89.7, stereo | 13.56 | 14.36 | +5.90% | +10.4 | +0.40% |
| InterFM, stereo | 6.86 | 7.28 | +6.12% | +10.9 | +0.42% |
| JOAK-FM, stereo | 4.09 | 4.42 | +7.94% | +14.1 | +0.54% |
| 89.7, mono | 4.51 | 4.54 | +0.55% | +0.3 | +0.01% |
| InterFM, mono | 2.29 | 2.27 | −0.87% | −0.5 | −0.02% |
| JOAK-FM, mono | 1.37 | 1.38 | +0.36% | +0.2 | +0.01% |

`/usr/bin/time` gives CPU times to 0.01 s, so the shorter recordings have the larger relative error. Between repeats, the user time of one build on one file varied by up to 0.38 s (JOAK-FM, stereo, new: 4.61 and 4.23 s).

Cycles elapsed rose by 8.6 to 22.8 cycles per sample in stereo, and changed by −8.4 to +3.6 cycles per sample in mono. Cycles varied more between repeats than instructions did, so they are not used for the conclusions.

System time was 0.40 to 1.79 s per run in repeats 2 and 3 and showed no consistent difference between the builds.

#### Decoder timing

The decoder's summary line gave a mean decode time per block of 0.4 ms in stereo and 0.1 ms in mono for both builds, against a block period of 5.3 ms (2048 samples). The resolution is 0.1 ms, so the difference between the builds does not show. Over all three repeats, the largest decode time of a block was 2.8 to 80.1 ms in stereo and 0.9 to 31.0 ms in mono. Blocks over the period occurred in both builds and in both modes (0 to 8 per run), with 12 decodes running at once, so they are not attributed to the detector. No run dropped a block or a sample.

#### Runs alone

To check the effect of running 12 decodes at once, the JOAK-FM stereo decode was run twice more with only the old and new build running:

| Run | Old user (s) | New user (s) | Old instructions (G) | New instructions (G) |
| --- | --- | --- | --- | --- |
| 1 | 4.00 | 4.21 | 12.717 | 13.861 |
| 2 | 4.07 | 4.31 | 12.647 | 13.694 |

The differences are +0.23 s of user time (9.8 ns per sample) and +1.10 G instructions (47.6 per sample), close to the results of the concurrent runs.

### What the test shows and does not show

- The added CPU load of the detector in the running decoder is about 45 instructions and 10 to 14 ns of user CPU time per input sample at 384 kHz, or about 0.4 to 0.5% of one core of an M2 Pro. The user CPU time of the whole decoder (stereo, no multipath filter) rises from 6.8 to 6.9% of one core to 7.2 to 7.4%.
- In mono (`-M`), the two builds use the same CPU time, as expected.
- The added time per sample is larger than the 2 ns of the isolated benchmark. Which core type the decoder ran on was not recorded, and the detector was not profiled inside the PLL loop, so the difference is not explained.
- Only one computer (Apple M2 Pro, arm64) was tested. x86-64 and Linux were not tested.
- The multipath filter (`-E`) was not used. With it, the decoder uses more CPU time, so the detector's share would be smaller.

The run outputs were deleted after the analysis.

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
- [ ] Run on a recording with multipath or fading, and log the lowest `coherence()` (2026-12-24: four off-air stations received with an Airspy HF+, 120 s each, stayed locked with a lowest C of 0.558, but no fade of 6 dB or more occurred; a fifth, weak station at 76.5 MHz had no fade either, and stayed mostly in mono, as intended; see "Off-air tests")
- [x] Run on an empty channel through the real IF filter, and confirm no lock (2026-12-24: 97.0 MHz with an Airspy HF+, 120 s: no lock, highest C 0.113; the old detector was locked 98.0% of the time. The noise was impulsive local interference, not Gaussian noise)
- [ ] Run on a mono station, and confirm no lock (2026-12-24: an unmodulated 100 MHz carrier from a GPSDO gave no lock in 120 s, highest C 0.119, but the old detector did not lock on it either; a weak or noisy mono signal is still to be tested)
- [ ] Confirm that PPS events stop on signal loss and restart after relock (passed in a synthetic test with 2048-sample blocks. 2026-12-24, off-air with an Airspy HF+: on 82.5 MHz both detectors wrote the same PPS intervals, with the new one's events 133 ms earlier; on the weak 76.5 MHz station the new detector wrote no PPS events, while the old one restarted the count after each of its 6 relocks. The new detector did not lose lock during a PPS run, so its stop and restart is not yet confirmed on a real signal; see "Off-air PPS test")
- [x] Measure the added CPU load (about 2 ns per sample in an isolated benchmark on arm64. 2026-12-24, in the running decoder on an Apple M2 Pro, in stereo without `-E`: about 45 instructions and 10 to 14 ns of user CPU time per 384 kHz input sample, or 0.40 to 0.54% of one core; no difference with `-M`; see "CPU usage test")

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
