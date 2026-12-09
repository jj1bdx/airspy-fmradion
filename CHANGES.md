[//]: # (-*- coding: utf-8 -*-)

# changes and known issues of airspy-fmradion

## Git submodules required

The following submodules are required:

* [r8brain-free-src](https://github.com/avaneev/r8brain-free-src)
* [{fmt}](https://github.com/fmtlib/fmt)
* [jj1bdx's fork of cmake-git-version-tracking](https://github.com/jj1bdx/cmake-git-version-tracking)

## Platforms tested

* Mac mini 2023 Apple Silicon (M2 Pro), macOS 27.0, Apple clang version 21.0.0 (clang-2100.3.34.2)
* Ubuntu 26.04 LTS x86\_64, gcc 15.2.0
* Raspberry Pi 5 with Raspberry Pi OS 64bit Lite (Debian Trixie 13.6), gcc 14.2.0

## Features under development

* C++23 `std::print()` functionality requirement will be mandated once it is available on all platforms of macOS, Ubuntu LTS, and Raspberry Pi OS.

## Known limitations

* The author observed output sound cracking on PortAudio on macOS, when computing-intensive jobs/actions are performed on the other jobs (such as Web browsers) of the same computer. This hasn't been observed on file recording, which uses a different output driver.
* libsndfile 1.1 or later is required. MP3 file output (`-C`) also requires libsndfile built with LAME and mpg123.
* For Raspberry Pi 3 and 4, Airspy R2 10Msps and Airspy Mini 6Msps sampling rates are *not supported* due to the hardware limitation. Use in 2.5Msps for R2, 3Msps for Mini.
* Since 20231227-0, the buffer length option `-b` is no longer handled and will generate an error. The audio sample data sent to AudioOutput base classes are no longer pre-buffered.
* The author observed anomalies of being unable to run PortAudio with the `snd_aloop` loopback device while testing on Raspberry Pi OS 32bit Debian *Bullseye*. Portaudio anomaly support is out of our development scope.
* The measured end-to-end delay between an analog FM radio and airspy-fmradion FM `-E 100` stereo reception using USB DAC FiiO K7, macOS 26.5 on Mac mini 2023, is 151 milliseconds with the default output latency, 54 milliseconds with `-L 10`, and 37 milliseconds with `-L 5`; the PortAudio/CoreAudio output stage accounts for nearly all of it, while the Airspy HF+ and the entire decode chain contribute only 6 to 7 milliseconds. Values in the lowest CoreAudio grant bucket (`-L 3` and below) are unusable because the delay never settles and grows by about 1 millisecond per second; see doc/LATENCY_MEASUREMENT_20260725.md for the method and the full `-L` ladder.
* SpyServer source (`-t spyserver`): the connection is not re-established after the server closes it or stops sending data; airspy-fmradion exits with status 1. The protocol has no authentication or encryption. The digital gain setting of the server (`IQ_DIGITAL_GAIN`) is not sent; an Airspy HF+ server then delivers a low I/Q level (about -67 dB IF level in a test), which the FM decoder tolerates.

### Intel Mac is no longer supported

Intel Mac hardware is no longer supported by airspy-fmradion, effective 20260914.

## Changes (including requirement changes)

* dev 20261209: SpyServer source: CLIENT_SYNC messages that arrive before the first I/Q message are no longer treated as changes during reception. The server sends them in reply to the settings at startup, and they describe intermediate states, so a server that does not allow control caused a false `outside the server's IQ center range` warning for a valid `freq`, and a server that allows control could receive an extra `IQ_FREQUENCY` request. When the server does not allow control, `freq` is now checked at the first I/Q message against the range the server allows at the chosen sample rate. This range narrows as the rate rises; on an Airspy HF+ server at 1475000 Hz it was 100 MHz ±317.5 kHz at 737500 Hz and the device center alone at 1475000 Hz. A frequency outside the range ends the run with `ERROR: source:` and exit status 1; a frequency inside it prints the range. The DC spike warning is now also checked at startup when the server does not allow control. The format in the startup messages is followed by `(forced by the server)` when the server forces the I/Q format.
* dev 20261209: The "experimental" labels are removed from the usage text (`-C`, `--realtime`, and the FileSource configuration options) and from README.md (`--portaudio-prefill`, `--portaudio-prefill-adapt`, and `--realtime`). The behavior of these options is unchanged.
* dev 20261208: New source `-t spyserver` receives an I/Q stream from an Airspy SpyServer over TCP and decodes it with the existing demodulators. See the "SpyServer configuration options" section of README.md for the keys (`host`, `port`, `freq`, `srate`, `decimation`, `format`, `gain`, `blklen`, `timeout`) and the bandwidth table.
  * The I/Q rate is chosen from the rates the server offers (its maximum rate divided by a power of two): by default, the lowest at or above the demodulator rate (384 kHz for FM, 48 kHz for the other modes). The I/Q resampler converts it to the demodulator rate. An explicit `srate=` or `decimation=` is used as given if the server offers it.
  * The I/Q format is the one given with `format=`; without it, `int16`, or `uint8` for an RTL-SDR server. A format forced by the server overrides both, with a warning if `format=` asked for another one. If no data arrives after an explicit `format=float` or `format=int24`, the error suggests `format=int16` or `format=uint8`.
  * The server's limits are checked before streaming: the frequency must be inside the server's I/Q center frequency range, the decimation must be at or above the server's minimum, and `gain=` is sent only if the server allows control (`CanControl`).
  * During reception, lost messages are counted from the sequence numbers and reported as `SDR dropped samples`. If another client moves the frequency, the configured frequency is requested again, up to 3 times in a row. NaN and infinite `float` samples are replaced with zero and counted.
  * Tested against a server with protocol 2.0.1922: an Airspy HF+ Discovery on a local network decoded FM in stereo at 82.5 MHz for 20 seconds with no lost data (737.5 kHz I/Q rate, `float`). Also tested with a fake server that streams I/Q recordings: the FM output for `test-files/joakfm-20260715045930z-iq.wav` is bit-identical to `-t filesource` on the same file.
* dev 20261208: When the source thread fails during reception (a SpyServer connection closed or idle, or an RTL-SDR read error), airspy-fmradion now prints `ERROR: source: <reason>` after stopping and exits with status 1. Previously the RTL-SDR source printed only its own message (`RtlSdrSource::run: rtlsdr_read_async failed`), and the exit status was 0. A normal end (a signal, or the end of a file) is unchanged.
* dev 20261208: Internal: each source is told the sample rate the demodulator needs (`Source::set_target_rate()`) before configuration, and the IF decimation ratio is computed from it instead of from per-mode constants in `main.cpp`. The decoded audio of `test-files/piano_iqtest.wav` is bit-identical to the previous build for `fm`, `nbfm`, `am`, and `usb`.

* dev 20261207: libsndfile 1.1 or later is now required. CMake stops at configure time when pkg-config finds an older version. The conditional compilation flag `LIBSNDFILE_MP3_ENABLED` is removed, and the MP3 output option `-C` is always compiled. The library is now searched for in the directory pkg-config reports, so the linked libsndfile is the one whose version was checked. Tested: configure fails with libsndfile 1.0.31 and succeeds with 1.2.2.
* dev 20261207: `-C` now checks at startup whether libsndfile can write MP3, before the output file is created. If libsndfile was built without LAME and mpg123, airspy-fmradion prints `ERROR: -C requires MP3 (MPEG Layer III) support, which libsndfile-<version> lacks; rebuild libsndfile with LAME and mpg123` and exits with code 1. Previously, the output file was created or truncated and the run then failed with `File contains data in an unimplemented format.`
* dev 20261207: CMake 3.21 or later is now required (previously 3.18). The obsolete `cmake_policy(SET CMP0003 NEW)` workaround and the CMake version check for `EXPORT_COMPILE_COMMANDS` are removed.
* 20261130-0: fix for Airspy HF+: Airspy HF+ firmware 6.0.0 no longer supports the sampling rate of 384kHz, though it still supports 768kHz. The default rate choices have been expanded from 384kHz only to 384kHz and 768kHz to accommodate the change. Explicitly setting the rate with `srate` also works again on firmware 6.0.0.
* dev 20261122: {fmt} and cmake-git-version-tracking are now git submodules at the repository root, in `fmt/` and `cmake-git-version-tracking/`, instead of being downloaded by CMake FetchContent at configure time. The pinned commits are unchanged ({fmt} 12.2.1, cmake-git-version-tracking `6c0cb87`). In an existing clone, run `git submodule update --init --recursive` after pulling this change, and remove the old build directory, which contains the FetchContent copies under `_deps`. CMake now stops with an error when a submodule is missing, and warns when a submodule is not at its pinned commit or has local changes. The new target `check_submodules` (`cmake --build build --target check_submodules`) fails in those cases. It is not part of `all`. The FM decode of `test-files/piano_iqtest.wav` is byte-identical to the decode with the FetchContent build.
* dev 20261122: Updated {fmt} from 12.2.0 to 12.2.1, a bug-fix release. None of its three fixes applies to the code here: a buffer size overflow on 32-bit targets, an out-of-bounds read when parsing `std::error_code` format specifiers, and formatting `nullptr` with `FMT_COMPILE` or `fmt::to_string()`. The FM decode of `test-files/piano_iqtest.wav` is byte-identical to the decode with 12.2.0.
* dev 20261122: Updated r8brain-free-src from Version 7.1 to Version 7.7. The upstream changes include faster filter design on 64-bit platforms (7.6) and a closed-form LPF design function (7.7).
  * FM decode of `test-files/piano_iqtest.wav`, compared with the same `dev` commit built with 7.1: the outputs are sample-aligned (lag 0) with the same gain, and after the first 0.5 s they match within float32 rounding (-140 dB rms difference). In the first 0.5 s the difference is -28.5 dB rms, with a peak of 0.081 at 0.19 s. The 7.7 output is 127 samples (2.6 ms) shorter, and all of the missing samples are at the end.
* dev 20261121: The lower limit of the per-sample gain ratio of the IF AGC (`IfSimpleAgc::min_ratio`) is raised from 0.1 to 0.5, so the IF gain drops by at most 6 dB per sample instead of 20 dB. In tests with synthesized IF level changes, the 0.1 limit made the FM output with the multipath filter (`-E`) worse after single-sample impulses of +40 dB or more: the difference from an undisturbed decode was 2.8 to 4.4 dB larger in rms and lasted about 2 s longer, and it was audible in a listening test. No test showed 0.5 worse than 0.1. The AF AGC limit (`AfSimpleAgc::min_ratio`) stays at 0.1. See doc/AGC_STEP_TEST_RESULTS_20261121.md.
  * Decoded audio of `test-files/piano_iqtest.wav` is byte-identical to the previous build for FM, FM `-E 36`, AM, and NBFM, since the limit does not act on that recording. On test clips where the limit acts, FM output equals the 0.5-limit test build exactly.
* dev-agc-fix 20261120: Lower limit on the per-sample gain ratio of the IF and AF AGCs (`IfSimpleAgc`, `AfSimpleAgc`). The first-order Taylor form of the Tisserand–Berviller gain update, z = 1 + rate × (1 − y²), becomes zero or negative when y² ≥ 1 + 1/rate, that is, when the input rises suddenly by about 1/√rate in amplitude above the level the gain had settled for. The gain then becomes zero, changes sign, or alternates in sign without end; a simulation with the FM IF AGC settings (rate 1e-4, maximum gain 1e5) after silence showed a limit cycle that never ends. See doc/AGC_Z_FLOOR_REVIEW_20261120.md for the review and simulations.
  * z is now limited to at least 0.1 (`min_ratio`), so the gain drops by at most 20 dB per sample and stays positive. Normal operation, the settled level, and the rise rate are unchanged.
  * The constructors assert that the initial gain is positive.
  * The `IfSimpleAgc` gain ratio is now computed in float (`1.0f` literals) instead of double narrowed to float.
  * Decoded audio: FM is byte-identical to the previous build. AM and NBFM differ by 1 LSB on 42 and 14 of 2.88 million 16-bit samples, from the float computation of z; a build with only the lower limit is byte-identical, so the limit did not take effect on the test recordings.
* dev 20261114: Timing telemetry for diagnosing output underflows, and corrections to the experimental `--realtime` option. Decoded audio is unchanged: file decodes are bit-exact with and without `--realtime`, for FM (default, `-E 36`), AM, and custom file source block lengths. The PortAudio (`-P`) path and real SDR sources have been build-verified only and still need a field test.
  * With `-v`, the status line also shows `Wake=` (the longest time from a block entering the queue to the waiting decode thread receiving it, and the count above 1 millisecond), `Gap=` (the longest time between two blocks from the source, and the count above 1.5 block periods), and `Dec=` (mean and maximum decode time per block, and the count above one block period). With `--realtime`, `DecC=` counts the blocks whose decode time exceeded the computation value of the thread policy. These work with and without `--realtime` and without `-P`.
  * Three more `Summary:` lines are printed at exit: the wake latency with counts above 1, 2, 5, 10, and 20 milliseconds and a histogram; the number and maximum age of blocks that were already queued when the decode thread returned, and the gaps between blocks; and the decode time.
  * `--realtime`: the computation is now requested as half the constraint. The macOS kernel raises a smaller value to that, so the quarter of a block stated in the dev 20261019 entry never took effect. The startup line shows the values read back from the kernel.
  * `--realtime`: the block period now comes from the first received block, so it is correct for a file source with a custom `blklen`. The policy is therefore applied at the first block, not before the decode loop.
  * `--realtime`: the decode thread checks every 2 seconds that it still has the policy; a loss is reported once, as `RT=LOST` on the `-v` line, and in the exit summary. Workgroup interval errors are counted and reported at exit, not printed from the decode thread. Normal scheduling is restored when the decoder stops.
  * doc/UNDERFLOW_RESEARCH_20261019.md has dated corrections in sections 4.8, 7, and 7.1.
  * `--realtime` now also gives the SDR source threads a time-constraint policy (constraint one source block, computation half of it), without the workgroup: the RTL-SDR and file source threads, and the two threads that libairspyhf and libairspy create (consumer and transfer). The Airspy threads are found by listing the threads of the process before and after the library start call; the policy is applied only if exactly two new threads appear, and otherwise only to the thread that runs the data callback. The main thread waits up to 2 seconds for this before it creates other threads. The libusb run-loop thread is not covered. A `realtime:` startup line per source shows the values read back from the kernel, and a `Summary:` line at exit reports whether the threads still held the policy. File decodes are bit-exact; on a file source the longest gap between blocks dropped from 8 to 12 milliseconds to 5.4 milliseconds in two runs each. The Airspy and RTL-SDR paths were tested only with a program that imitates the library threads, not on a device. See doc/THREAD_OPTIMIZATION_20261114.md for the analysis and the plan.
  * `--realtime` now creates and joins the interval workgroup only when the output is PortAudio (`-P`). With file or standard output the decode thread gets the time-constraint policy alone, and the startup line shows `workgroup not used`. The `-P` case is unchanged. File decodes are bit-exact with and without `--realtime`. This is step 5 of doc/THREAD_OPTIMIZATION_20261114.md.
  * `IfResampler::process()` keeps its two deinterleaved input vectors as class members, so it no longer allocates and frees them for every block on the decode thread. This is the `IfResampler` part of step 6 of doc/THREAD_OPTIMIZATION_20261114.md. AM and NBFM file decodes, which use the resampler, are bit-exact.
* dev 20261019: Experimental measures against PortAudio output underflows on macOS, from ranks 1 to 3 of section 7 of doc/UNDERFLOW_RESEARCH_20261019.md. Decoded audio is unchanged: file decodes are bit-exact with and without `--realtime`. The PortAudio (`-P`) path has been build-verified only and still needs a field test; the thread policy and workgroup were run on a file source.
  * Telemetry: the start-up underflow (reported by the prefill write or the first block) is counted apart from the others and shown as `UF=n(+s)` on the `-v` line and as `(+s at start)` in the exit summary. The ring fill is now also sampled before each write, and its minimum (the trough, excluding the first block) is shown as `Trough=` and as `min ring fill=`.
  * On macOS the ring capacity follows PortAudio 19.7.0's own formula (next power of two of the larger of twice the suggested latency and three device buffers) instead of the reported output latency, which overstated it; other platforms keep the old estimate. The prefill clamp uses the corrected value.
  * On macOS the device IO buffer size is shown as `IOBuf=` frames on the `-v` line and in the summary, and a warning is printed once if it changes after the stream starts.
  * **Experimental:** new long-only option `--realtime` (macOS only; ignored with a warning elsewhere). It gives the decode thread a time-constraint policy (period and constraint one IF block, computation a quarter of it), and then joins an interval workgroup (`AudioWorkIntervalCreate`) that is started when a block is received and finished before its output write. A failure prints a warning and decoding continues without it. The code is in `include/RealtimeThread.h` and `sfmbase/RealtimeThread.cpp`; CoreAudio and AudioToolbox are linked on macOS.
* 20261017-0: PortAudio output telemetry and experimental prefill options, a separate status printer thread, a shorter multipath filter startup wait, and C++ cleanups. Decoded audio changes only for FM with `-E`, through the shorter wait. The PortAudio (`-P`) path has been build-verified only and still needs a field test. The changes include:
  * New `-v`/`--verbose` option showing output, queue, and SDR drop counters, with a summary at exit (dev-status-thread 20261010)
  * The status line and stereo lock messages are printed by a separate thread, so a stalled terminal no longer stalls decoding (dev-status-thread 20261010)
  * Raised the `-L` maximum from 40 to 100 milliseconds
  * Experimental `--portaudio-prefill` and `--portaudio-prefill-adapt` options (dev-status-thread 20261010)
  * Shortened the multipath filter startup wait from 100 to 20 IF blocks (dev 20260812)
  * The displayed FM IF level is now measured after the IF filter
  * Fixed `-P` argument parsing, PortAudio option warnings, ring fill telemetry, and `DataBuffer` overflow reporting; see doc/BUGS_20261017.md
  * Fewer heap allocations, and `const` and reference cleanup (dev 20260923 to dev 20260930)
  * Dropped Intel Mac support
* dev-status-thread 20261010: First steps against PortAudio output disruption on macOS under heavy host load (the known limitation above). This implements proposals P1 to P3, plus P4 as experimental options, of doc/PORTAUDIO_DISRUPTION_20261010.md, which reviews the causes and ranks the remedies. Decoded audio is unchanged: verified bit-exact against the previous build for FM (default, `-E 36`), AM, and NBFM file decodes. The PortAudio (`-P`) path has been build-verified only and still needs a field test.
  * New `-v`/`--verbose` option: the status line also shows the `DataBuffer` queue size and its high-water mark, dropped queue blocks, PortAudio output underflows, the estimated output ring fill (current/maximum/capacity in milliseconds), and the samples the Airspy R2 or Airspy HF+ device reported dropped. PortAudio underflows (`paOutputUnderflowed`) were previously discarded without a trace.
  * A one-line summary of these counters is printed at exit unless `-q` is given.
  * On macOS, the program asks for the user-interactive thread QoS class at startup, so the decode thread and threads created later get it; the signal-handling thread and the status printer thread lower themselves to the utility class.
  * The status line and the "got/lost stereo signal" messages are now printed by a separate thread (`StatusPrinter`, in `include/StatusPrinter.h` and `sfmbase/StatusPrinter.cpp`). The decode loop publishes a new status snapshot about every 0.11 second, and the printer thread, which checks for one every 50 milliseconds, prints it when it arrives. The decode loop never waits for it, so a stalled terminal no longer stalls decoding: in a test with the terminal output undrained for 12 seconds, the previous build stopped decoding for the whole period, while the new build kept decoding in real time.
  * The `--quiet` long option no longer takes an argument, matching `-q`; previously `--quiet -h` consumed `-h` as its argument.
  * The maximum value of `-L` is raised from 40 to 100 milliseconds, so that the output ring can hold a larger prefill. The default is unchanged: without `-L`, the device default latency is used, floored at 40 milliseconds.
  * **Experimental:** new long-only options `--portaudio-prefill ms` and `--portaudio-prefill-adapt ms` (P4) prime the PortAudio output ring with silence, so the stall tolerance becomes a parameter instead of depending on how the ring happened to fill at startup. Both default to 0 (off), which keeps the previous behavior, and both are ignored unless `-P` is used. Their names, ranges, and behavior may change or be removed after the field test.
    * `--portaudio-prefill ms` (0 to 100) writes ms of silence once, just before the first audio block, adding ms of latency in exchange for about ms of stall tolerance.
    * `--portaudio-prefill-adapt ms` (0 to 100) appends 10 milliseconds of silence after each output underflow until the total prefill reaches ms; it never shrinks.
    * Both are clamped at the first write to the estimated ring capacity minus one audio block, with a warning, so they are meant for `-L 8` to `-L 10`, where the CoreAudio grant leaves room. The total prefill is shown as `Pre=` on the `-v` status line and as `prefill=` in the exit summary.
* dev 20260930: Shortened source code comments longer than three lines in `include/*.h`, `sfmbase/*.cpp`, and `main.cpp`. Of the 121 such comment blocks, 65 were summarized: 60 now fit in three lines or fewer and 5 still take four. Where the reasoning is already recorded under doc/, the comment keeps the facts a maintainer needs and points to that document. License and copyright notices, commented-out code, reference citations, and text copied from upstream were left unchanged. The change touches only comments (31 files, +171/-390 lines); a token-by-token comparison with comments stripped shows the code is identical in all 31 files. Four comments were also corrected: the pole relation in `sfmbase/Filter.cpp`, the "shigt" typo in `sfmbase/FineTuner.cpp`, the garbled parameter description in `include/AirspyHFSource.h`, and a stale pointer in `include/Filter.h`, which now points to doc/LPF_VOLK_20260725.md for the index algebra instead of `Filter.cpp`. Reference: doc/COMMENT_TRUNCATION_20260929.md.
* dev 20260928: `FmDecoder::process()` now takes its input by `const` reference, like `AmDecoder::process()` and `NbfmDecoder::process()`. The by-value parameter (V41, 20260504) was meant to let the no-IF-filter path move the block, but the caller passes the hoisted `if_samples`, so every FM-mode IF block was copied at the call instead. Without an IF filter, the decoder now reads the input directly. Decoded output is unchanged. This cuts heap allocation calls in FM mode by about 20% (one per block) with or without the IF filter; CPU time and peak memory show no measurable change. Verified bit-exact against the previous build for FM (default, `-E 36`, `-X`, `-f narrow`), AM, and NBFM decodes, with no new compiler warnings. Reference: doc/DECODER_ARGS_20260928.md.
* dev 20260924: Moved `main.cpp`'s per-block buffers (`if_shifted_samples`, `if_samples`, `audiosamples`) out of the main loop so they keep their allocations between blocks, and made the FM (mono), AM, and NBFM decoders swap their output buffer into `audio` instead of moving it, so neither side has to reallocate. Decoded output is unchanged. This cuts heap allocation calls by 16.6% in FM mode and 33.3% in AM mode; CPU time and peak memory show no measurable change. Verified bit-exact against the previous build for FM (default, `-E 36`, `-X`, `-f narrow`), AM, and NBFM decodes, with no new compiler warnings. Reference: doc/MAIN_CPP_SWAP_20260924.md.
* dev 20260923: C++ object cleanup to keep the number of mutable objects small; decoded output is unchanged. Added `const` to locals, member variables, and member functions (including `Source`'s getters and all device overrides), passed strings and filter coefficients by `const` reference, removed a no-op `std::move` into `AudioOutput::write()`, and made `AmDecoder::process()` take its input by `const` reference, which removes one copy of every AM-mode IF block. `FmDecoder::process()` now swaps rather than moves the AGC output buffer, so the buffer keeps its allocation between blocks. Verified bit-exact against the previous build for FM (default, `-E 36`, `-X`, `-f narrow`), AM, and NBFM decodes, with no new compiler warnings. Reference: doc/CPP_OBJECTS_20260923.md.
* dev 20260813: Re-evaluated the multipath filter's 20-block startup wait through the Quadrature Multipath Monitor output (`-X`), where the ideal output is known to be zero, so the absolute residual level is a quality figure rather than a difference from a baseline decode. **No code change.** A 20-block wait gives a lower whole-file quadrature residual than a 50-block wait in all 21 (recording x stage-count) cells, by 0.08 to 13.80 dB. The mechanism is the pilot-lock mute window: QMM output is digital zero until the PLL declares lock at a fixed 0.2 s, and a 20-block wait engages the filter at 0.107 s, inside that window, so the engagement transient decays before it can be emitted; a 50-block wait engages at 0.267 s and emits a burst 19 to 40 dB above the noise floor. The worst wait is 37 blocks, which lands engagement on the lock instant itself. The effect is confined to the first second, and it is device-dependent, since the wait is counted in blocks while the mute window is fixed in time. Reference: doc/MULTIPATH_QMM_20260813.md.
* dev 20260812: Changed `FmDecoder::m_wait_multipath_blocks`, the number of IF blocks the multipath filter is bypassed for at startup, from 100 to 20. The wait exists because engaging the filter before the IF AGC has ramped up is catastrophic: at `-E 100` with no wait at all, the decoded audio is uncorrelated with the correct output on some recordings and the pilot PLL rails against its +-30 Hz limiter. A 20-block wait removes all of that (every metric sits at the 100-block baseline across all seven `test-files/` recordings at `-E 18`, `-E 36`, and `-E 100`) while engaging the filter 4.3x sooner, inside the PLL's own acquisition, where it also costs less settling jitter. The onset of the failure is between 5 and 10 blocks, so 20 keeps a 4x margin. Reference: doc/MULTIPATH_WAITING_20260812.md.
* dev 20260725: Added tools to measure the sample-clock frequency offset of macOS audio interfaces, for both the DAC (output) and the ADC (input) side, at 44.1, 48 and 96 kHz. No airspy-fmradion code is affected; these are measurement tools for calibrating the interfaces the latency work depends on. Reference: doc/OFFSET_MEASUREMENT_20260725.md.
  * doc/clock_offset_measure.py drives the sweep and is the tool to run (`--list-devices` lists PortAudio indices, the same numbering as `-P`); doc/clock_offset_analyze.py holds the estimators and re-analyzes saved captures with no hardware present; doc/coreaudio_rate.py enumerates CoreAudio devices and gets/sets their nominal sample rate.
  * Three estimators per rate: the DAC and the ADC rate against the host clock from PortAudio's per-callback timestamps, plus the DAC/ADC ratio from the recorded tone's phase slope, which never reads the host clock. Three measurements of two unknowns leaves a spare degree of freedom for a consistency check.
  * **PortAudio and CoreAudio resample silently.** PortAudio opens a stream at any rate a device claims to accept, and macOS inserts an `AudioConverter` when that is not the device's nominal rate, so the fitted offset then describes the resampler rather than the clock. Neither `check_input_settings()` nor the opened stream's `samplerate` attribute detects it: both report 88200 Hz on a Roland Rubix24 that has no 88.2 kHz mode at all. The tools read and set the nominal rate through CoreAudio directly, and restore it afterwards. The difference is worth 10 ppm (-192.3 ppm resampled against -179.1 ppm switched).
  * Measured on a Mac mini 2023: the FiiO K7 DAC is -7.2 ppm at 44.1 kHz and about -12.1 ppm at 48 and 96 kHz; the Rubix24 ADC is -190.3 ppm at 44.1 kHz and about -179.0 ppm at 48 and 96 kHz. **Both interfaces are rate-dependent, so a calibration taken at one rate does not transfer to another.** Runs reproduce to 0.11 ppm, and thermal drift moves every figure coherently by a few tenths of a ppm over an hour.
  * This corrects the -7.33 ppm recorded for the K7's 48 kHz DAC in doc/LATENCY_MEASUREMENT_20260725.md section 3, which was taken with the K7 left at 44.1 kHz nominal and therefore resampled; the true figure is about -12.1 ppm. That document's Rubix24 calibration (-189.54 ppm) was unaffected, because 44.1 kHz was that device's nominal rate, and reproduces here to under 1 ppm.
  * doc/loopback_clock_cal.py now takes PortAudio device indices instead of device names, gains `--list-devices`, validates the device pair, and warns when a device is not at the rate it is about to request. It keeps its marker chirps and the analog path delay they measure, which the new tools drop to keep the tone clean. With the rates actually set that delay is 1.095 ms rather than the 1.316 ms recorded earlier, the difference being the `AudioConverter`'s own latency.
* 20260725-0: Major refactoring, plus the first end-to-end latency measurements. Three changes alter on-air behavior: the multipath filter adaptation rate above `-E 36`, the pilot PLL retune, and the shorter stereo lock time. The changes include:
  * VOLK dot products are now used for the FIR low-pass filters
  * Revised the FM multipath filter: 1.6x faster, NLMS adaptation rate scaled with the filter order, hardened divergence handling, and new guidance that `-E` must be sized to the echo delay spread
  * Redesigned the FM pilot signal PLL parameters (damping zeta ~0.57 -> 0.71) and shortened the stereo lock decision from 0.5 to 0.2 second
  * Removed fast_atan2f() of GNU Radio and use std::atan2() instead
  * Added accurate latency measurement data for macOS with PortAudio
* dev-lpf-volk 20260725: Rewrote the FIR low-pass filters `LowPassFilterFirIQ` and `LowPassFilterFirAudio` (`sfmbase/Filter.cpp`) to compute each output as a single VOLK dot product. Decoded audio matches the previous code to ~134 dB signal-to-difference (the float32 re-association floor); whole-pipeline user CPU dropped about 8 percent. Reference: doc/LPF_VOLK_20260725.md.
  * `process()` builds one contiguous `[state | input]` history buffer per block and emits each output with one dot product over all `order + 1` taps: `volk_32fc_32f_dot_prod_32fc` for the IQ path (complex samples, real taps), `volk_32f_x2_dot_prod_32f` for the audio path. Coefficients are stored reversed once at construction so the dot product is a true convolution.
  * Removed the hand-rolled warm-up region, the linear-phase symmetry fold, and the `n < order` / `n >= order` state-update branch, which collapses to one `std::copy`; net -11 lines.
  * Fixed a latent warm-up bug: the old warm-up loops summed taps `j = 1 .. order` and dropped the `coeff[0]` tap on the first `order` outputs of every block. It was nearly harmless because every shipped coefficient table is a tapered windowed sinc with an edge tap <= -67 dB (exactly 0 for the 3-tap IF filter of the default and wide FM presets).
* dev-multipath-exp 20260724: Reviewed, measured, and revised the FM multipath filter (`MultipathFilter`, CMA/Godard blind equalizer), and added the first ground-truth harness for it (doc/make_two_ray_channel.py synthesizes a static or fading two-ray channel, doc/eval_two_ray_snr.py scores a decode against the clean decode). Reference: doc/MULTIPATH_FILTER_DESIGN_20260724.md (section 0 lists the diff, section 17 the ground-truth results).
  * Removed six of the eleven O(N) passes per four input samples: the delay line is now a ring buffer holding each sample twice, so the newest N samples stay contiguous for VOLK without the per-sample `m_state.erase(m_state.begin())` shift, and the NLMS power sum is maintained incrementally instead of being recomputed into a heap-allocated scratch buffer on every update (exactness restored every 65536 updates). Measured 1.6x faster for `-E36` through `-E200`, with decoded audio matching to -104 dB.
  * Scaled the NLMS `alpha` with the filter order, clamped at 0.5, so the per-tap adaptation rate `mu = alpha / sum(|state|^2)` stays at its `-E36` value instead of falling as 1/N when `-E` is raised. `-E36` is unchanged by construction; worth +6.1 dB of post-discriminator SNR at `-E100`. **This is the only change that alters on-air behavior.**
  * Hardened divergence handling and cleaned up the interface: `FmDecoder` now clears the delay line as well as the coefficients on a divergence reset (the offending non-finite sample used to stay in the delay line and cause a burst of resets), and `process()` bounds the output and error magnitude at 10 instead of only rejecting non-finite values, written as "not within the limit" so NaN still trips it. Removed the unreachable `get_reference_level()`, made the coefficient/error accessors `const`, and added `-E` sizing advice to the help text: **the stage count must be sized to the echo delay spread; more stages is not safer** (`-E200` measures 6.9 dB *worse* than the filter off on a 3 microsecond echo), and the filter is a net loss on shallow or fading channels, which is the mechanism behind the long-standing "turn off if reception becomes unstable" caution.
* dev-pll-fix 20260723: Shortened the `PilotPhaseLock` lock-decision time from 0.5 second to 0.2 second, and changed its private counter members from `int` to `unsigned int` for clarity.
* dev-std-atan2-pilot 20260723: Replaced the `fast_atan2f()` float table-lookup phase detector in `PilotPhaseLock` with the standard double `std::atan2()`. Both phasor inputs are already double, so this drops a redundant narrowing and yields a correctly-rounded phase error; per-call speed is platform dependent (faster on arm64/macOS, ~2x slower on x86_64/glibc) but a negligible fraction of one core, and the decoded output is unchanged. References: doc/CORE_MATH_ATAN2F_20260722.md, doc/STD_ATAN2_X86_64_20260722.md. (This branch also carries the dev-pll-zeta-redesign 20260723 retune below.)
  * Removed the now-unused `fast_atan2f()` (GNU Radio 257-entry atan table plus linear interpolation, ~152 lines) from `include/Utility.h`; include swap `Utility.h` -> `<algorithm>`/`<cmath>`.
  * Removed the two unused second-stage phasor biquads `m_biquad_phasor_i2`/`_q2` from the `PilotPhaseLock` header.
* dev-pll-zeta-redesign 20260723: Retuned the FM stereo pilot PLL (`PilotPhaseLock`) so its dominant closed-loop pole pair is damped at zeta = 0.71 (was ~0.57, mildly under-damped), inside the conventional 0.70-0.73 band, with the loop natural frequency (fn = 22.3 Hz) and the loop structure unchanged. References: doc/PLL_REDESIGN_20260723.md and the analyses doc/PLL_ANALYSIS_20260722.md, doc/PLL_ANALYSIS_2_20260723.md, doc/PLL_ANALYSIS_3_20260724.md; two further experiments were measured and reverted, see doc/PLL_EXPERIMENT_20260724.md and doc/PLL_EXPERIMENT_2_20260724.md.
  * Widened the in-loop phasor biquad LPF (all-pole, real corners ~34/160 -> ~40/188 Hz).
  * Rescaled the FIR PI gains by x0.889 to hold fn constant.
  * Verified against an exact 5-state linear loop model (zeta = 0.7101, fn = 22.34 Hz, stable) and on test-files/piano_iqtest.wav: steady-state tracking, jitter, and pilot level unchanged (19000.012 Hz, std 0.045 Hz), acquisition first swing shrinks from -2.66 to -1.52 Hz, decoded audio identical to -90 dBFS.
* 20260716-0:
  * Changed the copyright year of the source code.
  * Changed the audio-path sample type `Sample` in SoftFM.h from `double` to `float`, halving audio buffer memory bandwidth and reducing decode CPU time by about 16 percent. The `PilotPhaseLock` recursive state and loop computation are kept in explicit `double` (float rounding there becomes 38 kHz subcarrier phase noise); all other recursive IIR filters already keep hardcoded `double` state independent of `Sample`. Audio output boundaries were adapted accordingly (`sf_write_float`, float VOLK kernels, float-to-double conversion for the double-only r8brain resampler). Measured against the double pipeline with a 20-second off-the-air FM stereo broadcast recording: output difference is -140 dBFS RMS (the float32 file quantization floor), audible-band power identical; see doc/FLOAT_OUTPUT_20260716.md for the full evaluation.
* dev-portaudio-latency-option 20260715: Added the new `-L`/`--portaudio-latency` option to set the PortAudio output suggested latency in milliseconds (valid range: 1 to 40, default: floored at 40 milliseconds). When given, the value is passed verbatim to PortAudio as `suggestedLatency`, bypassing the 40-millisecond minimum-latency floor. `-L` is ignored unless PortAudio output (`-P`) is used.
* dev-resampler-lowlatency 20260714: Made the following changes for output latency reduction:
  * IfResampler and AudioResampler now pass explicit r8brain design parameters (`ReqTransBand`/`ReqAtten`) chosen for the actual FM/AM broadcast signal requirements, instead of the library defaults tuned for mastering-grade conversion. Measured steady-state resampler latency: FM 40.6 -> 2.9 ms; AM/CW/NBFM IF resampling 49.6 -> 6.0 ms. Output timeline and decoded audio content are unchanged.
  * On macOS, PortAudioOutput temporarily requested `defaultLowOutputLatency` with a 25 ms minimum (previously `defaultHighOutputLatency` with a 40 ms minimum). Measured PortAudio-granted output latency on USB DAC FiiO K7: 210.7 -> 110.3 ms, entirely attributable to the smaller latency request; CoreAudio grants roughly 5x the requested latency on this device, so the old 40 ms request was the dominant term of the previously observed ~200 ms latency. This macOS-specific code path was removed on 20260715 and superseded by the portable `-L`/`--portaudio-latency` option (see the dev-portaudio-latency-option entry above); without `-L`, the default request is again floored at 40 ms on all platforms.
  * Net measured steady-state latency reduction at the time of this branch: ~138 ms for FM, ~144 ms for AM/CW/NBFM. Of this, the resampler change alone accounts for ~38 ms (FM) / ~44 ms (AM/CW/NBFM); the remaining ~100 ms came from the since-removed macOS latency request and is now obtainable on any platform with `-L 25` or lower.
  * Removed the ineffective `r8b` CMake library target and its `R8B_*` compile definitions: they never propagated to the sfmbase sources, the pffft object was never linked into the executable, and main.cpp saw differently configured r8brain headers than sfmbase (an ODR hazard). r8brain-free-src is now used header-only. No DSP behavior change (verified bit-identical decode).
  * Added measured latency analyses: doc/LATENCY_PLAN_20260713.md (FM, including executable-level measurements and an executive summary), doc/AM_LATENCY_PLAN_20260714.md, doc/CW_LATENCY_PLAN_20260714.md, and doc/NBFM_LATENCY_PLAN_20260714.md.
* 20260713-0: Made the following changes:
  * RtlSdrSource now streams with `rtlsdr_read_async()` instead of the blocking `rtlsdr_read_sync()` loop. This gives ~15 USB buffers of in-flight tolerance against scheduling jitter (previously fatal "short read, samples lost"), and adds proper cleanup on SIGINT/SIGQUIT/SIGTERM. CPU usage and throughput are unchanged. See doc/RTL_READ_ASYNC_20260713.md for details.
  * Fixed vulnerabilities W1-W7 and X1-X8; see doc/FIXES_CLAUDE_20260610.md for the summary.
  * DataBuffer prints the queue overflow warning on every dropped block.
  * Updated the comment style to C++ single-line comments. See doc/COMMENT_STYLE_20260711.md for the summary.
  * Now building {fmt} 12.2.0.
* 20260505-0: Massive bugfix and vulnerability workarounds were introduced, under the analysis of Claude Code.
  * See doc/FIXES_CLAUDE_20260502.md and doc/FIXES_CLAUDE_20260504.md for the summary of the fixes. 
  * The `-E` option value range is explicitly limited from 1 to 1024.
* 20260211-0: Made the following changes:
  * {fmt} is now a required repository fetched from CMake. The static library will be automatically built and linked.
  * Updated r8brain-free-src to Version 7.1; CMakefile.txt was updated as well.
  * [Changed CW/USB/LSB FIR filters not to down/up-convert between 48kHz and 12kHz sampling rates, and to use the 2049-tap filters of 48ksamples/sec](https://github.com/jj1bdx/airspy-fmradion/issues/48). This significantly reduced output latency, tolerable for interactive use (such as FT8 reception). The CPU usage increased \~4 times than before, but was still in acceptable range (\~60% of FM `-E 100` setting).
  * File permission mode for the sound file output and the ppsfile is explicitly set to 0600 instead of 0666.
  * Refactored non-owning raw pointers to unique pointers.
* 20250929-0: Made the following changes:
  * Changed PortAudioOutput to use the own callback code instead of the stock blocking stream, for shorter output latency. See 20230923 in this changelog.
  * PortAudio minimum latency is no longer explicitly set, and is now set to defaultHighOutputLatency. Note: this behavior can be changed by setting compilation flag `PA_LOW_LATENCY` to defaultLowOutputLatency. Practically in many cases the low output latency setting works fine, but is not the default value, for safety.
  * CMake minimum version is now 3.25.
* 20250714-0: no major functionality changes from 20241208-0.
* 20241208-0: [Use {fmt} as the output library.](https://github.com/jj1bdx/airspy-fmradion/pull/83)
  * {fmt} 11.0.2 or later is required.
* 20240424-0: Made the following changes:
  * [Add libairspyhf latest version document.](https://github.com/jj1bdx/airspy-fmradion/pull/80)
    * Airspy HF+ Firmware R3.0.7 and R4.0.8 both work OK on libairspyhf 1.6.8.
    * For the Firmware R4.0.8, use libairspy 1.8 to have full compatibility.
  * [Use shared libraries for airspy, airspyhf, and rtl-sdr.](https://github.com/jj1bdx/airspy-fmradion/pull/79)
  * Tested `airspy_set_packing()` for Airspy R2, but this increased CPU usage on Apple Silicon M2 Pro, so the change was not incorporated.
* 20240316-0: Made the following changes:
  * Raspberry Pi 4 with Raspberry Pi OS 64bit lite is now officially tested.
  * *Note well: Raspberry Pi OS 32bit is not supported*.
  * [`-A` AFC option is removed.](https://github.com/jj1bdx/airspy-fmradion/pull/70)
  * [Change VOLK version display format.](https://github.com/jj1bdx/airspy-fmradion/pull/71)
  * [Documentation update](https://github.com/jj1bdx/airspy-fmradion/pull/72):
    * Reduce text length of README.md.
    * Old README.md is now located at [`doc/old-README-until-2023.md`](doc/old-README-until-2023.md).
  * [For PortAudio, the minimum output latency is explicitly set to 40 milliseconds.](https://github.com/jj1bdx/airspy-fmradion/pull/73)
  * [Use libsndfile MP3 output capability to generate the MP3 file directly as the audio output, when supported.](https://github.com/jj1bdx/airspy-fmradion/pull/74)
    * libsndfile 1.1 or later is required for the MP3 support.
    * A conditional compilation flag `LIBSNDFILE_MP3_ENABLED`, set by cmake, is introduced.
    * See [`libsndfile.md`](libsndfile.md) for how to installing the latest libsndfile, suggested for Ubuntu 22.04.4 LTS.
    * [See also the related GitHub issue.](https://github.com/jj1bdx/airspy-fmradion/issues/47)
  * Apply [cmake-format](https://github.com/cheshirekow/cmake_format) for `CMakeLists.txt`.
    * Default style: `.cmake-format.py`
* 20240107-0: Made the following changes:
  * For broadcasting FM, show stereo 19kHz pilot signal level when detected.
  * Remove displaying whether FM stereo pilot signal level is stable or unstable.
  * Add Git info into the binary program built, with [cmake-git-version-tracking](https://github.com/andrew-hardin/cmake-git-version-tracking.git) (using jj1bdx's fork).
  * Add compile command database support on CMakeLists.txt.
  * Cleaned up old documents.
  * Fixed the following bugs detected by clang-tidy:
    * [ERR34-C. Detect errors when converting a string to a number](https://wiki.sei.cmu.edu/confluence/display/c/ERR34-C.+Detect+errors+when+converting+a+string+to+a+number)
      * Use `Utility::parse_int()` instead of raw `atoi()`
    * [DCL51-CPP. Do not declare or define a reserved identifier](https://wiki.sei.cmu.edu/confluence/display/cplusplus/DCL51-CPP.+Do+not+declare+or+define+a+reserved+identifier)
      * Remove unused `_FILE_OFFSET_BITS`
  * Fixed the bug of FileSource playback: the code did not terminate after the end of playback.
    * main.cpp: add checking pull_end_reached() in the main loop.
  * Set RtlSdrSource's default_block_length from 65536 to 16384, to prevent popping cracking sound (observed on Mac mini 2023).
  * stat_rate calculation is redesigned by observation of actual SDR units (:i.e., Airspy HF+, Airspy R2, and RTL-SDR).
* 20231227-0: Made the following changes:
  * Split class PilotPhaseLock from FmDecode.
  * Removed submodule readerwriterqueue.
  * Re-introduced DataBuffer from commit <https://github.com/jj1bdx/airspy-fmradion/commit/49faddbae1354bcb7bfcd2b24db458b770273cb5>.
  * PhaseDiscriminator now contains NaN-removal code.
  * Introduced accurate m_pilot_level computation for PilotPhaseLock.
  * Introduced enum PilotState and the state machine for more precisely showing stereo pilot signal detection and the signal levels.
  * Removed buffer option `-b` and `--buffer` finally.
* 20231216-0: Removed recording buffer thread. This will simplify the audio output operation. Also, lowered the output level of AM/CW/USB/LSB/WSPR decoder to prevent audio clipping, and changed the IF AGC constants for longer transition timing.
* 20231215-0: Fix the following known bugs and refactor the code to streamline the functioning:
  * Bug: a hung process during the startup period before valid audio signals are coming out
  * Bug: displaying `-nan` in the output level meter in broadcast FM and NBFM
    * The NaN is presumably generated by volk_32fc_s32f_atan2_32f() in PhaseDiscriminator::process()
    * This NaN issue was presumably the root cause of the multipath filter anomaly first fixed in 20231213-1
  * Enhancement: streamlining processing flow in the main for loop of `main()`
  * Enhancement: removing the initial waiting period for startup; the output is now activated from the block number 1
  * Utility addition: adding `Utility::remove_nans()`, a function to check and substitute NaNs and infinity values in IQSamplesDecodedVector
* 20231213-1: Fixed a NaN issue caused by 0+0j (true zero) output of the multipath filter; the true zero output now causes resetting the filter. This is presumably also one of the reasons that caused the audio disruption issue in 20231212-1 and 20231213-0.
* 20231213-0: Fixed an uninitialized variable `m_save_phase` in PhaseDiscriminator as in [the pull request](https://github.com/jj1bdx/airspy-fmradion/pull/43) by Clayton Smith.
* 20231212-1: FAILED: tried to make API compatible with [VOLK 3.1.0 change for s32fc functions](https://github.com/gnuradio/volk/pull/695), for `volk_32fc_x2_s32fc_multiply_conjugate_add_32fc()`, but this didn't work on Ubuntu 22.04.3.
* 20231212-0: Updated r8-brain-free-src to Version 6.5.
* 20230923: failed changes: low latency setting for buffering-based PortAudio didn't work well. Discarded changes of 20230910-1 to 20230910-4 from the dev branch.
* 20230910-0: Updated r8brain-free-src to Version 6.4.
* 20230528-2: DataBuffer class is reimplemented as a wrapper of `moodycamel::BlockReaderWriterQueue`, which allows efficient blocking operation and removes the requirements of busy waiting by using `moodycamel::BlockReaderWriterQueue::wait_dequeue()`.
* 20230528-1: DataBuffer class is now implemented as a wrapper of `moodycamel::ReaderWriterQueue` class in <https://github.com/cameron314/readerwriterqueue>. All lock-based synchronization functions from DataBuffer class are removed because they are no longer necessary. The repository readerwriterqueue is added as a git submodule. Also, sample length count is removed from the DataBuffer class because of their rare usage.
* 20230528-1: All DataBuffer queue length measurement code in main.cpp are bundled under a compilation flag `DATABUFFER_QUEUE_MONITOR`, which is not necessary for the production code. The actual maximum queue length measured in Mac mini 2018 executions are less than 10, even when the output glitch occurs due to a higher-priority process invocation, such as a web browser. The new DataBuffer class sets the default allocated queue length to 128.
* 20230526-0: Explicitly skip IF Resampler in class FmDecoder to reduce CPU usage for typical settings (i.e., IF sample rate is set to 384 ksamples/sec for Airspy HF+).
* 20230430-0: Forcefully set the coefficient of the reference point of FM multipath filter to 1 + 0j (unity). This may change how the filter behaves. Field testing since 20230214-test shows no notable anomalies.
* 20221215-1: Updated r8brain-free-src to Version 6.2.
* 20221215-0: Fixed AF and IF AGC anomaly when the current gain becomes NaN/Inf. Set workaround by adding a small value (1e-9) for log10() calculation generating the output value.
* 20220911-0: Refactored status message calculation, tested with libvolk 2.5.2.
* 20220903-0: Refactored include/DataBuffer.h for streamlining handling locks and mutexes, using C++17 std::scoped\_lock.
* 20220819-1: Restricted RTL-SDR sampling rate to [900001, 3200000] [Hz]. Also the default IF sample rate of RTL-SDR is set to 1152000Hz. AudioResampler and IfResampler maximum input length check is implemented.
* 20220819-0: /4 downsampling above 3.1MHz/3100kHz in 20210702-0 has been removed. The new IF resampler based on r8brain-free-src works well without preresampling.
* 20220818-1: Added r8brain-free-src options for gaining performance.
* 20220818-0: Implemented r8brain-free-src also for IfResampler. libsamplerate is removed. [r8brain-free-src](https://github.com/avaneev/r8brain-free-src) is used instead of libsoxr. r8brain-free-src is a sample rate converter designed by Aleksey Vaneev of Voxengo.
* 20220817-1: Introduced r8brain-free-src for AudioResampler.
* 20220817-0: Introduced libsamplerate aka Secret Rabbit Code for IfResampler.
* 20220810-1: IF AGC max gain for FM is raised to 10^5, AM/DSB/USB/LSB/WSPR/CW is raised to 10^6.
* 20220810-0: AGC algorithms are refactored.
* 20220809-0: Source code comments and documentation changes only.
* 20220808-3: AF AGC is replaced by the Tisserand-Berviller AGC algorithm. This is still experimental and more evaluation is needed. Output level of the AM (including USB/LSB/DSB/CW/WSPR) modes may increase by 2dB to 3dB, due to the algorithm change.
* 20220808-1: commit 40e342b2cf0e6710800c578272caf515a8b83add: IF AGC distortion rate reduced to improve multipath filter result.
* 20220808-0: IF AGC is replaced by the Tisserand-Berviller AGC algorithm. This is still experimental and more evaluation is needed.
* 20220412-0: Re-enabled experimental FM AFC code after the continuous-phase frequency shifting was implemented in the commit 37742981c34e53eb8083af07c0bc518491dc18ee.
* 20220313-1: Removed experimental FM AFC code due to periodical noise generation. `-A` option is removed as well.
* 20220313-0: Moved FineTuner object into independent files. Added experimental 10Hz-step IF AFC for FM broadcast (use `-A` option to enable). Simplified INSTALL-latest-libvolk.md.
* 20220221-0: Shortened polling periods for Airspy R2/Mini and Airspy HF+ from 1 second to 100 milliseconds. Also reduced AGC output levels for CW and WSPR to prevent output overdrive.
* 20220206-0: Rolled back the workaround of exit(0) in 20220205-1, because this is no longer necessary when a proper fix is done on Airspy HF+ driver.
* 20220205-1: Rolled back Airspy HF+ source driver stop/close semantics. Add exit(0) at the end of program to force-exit the code to avoid causing segfault.
* 20220205-0: Signal handling is now performed on a dedicated thread. SIGQUIT is also captured and will terminate the program gracefully as SIGINT and SIGTERM does. Redundant initialization sequences removed from Airspy HF+ source driver.
* 20220203-0: Explicitly state that pipe is not supported for `-W` and `-G` RIFF/WAV file output options.
* 20211209-0: Support for Apple Silicon M1: Add more default dirctories to CMakeLists.txt, add VOLK 2.5 installation instruction
* 20211101-0: `handle_sigterm()` now uses `psignal()` instead of `strsignal()` for the thread safety of Linux. Also fixed the bug of not saving `errno` in the signal handler. This bug was found by the ThreadSanitizer of macOS clang.
* 20211022-0: minor bugfix of COEFF\_MONITOR coefficient display code.
* Since 20210718-0, receiving block number is uint64\_t, and 12 digits are displayed.
* Since 20210709-0, all file output is controlled under libsndfile. Previous output formats are compatible with the older version of airspy-fmradion.
* Since 20210709-0, WAV file output is RF64 compatible, and automatically degraded to WAV if the output is less than WAV file length limit (4GB), controlled by libsndfile.
* Since 20210709-0, -G option is added for RF64/WAV FLOAT\_LE output.
* Obsoleted: Since 20210702-0, if IF rate is 3.1MHz (3100kHz) or larger, a decimation LPF of +-400kHz width by decimation ratio 4 is inserted after the Fs/4 shifter to reduce the ratio of fractional resampler for increasing the output stability to prevent FM stereo PLL unlocking. This function increases the CPU usage, so for a lower CPU usage use a lower sampling rate.
* Since 20210702-0, halfband filter kernel for Airspy R2/Mini is no longer used.
* FM Pilot PLL threshold level has been lowered from 0.01 to 0.001 since 20210607-0, for preventing unwanted unlocking.
* The 2nd-order LPF of FM Pilot PLL had been applied twice since 20210116-0 to 20210427-0, but rolled back to once (as in original SoftFM) since 20210607-0.
* Since 20210427-0, C++17 is required (instead of previous C++11). Modern compilers of Raspberry Pi OS, Ubuntu, and macOS all do support C++17 extensions.
* FM ppm display shows ppb (0.001ppm) digits since 20210206-0.
* Timestamp file format has been changed since 20201204-0.
* PortAudio is required since Version 20201023-0. Use PortAudio v19. Former ALSA output driver is replaced by more versatile PortAudio driver, which is compatible both for Linux and macOS.
* libvolk is required since v0.8.0. If you don't want to install libvolk, use v0.7.8 instead. Use the latest master branch of libvolk. Configure the `volk_config` file with `volk_profile -b` for the maximum performance. See [INSTALL-latest-libvolk.md](INSTALL-latest-libvolk.md) for the details.
* v0.8.5 and the earlier versions set the compilation flag of `-ffast-math`, which disabled the processing of NaN. This will cause a latch-up bug when the multipath filter coefficients diverge. Removed `-ffast-math` for the stable operation.
* v0.9.0-test1 to v0.9.5 had calculation error due to `volk_32f_expfast_32f()` in `IfAgc::process()` method. Fixed this by replacing to the more accurate calculation code of `volk_32f_exp_32f()`.

## No more semantic versioning

* Current version number scheme: YYYYMMDD-N (N: subnumber, starting from 0, unsigned integer)
* The semantic versioning scheme of airspy-fmradion has utterly failed.

## FYI: libusb-1.0.25 glitch

* Note: This problem has been fixed by the latest implementation of Airspy HF+ driver after [this commit](https://github.com/airspy/airspyhf/commit/3b823ad8fa729358e0729e6c1ca60ac5dfcd656e).
* The author has noticed [libusb-1.0.25 on macOS 12.2 causes segfault when stopping the code with SIGINT or SIGTERM with Airspy HF+ Discovery](https://github.com/jj1bdx/airspy-fmradion/issues/35).
* A proper fix of this is to [fix the Airspy HF+ driver](https://github.com/airspy/airspyhf/pull/31).
* [A similar case of SDR++ with ArchLinux](https://github.com/libusb/libusb/issues/1059#issuecomment-1030638617) is also reported.
* Since Version 20220205-0, a workaround is implemented to prevent data loss for this bug: the main() loop closes the audio output before calling the function which might cause this segmentation fault (SIGSEGV), which is the stopping function of the SDR source driver.
* Airspy R2 and Mini are not affected. Use the latest driver with [this fix](https://github.com/airspy/airspyone_host/commit/41c439f16818d931c4d0f8a620413ea5131c0bd6).
* You can still use 20220205-1 if you need to; there is no functional difference between 20220205-1 and 20220206-0.

[End of CHANGES.md]
