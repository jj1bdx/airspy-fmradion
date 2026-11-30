# FM broadcast signal flow: Airspy HF+ to the phase discriminator (MPX) output

Scope: branch `dev`, commit db94e20, 2026-11-30. This is a read-only trace by
the cpp-expert agent. Nothing was built or run. The only computation was a
frequency-response calculation on the two hard-coded IF FIR filters (stage 6).

Update (2026-11-30, later): the low-IF behavior and the libairspyhf defaults,
first marked "unverified", were checked afterwards on Airspy HF+ units with
firmware R6.0.0-CD and R5.0.1-CD and against the upstream libairspyhf source. See section 5.
Observations 4 and 6 are resolved (observation 6 fixed in `7422242`).

The architecture skill (`.claude/skills/architecture/SKILL.md`) matches the
code at the level it describes. It says nothing about the HF+ 768 kHz fallback or the IF filter
details.

## 1. Stage summary

All paths are relative to the repository root. The processing chain is
`main.cpp` -> `FmDecoder::process()` -> `PhaseDiscriminator::process()`.

| # | Stage | file:line | Rate in -> out | Filtering |
|---|---|---|---|---|
| 1 | HF+ device config, libairspyhf DSP | sfmbase/AirspyHFSource.cpp:171-263, 275-355 | device: 384000 (default) or 768000 (fallback) | Library DSP on by default: zero-IF rates get DC removal and IQ balancing; all rates get the fine-tuning rotation (section 5). The project sets no DSP or IQ-correction options |
| 2 | rx_callback: float IQ -> `IQSample` | AirspyHFSource.cpp:438-470 | Fs -> Fs | None |
| 3 | `DataBuffer<IQSample>` queue, source thread -> main thread | include/DataBuffer.h:78-98, 151-165; main.cpp:1143 | Fs -> Fs | None |
| 4 | Fs/4 downconverter `FourthConverterIQ` | include/FourthConverterIQ.h; main.cpp:1002, 1195-1197 | Fs -> Fs | None (multiplication by +1, +j, -1, -j). Skipped if `is_low_if()` is true |
| 5 | IF resampler `IfResampler` (r8brain, double) | include/IfResampler.h:31-36; sfmbase/IfResampler.cpp; main.cpp:1004-1007, 1202-1203 | 384k -> bypassed; 768k -> 384k | r8brain, 140 dB stopband, 10% transition band. Bypassed when ifrate == 384000 |
| 6 | Optional IQ channel filter `m_fmfilter` (`-f medium` or `-f narrow`) | sfmbase/FmDecode.cpp:41, 96-102; sfmbase/Filter.cpp:27-84; main.cpp:1014-1039 | 384k -> 384k | 127-tap linear-phase FIR, coefficients hard-coded in sfmbase/FilterParameters.cpp:590 (narrow) and :636 (medium) |
| 7 | IF RMS measurement (monitoring only) | FmDecode.cpp:105 | 384k | None |
| 8 | IF AGC `IfSimpleAgc` | FmDecode.cpp:76, 108; sfmbase/IfSimpleAgc.cpp:35-59 | 384k -> 384k | Per-sample Tisserand-Berviller AGC, target \|y\|=1 |
| 9 | Optional multipath filter `MultipathFilter` (`-E stages`) | FmDecode.cpp:110-134; sfmbase/MultipathFilter.cpp | 384k -> 384k | Complex adaptive NLMS/CMA FIR, 4*stages+1 taps. Bypassed for the first 20 blocks |
| 10 | Phase discriminator `PhaseDiscriminator` | FmDecode.cpp:137; sfmbase/PhaseDiscriminator.cpp:25-46 | 384k complex -> 384k real float (MPX) | None (VOLK atan2 plus phase-difference unwrap) |

## 2. Details per stage

### Stage 1: AirspyHFSource configuration (AirspyHFSource.cpp)

- **Open and rate list.** The constructor opens the device by serial number
  (lines 74-75). It then queries the supported rates with
  `airspyhf_get_samplerates` (lines 87-96).
- **Rate selection** (lines 283-318).
  - `srate=<n>` must be in the device list. `srate=list` returns an error that
    prints the list.
  - With no `srate`, the default is 384000.
  - If 384000 is not in the device list, the source falls back to 768000
    (lines 307-317). This is the firmware 6.0.0 case.
  - If neither is present, `configure` fails.
  - The rate is applied with `airspyhf_set_samplerate` (line 189).
- **Tuning.**
  - The tuner is set to `freq` (default 100 MHz). The accepted range is 1 kHz
    to 31 MHz and 60 MHz to 260 MHz (lines 329-331).
  - `airspyhf_is_low_if()` is queried (line 199). If it returns false, the
    tuner is set to `freq - Fs/4` (lines 206-217). `m_frequency` is the tuned
    frequency; `m_confFreq` is the requested one. `main.cpp:870-875` prints
    both.
  - If the library reports low-IF, the tuner is set to `freq` and no software
    Fs/4 shift happens.
- **Gain.**
  - `hf_att=0` (default): HF AGC on (`airspyhf_set_hf_agc(1)`) and attenuation
    0 (lines 247-259).
  - `hf_att=1..8`: HF AGC off and attenuation set (lines 228-243). The header
    comment says 6 dB per step, up to 48 dB.
  - The code does not call `airspyhf_set_hf_lna`, `set_lib_dsp`, an
    IQ-correction function, or a calibration function. A grep of `sfmbase`,
    `include`, and `main.cpp` found only the `airspyhf_set_*` calls above
    (samplerate, freq, hf_agc, hf_att). The library's default DSP is
    therefore in effect. It is enabled by default; section 5 lists what it
    does.
- **Streaming.** `run()` calls `airspyhf_start(dev, rx_callback, nullptr)`
  (line 392) in a project thread. That thread polls `airspyhf_is_streaming`
  every 100 ms (lines 401-407). The library creates its own transfer and
  consumer threads, which call the callback.
- **Dropped samples.** `transfer->dropped_samples` is accumulated into
  `m_dropped_samples` (line 448).

### Stage 2: callback and format conversion (AirspyHFSource.cpp:438-470)

- The library delivers interleaved `float` I/Q (`airspyhf_complex_float_t`).
  `rx_callback` reinterprets `transfer->samples` as `float*` with
  `len = sample_count * 2` (lines 440, 450).
- `callback()` builds an `IQSampleVector` (`std::vector<std::complex<float>>`).
  It copies pairs with no scaling, DC removal, or filtering (lines 456-465).
- It then calls `m_buf->push(std::move(iqsamples))` (line 468). The block
  length is whatever the library delivers; it is not fixed by the project.
- `main.cpp:898` sets `if_blocksize = 2048` for AirspyHF. That value is used
  only in the status-rate calculation at line 911. It does not size the blocks.

### Stage 3: DataBuffer and thread handoff (include/DataBuffer.h)

- `push()` takes the mutex and enqueues the block with a timestamp. If the
  queue exceeds `max_queue_blocks = 1024`, it drops the oldest blocks and
  prints a warning once per overflow episode (lines 78-98). It then calls
  `notify_all`.
- `pull()` blocks on a condition variable while the queue is empty and the end
  marker is not set (lines 151-165). It returns the block by swap.
- The main thread loop is at `main.cpp:1137-1150`. It exits when
  `pull_end_reached()` is true and `continue`s on an empty block.
- The first block's size divided by the source rate sets the nominal block
  period for the timing statistics (`main.cpp:1156-1160`). This is bookkeeping
  only.

### Stage 4: Fs/4 downconverter (FourthConverterIQ.h; main.cpp:883, 1002, 1195-1197)

- It is enabled when `!up_srcsdr->is_low_if()`. The object is constructed with
  `false`, meaning downconvert.
- It multiplies the stream by the sequence +1, +j, -1, -j using only sign swaps
  and negations. This is exact and has no filter. The phase state `m_index`
  carries across blocks.
- It moves the signal by -Fs/4. This pairs with the tuner offset of
  `freq - Fs/4`, so the target channel ends up at DC.
- The `main.cpp:1189-1191` comment says fine tuning is not needed. The code has
  no fine tuner for FM.
- Rate: 384k -> 384k, or 768k -> 768k, depending on the selected source rate.

### Stage 5: IF resampler (main.cpp:877-1007, 1202-1203; IfResampler)

- **Ratio.**
  - `ifrate = source rate` (`main.cpp:877`).
  - If `-r ppm` is given, `ifrate *= 1 + ppm/1e6` (lines 915-917).
  - For FM, `if_decimation_ratio = ifrate / FmDecoder::sample_rate_if`, where
    `sample_rate_if = 384000` (FmDecode.h:38; `main.cpp:928`).
  - `demodulator_rate = ifrate / if_decimation_ratio`, which is always 384000
    for FM.
- **Bypass test.** `enable_downsampling = (ifrate != demodulator_rate)`
  (line 1007).
  - Source 384000, no `-r`: the stage is bypassed and the samples are moved
    with no copy.
  - Source 768000: ratio 2.0. r8brain converts 768k to 384k.
  - Source 384000 with `-r`: the stage is active at a ratio near 1 and acts as
    a clock-offset corrector.
- **Resampler.**
  - The real and imaginary parts are deinterleaved to double and processed by
    two `r8b::CDSPResampler` instances (IfResampler.cpp:26-31, 52-62).
    `req_trans_band = 10.0` (percent) and `req_atten = 140.0` dB
    (IfResampler.h:35-36). `max_input_length = 65536`.
  - The header comment says the passband edge is 172.8 kHz and the group delay
    is about 0.7 ms.
  - The output is converted back to `float` complex (lines 70-75).
- **Guard.** `main.cpp:958` aborts if the upsampling ratio exceeds 64.

### Stage 6: optional IQ channel filter (FmDecode.cpp:96-102; Filter.cpp:27-84; main.cpp:1014-1039)

- **Option `-f`.**

  | `-f` | `fmfilter_enable` | Coefficients |
  |---|---|---|
  | default | false | `delay_3taps_only_iq` {0,1,0} (unused) |
  | wide | false | `delay_3taps_only_iq` {0,1,0} (unused) |
  | medium | true | `jj1bdx_fm_384kHz_medium` |
  | narrow | true | `jj1bdx_fm_384kHz_narrow` |

- **When disabled**, `if_filtered` points directly at the input vector, so no
  copy is made.
- **Implementation.** `LowPassFilterFirIQ` (constructed with downsample 1)
  stores the reversed coefficients and runs one `volk_32fc_32f_dot_prod_32fc`
  per output sample over a history of `order + n` samples. This is
  real-coefficient FIR filtering of complex data.
- **Coefficients.**
  - Both are 127 taps, hard-coded symmetric (linear-phase) tables in
    sfmbase/FilterParameters.cpp. Design sources are in doc/filter-design/:
    `384kHz-242kHz-127taps` (narrow) and `384kHz-312kHz-127taps` (medium). The
    `.ih_fir` files indicate Iowa Hills design.
  - Group delay is 63 samples at 384 kHz, about 164 microseconds.
  - Response at 384 kHz, computed from the tables:

    | Filter | DC gain | Passband ripple (below 100 kHz) | -3 dB | -6 dB | -60 dB | Gain at 192 kHz |
    |---|---|---|---|---|---|---|
    | narrow | about 0 dB | within +-0.0001 dB | 121.0 kHz | 123.0 kHz | 132.6 kHz | -103 dB |
    | medium | about 0 dB | within +-0.0001 dB | 156.0 kHz | 158.0 kHz | 167.7 kHz | -95 dB |

  - The help text in `main.cpp:143-147` and README.md:158 say medium is
    +-156 kHz and narrow is +-121 kHz. These match the -3 dB points.

### Stage 7: IF RMS (FmDecode.cpp:105)

- `Utility::rms_level_sample` is computed on the filtered input, before the
  AGC. It feeds only the status display (`get_if_rms()`, used at
  `main.cpp:1241`). It does not change the signal.

### Stage 8: IF AGC (FmDecode.cpp:76, 108; IfSimpleAgc.cpp, IfSimpleAgc.h)

- **Constructor arguments:** `m_ifagc(1.0, 100000.0, 0.0001)`, meaning initial
  gain 1.0, maximum gain 100000 (100 dB), rate 1e-4.
- **Algorithm.** For each complex sample: `y = x * g`, then `g *= z`, where
  `z = 1 + rate * (1 - |y|^2)`. The target is |y| = 1.0.
- **Limits.** `z` has a lower limit `min_ratio = 0.5`, so the gain falls at
  most 6 dB per sample. The limit was raised from 0.1 on 20261121
  (CHANGES.md:43, IfSimpleAgc.h). A non-finite gain resets to the initial
  gain. The gain is clamped to the maximum.
- **Loop timing.** The time constant is of the order of 1/(2*rate) = 5000
  samples, about 13 ms at 384 kHz. This is read off the formula, not measured.
  The loop works per sample on the complex value, so it follows amplitude
  changes within a block.
- Rate in/out: 384k.

### Stage 9: multipath filter (FmDecode.cpp:110-134; MultipathFilter.cpp/.h)

- **Enabled** only with `-E stages` (1..1024, `main.cpp:632-633`). Otherwise
  the AGC output is moved to the next stage with `std::swap`.
- **First 20 blocks.** `m_wait_multipath_blocks = 20` (FmDecode.cpp:35). The
  filter is bypassed for the first 20 blocks so the AGC can settle.
- **Structure.**
  - Complex adaptive FIR, order `4*stages + 1`, with the reference tap at index
    `3*stages + 1`. That is three quarters of the span before the reference and
    one quarter after. Each stage covers 4 taps, which is 10.4 microseconds at
    384 kHz (MultipathFilter.cpp:42-45 comment).
  - The adaptation is normalized (alpha = 0.1, scaled by order/145, capped at
    0.5) with a constant-modulus error (MultipathFilter.h:30-47). The
    references are Treichler-Agee and Mochizuki-Hatori (MultipathFilter.cpp
    header comment).
  - The reference tap is pinned to 1+0j.
- **Divergence handling.** If `process()` returns false because the output or
  error is NaN, infinite, or beyond 10 in magnitude, then
  `initialize_coefficients()` and `reset_state()` are called and the AGC output
  is used for that block (FmDecode.cpp:117-129).
- **Rate dependence.** The filter always runs at 384 kHz because the resampler
  precedes it. The stage timing (10.4 microseconds per stage) is therefore the
  same for both device rates.

### Stage 10: phase discriminator (PhaseDiscriminator.cpp:25-46; construction at FmDecode.cpp:55)

- **Construction.** `PhaseDiscriminator(freq_dev / sample_rate_if)` gives
  `75000/384000 = 0.1953125`.
  - `m_normalize_factor = max_freq_dev * 2 * pi`.
  - `m_boundary = 1 / (max_freq_dev * 2)`.
- **Algorithm.**
  - `volk_32fc_s32f_atan2_32f` computes `atan2(imag, real)/normalize_factor`.
    This is the instantaneous phase scaled by the normalize factor, not yet a
    difference.
  - `volk_32f_s32f_32f_fm_detect_32f` then forms the successive-sample phase
    difference. It wraps the difference using the boundary and keeps the
    previous sample in `m_save_value`, which carries across blocks.
  - `Utility::remove_nans` follows (line 45).
- **Output.** `IQSampleDecoded` (float) at 384 kHz. +-1.0 corresponds to
  +-75 kHz deviation (the header says "output value +/- 1.0 represents the
  maximum frequency deviation"). This is the MPX signal.
- **Later use of the MPX (outside this trace).** `FmDecode.cpp:147-155` copies
  it into the baseband buffer and updates the baseband mean and level.
  `get_tuning_offset()` returns `m_baseband_mean * freq_dev` (FmDecode.h:65).

## 3. Differences between a 384 kHz and a 768 kHz source

| Item | 384000 | 768000 |
|---|---|---|
| Device rate selection | default if offered | fallback if 384000 is absent (firmware 6.0.0) |
| Low-IF (`airspyhf_is_low_if()`) | true on R5.0.1-CD (measured, section 5); fw 6.0.0 has no 384000 | false on R6.0.0-CD and R5.0.1-CD (measured, section 5) |
| Tuner offset | none (low-IF; measured: 82.5 MHz for 82.5 MHz) | `freq - 192 kHz` (measured: 82.308 MHz for 82.5 MHz) |
| Fs/4 converter | not used (low-IF) | active, at 768 kHz |
| libairspyhf DC removal and IQ balancer | not run (low-IF) | run (zero-IF) |
| libairspyhf 5 kHz IF shift | no (low-IF) | yes (zero-IF) |
| IF resampler | bypassed (unless `-r` is given) | r8brain 768k -> 384k, ratio 2.0 |
| Samples per block entering decoder | N | N/2 on average (r8brain block outputs vary because of internal state) |
| Everything after stage 5 | identical | identical |

## 4. Observations (not fixes)

1. **Default (and `wide`) filter selection means no IQ channel filter at
   384 kHz.** In that case the only filtering before the discriminator is
   whatever libairspyhf and the HF+ firmware apply. The `-f medium` and
   `-f narrow` filters are the only project-side channel selection.
2. **At 768 kHz the project adds a filter stage that 384 kHz does not have.**
   The r8brain stage has a 10% transition band and 140 dB stopband, with the
   passband edge at 172.8 kHz (IfResampler.h). The medium and narrow filters
   are designed for 384 kHz and work unchanged because the resampler precedes
   them. Their names and coefficients assume 384 kHz and would be wrong at any
   other rate. All paths produce exactly 384 kHz for FM, so no inconsistency
   exists today.
3. **The FM filters depend on `FmDecoder::sample_rate_if` staying 384000.** A
   change to that constant would require redesigning `jj1bdx_fm_384kHz_*`, the
   multipath stage spacing (10.4 microseconds), the pilot PLL constants, and
   the de-emphasis, which use `sample_rate_if`.
4. **Resolved (section 5).** Library-side DSP is not configured by the
   project. `airspyhf_is_low_if()` is false at 768 kHz on R6.0.0-CD, so the
   software Fs/4 shift applies for the 768 kHz fallback, and the library
   defaults (DSP on, IQ balancer at zero-IF rates) are in effect.
5. **`if_blocksize = 2048` for AirspyHF is a status-rate constant, not a block
   size** (`main.cpp:898, 911`). The actual block size comes from the library.
   This is harmless but can be misread as the HF block size. The status rate is
   computed from the source rate, not the ppm-adjusted rate, so it is
   unaffected by `-r`.
6. **Fixed in `7422242`.** The `IfResampler.h:39` comment said "output_rate:
   input sampling rate"; it now says "output sampling rate".
7. **`-r ppm` with a 384 kHz source turns the resampler on.** The ratio is close
   to 1 but not 1, so `enable_downsampling` is true and r8brain runs at 384 kHz
   (about 0.7 ms group delay, per the IfResampler.h comment). With no `-r` the
   384 kHz path has no resampler delay.
8. **Order of IF RMS versus AGC.** The IF level on the status line is measured
   after the optional channel filter and before the AGC, so it reflects the
   filtered power. With the default filter it reflects the full resampled
   384 kHz band.
9. **AGC runs before the multipath filter.** The multipath filter's adaptation
   assumes a roughly constant reference level of 1.0 (MultipathFilter.h:21-22,
   30-47). The 20-block hold at FmDecode.cpp:35 exists for AGC settling.
   Because the gain can fall by at most 6 dB per sample (`min_ratio = 0.5`) but
   rises slowly (rate 1e-4), a sudden strong impulse is followed by a slow gain
   recovery. doc/AGC_STEP_TEST_RESULTS_20261121.md records the test behind the
   `min_ratio` change.
10. **The phase discriminator differences the phase of single samples instead
    of using the product of conjugates.** It takes atan2 of each sample and
    differences the results, with wrapping handled by `fm_detect`. This is a
    valid discriminator, but it differs from the common
    `arg(x[n] * conj(x[n-1]))` form. The two give the same result when the wrap
    logic is correct. The project adds `remove_nans` as a safeguard. The
    numerical behavior was not tested.
11. **The narrow filter is -3 dB at +-121 kHz and -60 dB at +-132.6 kHz.** This
    rejects strong adjacent channels at 200 kHz spacing better, but it also
    cuts the outer sidebands of a full-deviation stereo signal. The medium
    filter does the same to a lesser degree. This is a property of the design,
    not a defect. Reception quality was not evaluated.

## 5. libairspyhf behavior (checked 2026-11-30)

### Low-IF per sample rate, measured

- Device: Airspy HF+, firmware R6.0.0-CD, S/N `0x3652A980E9C746F7` (from
  `airspyhf_info`, library version 1.8.1).
- Method: the scratchpad `build-dev` binary (`db94e20`), `-t airspyhf -c
  freq=82500000[,srate=<rate>] -W <file>`, stopped after 5 s with
  `gtimeout -s INT`. No `-P`. `main.cpp:870-875` prints "device tuned for" only
  when the tuner frequency differs from the requested one, which happens when
  `is_low_if()` is false (`sfmbase/AirspyHFSource.cpp:199-217`).

| Rate | Device tuned for | `airspyhf_is_low_if()` | Project Fs/4 shift |
|---|---|---|---|
| 1475000 | 82.13125 MHz (82.5 - 0.36875) | false (zero-IF) | yes |
| 1024000 | 82.244 MHz (82.5 - 0.256) | false (zero-IF) | yes |
| 768000 (default on fw 6.0.0) | 82.308 MHz (82.5 - 0.192) | false (zero-IF) | yes |
| 650000 | 82.5 MHz | true (low-IF) | no |
| 512000 | 82.5 MHz | true (low-IF) | no |
| 256000 | 82.5 MHz | true (low-IF) | no |
| 192000 | 82.5 MHz | true (low-IF) | no |

The architecture per rate comes from the firmware
(`AIRSPYHF_GET_SAMPLERATE_ARCHITECTURES`, read once at open).
`airspyhf_set_samplerate` updates `is_low_if` from that table. If the firmware
does not answer, the library assumes zero-IF for all rates.

Firmware R5.0.1-CD, measured later on 2026-11-30 with the same method and
binary (S/N `0x3B52A85D4134468D`, library 1.8.1 rebuilt with `eebf116`; all
runs stereo, no dropped blocks or samples, WAV files complete):

| Rate | Device tuned for | `airspyhf_is_low_if()` | Project Fs/4 shift |
|---|---|---|---|
| 912000 | 82.272 MHz (82.5 - 0.228) | false (zero-IF) | yes |
| 768000 | 82.308 MHz (82.5 - 0.192) | false (zero-IF) | yes |
| 650000 | 82.5 MHz | true (low-IF) | no |
| 456000 | 82.5 MHz | true (low-IF) | no |
| 384000 (default on fw 5.0.1) | 82.5 MHz | true (low-IF) | no |
| 228000 | 82.5 MHz | true (low-IF) | no |
| 192000 | 82.5 MHz | true (low-IF) | no |

On both firmware versions, 768000 is zero-IF and 650000 and below are low-IF.
The default rate therefore takes a different path on each firmware:

| | fw 5.0.1, 384000 (low-IF) | fw 6.0.0, 768000 (zero-IF) |
|---|---|---|
| libairspyhf | fine-tuning rotation only | DC removal, IQ balancer, 5 kHz IF shift, fine-tuning rotation |
| airspy-fmradion | no Fs/4 shift, resampler bypassed | Fs/4 shift, r8brain 768k -> 384k |

### Library defaults

- Linked library: `/usr/local/lib/libairspyhf.0.dylib` -> 1.8.1 (`otool -L`
  on the build; the CMake cache points to `/usr/local`, not Homebrew's 1.6.8).
  Rebuilt by the user from master including `eebf116` later on 2026-11-30
  (see "Library version note").
- Source read: upstream `airspy/airspyhf` master (`libairspyhf/src/airspyhf.c`,
  `iqbalancer.c`, `iqbalancer.h`). The installed `airspyhf.h` and
  `iqbalancer.h` are identical to master; the installed binary was not
  compared with the source.
- airspy-fmradion calls none of `airspyhf_set_lib_dsp`, `airspyhf_set_hf_lna`,
  `airspyhf_set_calibration`, `airspyhf_set_optimal_iq_correction_point`,
  `airspyhf_iq_balancer_configure`, or `airspyhf_set_frontend_options`.

Defaults set at open (`airspyhf_open_init`):

- `enable_dsp = 1`.
- `freq_shift = 0`, `filter_gain = 1.0` (replaced per rate by the firmware's
  filter gain in `airspyhf_set_samplerate`: `10^(-gain/20)`).
- Calibration: if the device flash holds a record with `CALIBRATION_MAGIC`,
  the library loads `calibration_ppb`, the VCTCXO calibration, and the
  front-end options from it. Otherwise all three are 0.
- IQ balancer created with initial phase 6e-5 and amplitude -0.0045.

Processing of each block in the consumer thread:

1. Conversion from int16 to float: `x * (1/32768) * filter_gain`.
2. If `enable_dsp` and zero-IF:
   - DC removal: running average per I and Q with rate `DcTimeConst = 1e-4`,
     subtracted from each sample.
   - IQ balancer: adaptive phase and amplitude correction estimated with a
     4096-bin FFT over a working buffer (`BuffersToSkip`, `FFTIntegration`,
     `FFTOverlap`, `CorrelationIntegration` depend on the build), applied to
     every sample.
3. If `enable_dsp`: fine-tuning rotation by `freq_shift` (all rates).

Tuning (`airspyhf_set_freq_double`):

- If `enable_dsp` and zero-IF, the LO is tuned `DEFAULT_IF_SHIFT = 5000` Hz
  above the requested frequency, rounded to 1 kHz. `freq_shift` is set so the
  rotation brings the requested frequency back to DC in the library output.
  The calibration (ppb) and the firmware's frequency delta are included.
- In low-IF mode there is no 5 kHz offset; only the rounding residual and the
  calibration are corrected by the rotation.

Resulting chain at 768 ksps on fw 6.0.0: firmware -> library int16 to float
-> DC removal -> IQ balancer -> fine-tuning rotation -> callback (stage 2) ->
project Fs/4 shift (stage 4) -> r8brain 768k to 384k (stage 5).

### Library version note

The low-IF measurements above used the 1.8.1 build of 2025-11-22, which
predates upstream commit `057f287` (2026-11-24), "Fix heap overflow when
reading samplerate architectures", merged in master as `eebf116`. Before that
fix, the architecture read requests `len * sizeof(uint32_t)` bytes into a
`len`-byte buffer. That overflows only if the firmware returns more than `len`
bytes. The fix also rejects a rate count of 0 or above 100 and an attenuator
step count of 0. The tests ran without errors on the old build.

Update (2026-11-30, later): the user rebuilt and installed libairspyhf from
upstream master including `eebf116` (`/usr/local/lib/libairspyhf.1.8.1.dylib`,
`libairspyhf.a`, and the `airspyhf_*` tools dated Nov 30 18:16; the headers
were not reinstalled, and `eebf116` changes only `airspyhf.c`). The version
string is still 1.8.1, so the fix was verified by disassembling
`airspyhf_open_init` in the installed dylib:

| Fix | Installed code |
|---|---|
| Rate count 0 or above 100 rejected | `sub w8, w23, #1; cmp w8, #0x63; b.hi` to the single-768000 fallback |
| Architecture read (request 14) is `max(len, 1)` bytes | `csinc` to `max(len, 1)`, no shift; the rate read (request 3) keeps `ubfiz ..., #2` (4 bytes per rate) |
| Attenuator step count 0 rejected | `cbz w22` to the 9-step fallback |

Device check with the new library (R6.0.0-CD, S/N `0x3652A980E9C746F7`,
scratchpad `build-dev` binary, which loads the library dynamically and needed
no rebuild; FM 82.5 MHz, `-W`, `gtimeout -s INT 5`, no `-P`): no `srate` and
`srate=768000` give 768000, "device tuned for 82.308 [MHz]" (zero-IF), IF / 2,
stereo; `srate=650000` gives low-IF (no offset), stereo. All three runs: no
dropped blocks, no dropped samples, WAV files complete. The low-IF results
match the measurement with the old build.

## Files read

- .claude/skills/architecture/SKILL.md
- sfmbase/AirspyHFSource.cpp
- include/AirspyHFSource.h
- include/DataBuffer.h
- main.cpp
- include/FourthConverterIQ.h
- include/IfResampler.h
- sfmbase/IfResampler.cpp
- sfmbase/FmDecode.cpp
- include/FmDecode.h
- sfmbase/Filter.cpp
- sfmbase/FilterParameters.cpp
- sfmbase/IfSimpleAgc.cpp
- include/IfSimpleAgc.h
- sfmbase/MultipathFilter.cpp
- include/MultipathFilter.h
- sfmbase/PhaseDiscriminator.cpp
- include/PhaseDiscriminator.h
