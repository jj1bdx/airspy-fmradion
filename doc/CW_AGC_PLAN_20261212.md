# CW IF AGC: slower recovery (plan, 2026-12-12)

Status: implemented on 2026-12-12 (hang AGC, CW only, fixed constants).
Results: doc/CW_AGC_RESULTS_20261212.md. The implementation differs from
this plan in three points: the hang starts after any sample that lowers
the gain (no separate trigger level, see section 4 of the results); a
fast-release floor was added for startup; and the constants are hang
500 ms and release 0.0001.

## 1. Purpose

In CW mode the IF AGC raises the noise in every key-up gap. On real
contest CW (28.0135 MHz through a SpyServer, 2026-12-12; see section 11
of `doc/spyserver-source-design.md`) the audio level of the tone bin
changed by only 6 to 10 dB between key-down and key-up, while the same
transmissions in the IQ stream showed about 26 dB. A listener hears the
noise rise in the gaps, and a machine decoder needs a threshold chosen
with care. This plan makes the IF AGC recover more slowly in CW mode,
and evaluates the change with a synthetic CW signal played through the
file source, because real CW signals cannot be obtained on demand.

## 2. Current behavior

Signal path in `AmDecoder::process()` (`sfmbase/AmDecode.cpp`) for CW:

1. `m_cwfilter` (`FilterParameters::jj1bdx_cw_48khz_500hz`) filters the
   IQ to 500 Hz.
2. `m_cw_finetuner` shifts it up by 500 Hz, so a carrier at the tuned
   frequency gives a 500 Hz tone.
3. `m_ifagc` (`IfSimpleAgc`) normalizes the IQ level (line 162).
4. `demodulate_dsb()`, DC blocking, and `m_afagc` (`AfSimpleAgc`).

`IfSimpleAgc::process()` (`sfmbase/IfSimpleAgc.cpp`) runs once per
sample at 48 kHz:

- output y = x * gain;
- z = 1 + d * (1 - |y|^2), with z limited to at least 0.5
  (`min_ratio`);
- gain = gain * z, limited to `max_gain`.

For CW and WSPR, d = 0.0006 (0.0003 for the other modes) and
`max_gain` is 10^6 (120 dB). The target |y|^2 is 1.

- **Rise (release).** When the key goes up, |y|^2 drops to the noise
  level and the gain rises by a factor of (1 + d) per sample: 0.0052 dB
  per sample, 0.25 dB per ms, so 20 dB in about 80 ms. Gaps at 28 wpm
  last 43 ms (one dit) to about 300 ms (seven dits, a word gap), so the
  noise rises toward the signal level in most gaps.
- **Fall (attack).** When the key goes down, |y|^2 is far above 1 and
  the gain falls by up to 6 dB per sample. This is fast, which avoids
  overshoot and clicks, and should stay as it is.
- The IF AGC follows the 500 Hz filter, so stations outside the
  passband do not change its gain (on air, a station 961 Hz away and
  29 dB stronger was rejected).
- The AF AGC (reference 0.24, rate 0.00125, `max_gain` 1.5) acts
  mostly as a peak limiter; it can raise the level by at most 3.5 dB
  and is not the cause.

## 3. Design options

| Option | How | Pros | Cons |
| --- | --- | --- | --- |
| A. Separate release rate | d_attack (0.0006, as now) when the gain falls, a smaller d_release when it rises | Smallest change | Recovery after a strong in-band burst is slow too |
| B. Hang AGC | After a gain drop, hold the gain for a hang time, then rise at d_release | Usual design for CW receivers; gaps shorter than the hang keep the key-down gain, so the noise stays down | After an in-band static crash the gain stays low for the hang time |
| C. Smaller d overall | Same formula, smaller d | Simplest | Slows the attack too: overshoot and clicks at key-down |

Recommendation: B, which includes A.

- Add two parameters to `IfSimpleAgc`: `release_rate` and
  `hang_samples`. The defaults (release rate equal to the current rate,
  no hang) reproduce the current behavior exactly.
- Hang logic: when |y|^2 is above a trigger level (for example 2,
  3 dB over the target), set a hang counter to `hang_samples`. While
  the counter is above 0 and z > 1, keep the gain (z = 1) and count
  down. After the hang, a rising gain uses `release_rate`; a falling
  gain always uses the attack rate. The trigger level keeps noise near
  the target from restarting the hang: in a long silence the AGC brings
  the noise to |y|^2 of about 1, and its peaks would otherwise hold the
  gain all the time. The trigger level is part of the sweep.
- Only the CW construction of `m_ifagc` in `AmDecoder` passes new
  values. WSPR, AM, DSB, USB, LSB, NBFM and FM do not change.
- First values to evaluate: hang 300 ms (14400 samples), release about
  20 dB per second (d_release about 0.00005). The final values come
  from the sweep in section 5.

## 4. Test signal generator

A command-line tool `cwgen` in C++, kept untracked under `work/`
(as the SpyServer harness tools are).

Output:

- An IQ WAV file, 2 channels (I, Q), 32-bit float, 48000 Hz. The file
  source plays it with
  `-t filesource -c filename=<file>,freq=<tuned frequency>`.
- A ground-truth text file: the start and end time of each key-down
  element, and the text sent.

Parameters:

- Main station: text or random five-letter groups; speed in wpm (PARIS
  timing); offset from the tuned frequency in Hz; rise and fall time of
  the keying envelope (raised cosine, 5 ms default, so the signal has
  no clicks of its own).
- Noise: white Gaussian; SNR given in a 500 Hz bandwidth.
- Optional:
  - A second station at another offset, level and speed (for example
    -961 Hz and +29 dB, as seen on air).
  - An in-band static crash: a noise or carrier burst of a given length
    and level (for example 50 ms, +40 dB).
  - Slow fading (QSB): sinusoidal in dB, for example 0.2 Hz, 20 dB
    depth.
- A fixed random seed, so that every run is reproducible.

Checks of the generator before use: the decoded tone is at 500 Hz +
offset; the SNR measured on the IQ matches the setting; the keying times
measured on the IQ match the ground truth.

## 5. Evaluation

### 5.1 Test material

Synthetic scenarios (60 s each):

| ID | Content |
| --- | --- |
| S1 | 28 wpm, offset 0 Hz, SNR 20 dB and 10 dB |
| S2 | 12 wpm (long gaps), SNR 20 dB |
| S3 | S1 plus a second station at -961 Hz, +29 dB |
| S4 | S1 plus a 50 ms in-band crash at +40 dB every 10 s |
| S5 | S1 with QSB, 0.2 Hz, 20 dB depth |
| S6 | Steady carrier, SNR 20 dB (stability) |

Real signals: the two IQ captures of the 28.0135 MHz contest test,
float IQ at 48000 Hz (scratchpad `rt/hfm/s28013.f32`, about 60 s, and
`s28b.f32`), played with `-c filename=<file>,raw,format=FLOAT,srate=48000,freq=...`.
The IQ decodes made on 2026-12-12 are the reference.

Regression: the synthetic files and an existing FM test file in the
other modes (WSPR, USB, LSB, AM, FM).

### 5.2 Measurements

Tools: `work/spyserver-harness/bin/wavtone` (per-frame level of the
tone bin and its excess over the noise) and the Morse decoder
`morse.awk` (scratchpad).

1. **Contrast:** median audio level of the tone bin during key-down
   minus the median during key-up, from the ground truth, separately for
   gaps of 1, 3 and 7 dit lengths. Goal: close to the IQ SNR; now 6 to
   10 dB.
2. **Decode quality:** share of frames classified correctly at a fixed
   threshold, and the character error rate against the text sent, over
   a range of thresholds. Now, a 12 dB threshold gives 28% false
   key-down. Goal: a wide range of thresholds that decode correctly.
3. **Attack:** peak level in the first 10 ms of each key-down against
   the steady level, and the settling time. Must not get worse.
4. **Recovery after a crash (S4):** time until the main station is
   above the threshold again. This is the cost of the hang; goal: below
   about 0.5 s.
5. **Fading (S5):** how closely the output level follows a 20 dB fade.
6. **Regression:** byte-identical output WAVs (`cmp`) in every mode
   other than CW, before and after the change.
7. **CPU:** decode time from the exit summary; the change adds one
   comparison and one counter per sample, so no measurable change is
   expected.

### 5.3 Parameter sweep

Hang time: 0, 100, 200, 300 and 500 ms. Release rate d_release:
0.0006 (now), 0.0002, 0.00005 and 0.00002 (20 dB in about 80 ms,
240 ms, 1 s and 2.4 s). Hang trigger level: |y|^2 of 1.5, 2 and 4
(1.8, 3 and 6 dB over the target), checked first on S6 and on noise
alone, where the gain must still reach the noise level. During the sweep the values are read from
environment variables in a scratch-build patch that is not committed;
the chosen values then become constants in `AmDecoder`.

## 6. Order of work

1. Write `cwgen` and check it (section 4).
2. Baseline: run S1 to S6 and the two real captures through the current
   code; keep the WAVs and the measurements.
3. Implement the release rate and the hang in `IfSimpleAgc` with
   defaults equal to the current behavior; use them in `AmDecoder` for
   CW only.
4. Sweep (section 5.3), choose the values, run the regression.
5. cpp-expert review; documentation (a note on the CW AGC in the
   README, and an evaluation record in `doc/`); commit when the user
   agrees.
6. Optional: listening to real CW through a SpyServer (the user runs
   `-P`).

## 7. Decisions for the user

- Hang AGC with a slower release (option B, recommended), or the slower
  release alone (option A).
- CW only (recommended), or WSPR as well. WSPR signals are usually
  below the noise, where the AGC follows the noise, so a hang would
  change little there.
- Fixed constants (recommended), or a user option such as
  `--cw-agc-hang`.
