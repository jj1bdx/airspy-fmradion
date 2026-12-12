# Results: hang AGC for CW (2026-12-12)

Plan: doc/CW_AGC_PLAN_20261212.md. Branch: `dev`; the change described
in section 2 is in the commit that adds this document, on top of
`3df8498`.

Decision (the user, 2026-12-12): hang AGC (option B of the plan), CW
only, fixed constants.

Status: implemented and evaluated with synthetic signals and two real IQ
captures played through the file source. The user listened to the
before and after decodes of real capture R2 and found the new audio
good. No live listening on the air has been done.

## 1. Summary

- In CW mode the IF AGC now holds its gain for 500 ms after the last
  sample that lowered it, then raises it at 20 dB in about 0.5 s
  (rate 0.0001), or at the old rate while the output is more than 40 dB
  below the target.
- At 28 wpm and 20 dB SNR, the tone level in key-up gaps is now
  26 to 27 dB below key-down for all gap lengths. Before, it was 21 dB
  in 1-dit gaps, 12.6 dB in 3-dit gaps and 7.2 dB in word gaps.
- On the two real captures (28.0135 MHz, 2026-12-12), the word-gap
  contrast rose from 4.5 and 5.9 dB to 18.8 and 23.5 dB, and the best
  frame error rate fell from 15.0% and 15.5% to 2.7% and 4.7%.
- The attack overshoot at key-down fell from a median of 7.7 dB to
  0.6 dB.
- Cost: after a strong in-band burst (+40 dB, 50 ms), the signal returns
  to within 6 dB of its level in 0.79 s (median) instead of 0.17 s.
- WSPR, AM, DSB, USB, LSB, NBFM and FM output is byte-identical to the
  code before the change.

## 2. The change

`IfSimpleAgc` (include/IfSimpleAgc.h, sfmbase/IfSimpleAgc.cpp) has a
second constructor with three more parameters:

- `release_rate`: the rate d used while the gain rises (|y|^2 < 1). The
  original `rate` is still used while the gain falls (attack).
- `hang_samples`: after any sample with |y|^2 > 1 (a sample that lowers
  the gain), the gain is not raised for this many samples.
- `fast_floor`: while |y|^2 is below this level, the gain rises at the
  original `rate`, so that it reaches a weak signal quickly at startup
  and after a strong burst. The floor does not apply during the hang.

The 3-argument constructor delegates with `release_rate = rate`,
`hang_samples = 0` and `fast_floor = 0`, which gives the old behavior.

`AmDecoder` (sfmbase/AmDecode.cpp) passes, for CW only:

| Parameter | Value | Meaning |
| --- | --- | --- |
| `rate` | 0.0006 | unchanged (attack, and release below the floor) |
| `release_rate` | 0.0001 | 20 dB in about 0.5 s (0.0006: 80 ms) |
| `hang_samples` | 24000 | 500 ms at 48 kHz |
| `fast_floor` | 0.0001 | -40 dB in power |

## 3. Method

### 3.1 Tools

Untracked, under `work/cw-harness/`:

- `cwgen`: synthetic CW as a 2-channel 32-bit float IQ WAV at 48 kHz.
  Random five-letter groups with PARIS timing, 5 ms raised-cosine
  keying, white Gaussian noise set by the SNR in 500 Hz, and optional
  second station, in-band noise bursts ("crashes") and fading. It also
  writes the key-down times and the text sent.
- `cweval`: measures a decoded 16-bit WAV against those times. Level of
  the tone bin (500 Hz plus the offset) in 10 ms Hann frames every
  2.5 ms; the audio delay is found by correlation; frames within 8 ms of
  a key edge are excluded.
- `iqtruth`: derives key-down times from a raw float IQ capture by a
  threshold 13 dB below the key-down level of the DFT bin at the
  carrier offset. Used for the real captures, where the station is
  27 dB over the noise in that bin.

Decodes: `-m cw -t filesource`, output with `-W`, the scratch build of
the repository sources. During the sweep the three parameters were read
from environment variables in a patch that was not kept.

### 3.2 Test material

| ID | Content |
| --- | --- |
| S1 | 28 wpm, offset 0 Hz, 60 s; SNR 20 dB and 10 dB in 500 Hz |
| S2 | 12 wpm, SNR 20 dB |
| S3 | S1 (20 dB) plus a second station at -961 Hz, +29 dB, 25 wpm |
| S4 | S1 (20 dB) plus a 50 ms noise burst every 10 s, +40 dB in 500 Hz |
| S5 | S1 (20 dB) with fading, 0.2 Hz, 20 dB deep |
| S6 | Steady carrier, SNR 20 dB |
| S7 | Carrier from 0.5 s to 5.5 s, then noise alone to 20 s |
| S8 | 28 wpm, SNR 40 dB |
| R1, R2 | The two real IQ captures of 2026-12-12 at 28.0135 MHz (about 60 s and 65 s, 27 to 30 wpm, tone at 508 Hz) |

### 3.3 Measurements

- Contrast: median key-down level minus the median level in gaps of 1,
  3 and 7 or more dit lengths.
- Threshold range: the width of the range of thresholds (relative to
  the key-down median, 0.5 dB steps) for which under 2% of the frames
  are classified wrongly.
- CER: character error rate of a simple Morse decoder at a threshold
  10 dB below the key-down median, against the text sent.
- Attack overshoot: the peak in the first 15 ms of each key-down
  element against the steady peak of the element.
- Crash recovery: time from the end of a burst to the first key-down
  frame within 6 dB of the key-down median.

## 4. Sweep

About 300 decodes in four stages:

1. Hang 0, 100, 200, 300 and 500 ms times release 0.0006, 0.0002,
   0.00005 and 0.00002 on S1 and S2. Any hang of 200 ms or more with
   release 0.00005 or slower brings the contrast to 26 to 27 dB in all
   gaps at 28 wpm.
2. Hang trigger level |y|^2 of 1, 1.5, 2 and 4, on all scenarios.
   Trigger levels above 1 almost never restart the hang during key-down,
   because the AGC keeps the steady level near 1; they then act like no
   hang. Trigger 1 is the same as "after any gain drop", so the trigger
   is not a parameter. With trigger 1, noise alone settles about 5 dB
   lower than before (S7, section 5.3), and the gain still follows it.
   This stage also showed the cost in S4: 1.7 to 2.0 s recovery at
   release 0.00005, 3.8 s at 0.00002.
3. The real captures showed a startup problem: their IQ is at about
   -84 dBFS, so the gain must rise about 70 dB from its initial value
   of 1. At release 0.00005 the first 5 s were silent; at 0.00002, 10 s.
   Faster releases (0.0001, 0.0002) with longer hangs (300, 500,
   700 ms) shortened the startup and the crash recovery (0.7 to 1.4 s)
   while keeping the contrast.
4. The fast-release floor (-30 and -40 dB) brought the startup back to
   about 0.5 s, as before the change. It did not reduce the contrast at
   40 dB SNR (S8). -30 and -40 dB differ by less than 1 dB in contrast
   and by 50 ms in crash recovery.

Choice: hang 500 ms, release 0.0001, floor -40 dB. A 700 ms hang was
better at 12 wpm (word-gap contrast 26.7 dB against 25.6 dB) but
recovered from bursts about 0.25 s later; at 12 wpm the 500 ms hang
still gives 0% CER at the -10 dB threshold.

## 5. Results with the chosen constants

### 5.1 Contrast and decoding

| Test | Code | Contrast 1 / 3 / 7+ dit gaps (dB) | Threshold range (dB) | CER at -10 dB | Attack overshoot (dB) |
| --- | --- | --- | --- | --- | --- |
| S1, 20 dB | before | 21.1 / 12.6 / 7.2 | 0 | 100% | 7.7 |
| S1, 20 dB | after | 26.6 / 26.7 / 26.2 | 18.5 | 0% | 0.6 |
| S1, 10 dB | before | 11.9 / 7.1 / 5.2 | 0 | 100% | 6.5 |
| S1, 10 dB | after | 16.9 / 16.7 / 16.7 | 7.0 | 69% | 1.3 |
| S2, 12 wpm | before | 16.3 / 7.3 / 5.7 | 0 | 100% | 8.6 |
| S2, 12 wpm | after | 26.9 / 26.5 / 25.6 | 17.5 | 0% | 0.6 |
| S3, second station | before | 21.4 / 12.9 / 7.2 | 0 | 100% | 7.5 |
| S3, second station | after | 26.9 / 26.5 / 26.6 | 18.5 | 0% | 0.5 |
| S5, fading | before | 12.5 / 7.3 / 5.3 | 0 | 100% | 6.3 |
| S5, fading | after | 17.7 / 18.2 / 17.2 | 0 | 58% | 1.8 |
| S8, 40 dB | before | 41.2 / 31.4 / 13.3 | 0 | 34% | 7.9 |
| S8, 40 dB | after | 46.5 / 46.6 / 46.2 | 38.5 | 0% | 0.4 |

At 10 dB SNR the contrast is limited by the noise, not by the AGC: the
noise peaks in the gaps cross a threshold 10 dB down, while a threshold
6 dB down gives 5.6% CER. In S5 the fades (20 dB) are larger than the
margin, so no fixed threshold works; the contrast still rose by 5 to
12 dB.

Real captures (no text, so no CER; the key-down times come from
`iqtruth`):

| Capture | Code | Contrast 1 / 3 / 7+ dit gaps (dB) | Best frame error rate |
| --- | --- | --- | --- |
| R1 | before | 16.9 / 11.9 / 4.5 | 15.0% |
| R1 | after | 22.9 / 24.1 / 18.8 | 2.7% |
| R2 | before | 19.5 / 11.8 / 5.9 | 15.5% |
| R2 | after | 25.5 / 24.6 / 23.5 | 4.7% |

### 5.2 Bursts (S4)

Recovery to within 6 dB of the key-down level after a +40 dB, 50 ms
burst: median 0.79 s, maximum 0.92 s (before: 0.17 s and 0.40 s). The
burst lowers the gain by about 40 dB; the hang then holds it for
500 ms, and the floor and the release bring it back. The plan's goal of
0.5 s cannot be met with a hang that covers a 500 ms gap. Elements sent
in the second after a burst are lost (CER at -10 dB: 10%).

### 5.3 Steady carrier and silence (S6, S7)

- S6: the key-down level is -16.0 dB against -15.4 dB before; the
  spread (90th minus 10th percentile of the frame level) is 0.9 dB
  against 0.7 dB.
- S7, median level in the tone bin relative to the carrier, after the
  carrier ends:

| Time after start (s) | 5.5-6 | 6-7 | 7-8 | 8-10 | 10-14 | 14-20 |
| --- | --- | --- | --- | --- | --- | --- |
| before | -6.9 | -5.1 | -4.9 | -5.3 | -4.9 | -5.0 |
| after | -26.8 | -11.7 | -10.4 | -10.8 | -10.6 | -10.7 |

  In a long silence the noise settles about 5.5 dB lower than before,
  because noise peaks above the target restart the hang. The gain still
  follows the noise.

### 5.4 Startup (R1)

Maximum tone level per 0.25 s in the first 2 s, relative to the
key-down median: before -25, -2, 4, 4 dB; after -30, -28, 3, 1 dB.
Without the floor (release 0.0001 alone) the level was still -15 dB
after 1.5 s.

### 5.5 Regression

- With the three new parameters at their defaults (before the CW values
  were set), CW, WSPR, USB, LSB, AM, DSB and NBFM decodes of S3 and an
  FM decode of `test-files/piano_iqtest.wav` were byte-identical to the
  binary before the change.
- With the CW values set, the same non-CW decodes are byte-identical to
  that binary, and the CW decodes of S1, S2, S4 and R2 are
  byte-identical to the sweep runs with the same values.
- The decodes reported no dropped blocks or samples.
- Review (cpp-expert): no bugs. One comment correction was applied
  (the speed above which 500 ms covers a word gap is 17 wpm, not
  14 wpm). One note: the 3-argument path was compared with Clang on
  macOS. GCC with `-ffp-contract=fast` on an FMA target (such as the
  Raspberry Pi 5) may contract `1 - power` differently than the old
  inline expression, so non-CW outputs there may differ from the old
  code in the last bits.

## 6. Open items

- Live listening to real CW through a SpyServer or a local receiver
  (the user runs `-P`).
- A burst stops reception for about 0.8 s. If this is a problem on air
  (static crashes on the lower bands), a shorter hang (300 ms) recovers
  about 0.2 s sooner at the cost of contrast in word gaps below about
  28 wpm.
- WSPR is unchanged (the plan's decision).
