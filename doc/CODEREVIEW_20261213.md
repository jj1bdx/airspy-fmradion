# Code review: vulnerabilities and memory leaks, second pass (2026-12-13)

Branch `dev` at `3f0f008`. The file and line references below are to that commit. The fixes are described in doc/FIXES_CODEREVIEW_20261213.md. `3f0f008` has the same code as `c163de1`, which applied the fixes of the first review (doc/CODEREVIEW_20261212.md, doc/FIXES_CODEREVIEW_20261212.md).

Four cpp-expert reviews ran in parallel:

1. **SpyServer network path and config parsing.** A hostile fake server on 127.0.0.1 under ASan+UBSan (about 45 runs), TSan (7 runs) and `leaks` (11 runs).
2. **SDR device sources, FileSource, `DataBuffer`, threads and shutdown.**
   - Mocks of libairspy and librtlsdr under ASan and TSan.
   - A TSan stress test of `DataBuffer`.
   - About 20 special and malformed input files.
   - A descriptor-leak check over 3000 `configure()` calls.
3. **DSP chain.**
   - About 570 runs of every mode under ASan+UBSan, with float-cast-overflow, float-divide-by-zero and implicit-conversion checks.
   - `leaks` in 11 configurations.
   - A build with `-ftrivial-auto-var-init=pattern`, compared byte for byte with the normal build.
   - A resampler harness and SINAD measurements.
4. **Audio output, command line, build hardening, dependency CVEs and static analysis.**
   - About 110 command lines and an output-path matrix under ASan+UBSan.
   - A 1 MB disk image for the full-disk case.
   - `scan-build`, clang-tidy, and a warning build with `-Wconversion -Wshadow -Wformat=2`.

I also ran live tests against SpyServer "server D" (an Airspy HF+ at 384 kHz), with the user's permission. I checked every finding marked "confirmed" below against the source.

## Summary

- **Memory leaks:** none. `leaks --atExit` reported 0 leaks in every run, including a live session on server D that ended with SIGTERM. Peak resident size does not grow with the run length: about 9 MiB for 1.5 s and 20 s FM files.
- **Data races:** none. TSan was clean on the SpyServer source (fake server and server D), the `DataBuffer` stress test and the device-source mocks.
- **Memory-safety bugs in project code:** one, H1. A `blklen` value that the README allows makes the FM audio resampler overflow its buffer. The default build aborts on an `assert()`; a build with `NDEBUG` (for example `CMAKE_BUILD_TYPE=Release`) corrupts heap memory. This was confirmed live on server D. No other sanitizer report in about 750 runs.
- **Yesterday's fixes:** all work as described, with no regression found. The details are in [Yesterday's fixes](#yesterdays-fixes).
- **Other main problems:**
  - A write error during the run ends the program with exit status 0 (M1).
  - MP3 output to a full disk is truncated silently (M2).
  - A short strong burst leaves the multipath filter distorted for the rest of the run (M3). This predates yesterday's fixes.
  - libsndfile 1.2.2 has open CVEs in its WAV parser (M4).
- **Static analysis:**
  - `scan-build`: no bugs.
  - clang-tidy: 115 warnings, none a defect.
  - The release, ASan and STRIP builds have 0 warnings under `-Wall -Wextra`.
  - The extra-warning build reports about 6300 lines, nearly all implicit float conversions in the `FilterParameters.cpp` coefficient tables, and 0 for `-Wshadow` and `-Wformat=2`.

## High

### H1. The resampler input limits are enforced only by `assert()`; SpyServer `blklen` above 32768 overflows the FM audio resampler

- **Where:**
  - `sfmbase/AudioResampler.cpp:43` and `sfmbase/IfResampler.cpp:43`.
  - The limits: `include/AudioResampler.h:31` (`max_input_length = 32768`) and `include/IfResampler.h:31` (65536).
  - The SpyServer clamp is to 65536 (`include/SpyServerSource.h:183`, `sfmbase/SpyServerSource.cpp:329`).
  - r8brain's own check `R8BASSERT` is `(void) 0` (`r8brain-free-src/r8bconf.h:28`).
- **Status:** confirmed by test on server D, and with a resampler harness.
- **Scenario:**
  1. `-t spyserver -m fm -c host=...,blklen=65536`, at an I/Q rate of 384 kHz.
  2. The IF rate equals the FM demodulator rate, so the IF resampler is skipped. `FmDecoder::process` passes the 65536-sample block to `AudioResampler::process` (`FmDecode.cpp:179`, `:186`).
  3. The default build (no `NDEBUG`) aborts with `Assertion failed: (input_size <= max_input_length), function process, file AudioResampler.cpp, line 43` and exit status 134.
  4. A build with `NDEBUG` (CMake's `Release` and `RelWithDebInfo` types add it) writes past the r8brain buffer. Under ASan it was a SEGV in `r8b::CDSPHBDownsampler::convolve4`. The harness gave heap-buffer-overflow WRITEs for 33000 to 65536 samples in `AudioResampler`, and for 70000 and above in `IfResampler`.
- **Reach:**
  - README line 268 documents `blklen` up to 65536. The default `blklen` (5 to 10 ms of data) is safe, so only a user-chosen value triggers it.
  - By reading: an IF rate below the demodulator rate (for example a 192 kHz SpyServer stream in FM) upsamples in the IF resampler and doubles the block, so a smaller `blklen` also exceeds 32768.
  - FileSource caps at 10 ms and 65536 samples, and RTL-SDR at 65536 samples with a minimum rate that keeps the FM output under 32768. Both are safe.
  - The Airspy and Airspy HF+ transfer sizes come from the device library and were not checked.
- **Fix:** make both `process()` functions split their input into chunks of at most `max_input_length` and append the outputs. Replace the `assert()` with a run-time check either way. A smaller change is to limit SpyServer `blklen` so the block reaching each resampler stays under its limit.

## Medium

### M1. A write error during the run ends with exit status 0

- **Where:** `main.cpp:1384-1388` prints `audio_output->error()`, which clears the message, and breaks. `main.cpp:1517-1552` computes the exit status from the close error and the source error only.
- **Status:** confirmed by test (two reviews) and by reading.
- **Scenario:**
  - `-R`, `-F`, `-W` and `-G` on a 1 MB disk image that fills up print `ERROR: AudioOutput: write failed (... No space left on device)` and exit 0.
  - `-m am -C out.mp3` with huge input samples (see L14) prints `write failed (No Error.)` and exits 0.
  - Scripts take the run as a success. Yesterday's L6 fix covered only a failed `sf_close()`.
- **Fix:** set an `output_failed` flag in the `!written` branch and include it in the exit status. Update the comment at `main.cpp:1514-1516`.

### M2. MP3 output (`-C`) to a full disk is truncated with no error

- **Where:** `sfmbase/AudioOutput.cpp:200` (`sf_write_float`) and `:173` (`sf_close`). The behavior is inside libsndfile's MPEG encoder.
- **Status:** confirmed by test. With about 200 KB free, the expected 256272 bytes became 65536 bytes, with no error and exit status 0.
- **Fix:** after `sf_close()`, compare the file size with the bytes the encoder reported, or `fsync()` and check, or document the limitation. A full fix belongs in libsndfile.

### M3. A short strong burst leaves the multipath filter (`-E`) distorted for the rest of the run

- **Where:** `sfmbase/MultipathFilter.cpp:149-196` (`update_coeff`) and `sfmbase/FmDecode.cpp:110-128`. The 20-block bypass (`FmDecode.cpp:35`) runs only at startup.
- **Status:** confirmed by test. It also happens in a build of `af4e71c`, so it is not caused by yesterday's changes. It affects audio quality and has no memory impact.
- **Scenario:**
  1. A clean FM carrier rises by 40 dB for 8 ms, or by 120 dB for 30 samples.
  2. The IF AGC needs 0.1 to 0.4 s to recover. During that time the filter adapts with `error = 1 - |y|^2` near 1, and its coefficients move to a wrong solution.
  3. The divergence reset never fires, because the filter does not diverge.
  4. SINAD 2 s after the burst fell from 107 dB to about 11 dB with `-E 36`, and to between -2 and 11 dB with `-E 100`. It stayed there for the 6 s measured.
- **Fix:**
  - Skip adaptation while the window power per tap is outside a band such as 0.1 to 10.
  - After a reset, re-arm the startup bypass until the window power is near 1.
  - An experiment with the first part alone restored 45 to 63 dB for the short bursts, but not for the 3000-sample bursts at `-E 36`. The fix needs both parts and a test.

### M4. libsndfile 1.2.2 has open CVEs in its WAV parser, which `filename=` reaches

- **Where:** `sfmbase/FileSource.cpp`, through `sf_open_fd()` and `sf_read_float()`. Homebrew libsndfile 1.2.2_1 is installed.
- **Status:** the CVE ids are confirmed by a web search (Debian, Red Hat and AWS trackers). Whether Homebrew's 1.2.2_1 carries patches was not checked.
- **The CVEs that apply to WAV input**, the only container the header gate lets through:
  - CVE-2026-109828: a use-after-free in `wavlike_subchunk_parse`.
  - CVE-2026-88386: a misaligned access in the WAV fmt chunk parser.
  - CVE-2026-37555: an integer overflow in the IMA-ADPCM decoder, an incomplete fix of CVE-2022-33065. It may be reached through the header parse before the sub-format check in FileSource rejects IMA ADPCM. Not tested in this review. After the fixes, crafted files showed that the IMA ADPCM setup was still reachable past the new format tag check; see "Follow-up: stricter WAV header check" in doc/FIXES_CODEREVIEW_20261213.md.
- **The CVEs that the gate removes:** CVE-2026-88372 (MAT4), CVE-2025-52194 (IRCAM), and the AIFF, AU and Ogg parsers.
- **The CVEs in MP3 encoding:** CVE-2024-50613 (a reachable assertion in `mpeg_l3_encode.c`) and CVE-2025-56226 (a memory leak at MP3 encoder initialization) apply to `-C`, as denial of service at most.
- **Effect:** unchanged from yesterday's M4. Input files must be trusted, as the README now says.
- **Fix:** update libsndfile when a fixed release is out. Until then, the README note is the mitigation.

## Low

| ID | Area | Finding | Where | Status | Fix |
|---|---|---|---|---|---|
| L1 | Startup | If the source thread fails right after `start()`, `main` prints `ERROR: source: ` with no text and calls `exit(1)` while the source thread is still joinable. `error()` holds the thread message only after `stop()` has run `collect_thread_error()`. With `--realtime` this happens reliably. | `main.cpp:1072-1075` | confirmed by mock test | Call `up_srcsdr->stop()` before `error()` in that branch. |
| L2 | RTL-SDR | Unplugging the dongle ends the run with exit status 0 and no message. `run()` records a failure only when `rtlsdr_read_async()` returns a negative value. The Airspy sources report this case since fix H1. | `sfmbase/RtlSdrSource.cpp:389-394` | plausible (it depends on librtlsdr returning 0); the project-code reaction was confirmed by a mock | Add a stop-request flag set by `stop()`, and fail when `read_async` returns without one. |
| L3 | FileSource | The destructor does not call `stop()`, and `stop()` relies on the caller's `stop_flag` to end the thread. A future early return after `start()` would destroy a joinable `std::thread` (`std::terminate`). This is latent: `main` always sets `stop_flag` first. | `sfmbase/FileSource.cpp:78-86`, `:459-467` | confirmed by reading | Add `m_stop_request`, and call `stop()` in the destructor. |
| L4 | FileSource | A WAV file with any channel count is accepted and read as I/Q pairs. A mono file plays as noise at half speed; a 6-channel file runs too. No memory error. | `sfmbase/FileSource.cpp:244-300` | confirmed by test | Require `channels == 2` for WAV input and document it. |
| L5 | Shutdown | A second Ctrl-C during the normal shutdown window (up to about 200 ms) calls `_exit()` and skips `output_close()`. A WAV file stays readable; the MP3 encoder tail and the last raw block are lost. | `main.cpp:384-392` | confirmed by reading and test | Honor the second signal only after a grace period, for example 2 s. |
| L6 | Output | A failed configuration leaves an existing output file truncated to 0 bytes, because the output is opened with `O_TRUNC` before `configure()`. `-R existing.raw -c filename=/nonexistent` exits 1 with `existing.raw` emptied. | `sfmbase/AudioOutput.cpp:73`, `main.cpp:866-959` | confirmed by test | Open the output after the source is configured. |
| L7 | Process | SIGPIPE ends the process with status 141 and no message (`-R - \| head -c 1000`). A closed stderr (`2>&-`) makes `fmt::println(stderr)` throw, and nothing catches it (status 134). A `-T` write error mid-run would throw the same way (by reading). `std::thread` construction failure in `start()` (`AirspySource.cpp:438`, `AirspyHFSource.cpp:376`, `RtlSdrSource.cpp:330`, `FileSource.cpp:451`) would also abort. | `main.cpp:501` and others | confirmed by test (SIGPIPE, stderr) | Ignore SIGPIPE so `write()` returns EPIPE, and wrap `main` in `try`/`catch` that stops the source and returns 1. |
| L8 | CLI | `getopt_long` accepts abbreviated long options, so `--pl 0` means `--play 0` and silently overrides an earlier `-R` or `-W`. | `main.cpp:593-618` | confirmed by test | Document it, or check that `argv` holds the full option name. |
| L9 | SpyServer | A server that sends one message slowly (1.5 s per byte with `timeout=2000`) defeats both the idle timeout and the I/Q deadline, so the client hangs with no error. SIGTERM still ends it within about 1 s. | `sfmbase/SpyServerSource.cpp`, receive loop | confirmed by test | Read each message with the existing `read_exact` deadline overload. |
| L10 | SpyServer | A hostile server can flood stderr even with `-q`: about 80 MB in 6 s from a CLIENT_SYNC flood through `print_line()`, and about 47000 "queue overflow" lines in 10 s from an I/Q flood that alternates overflow episodes (`include/DataBuffer.h:114`). A steady stall prints one line (confirmed on server D). | `sfmbase/SpyServerSource.cpp`, `include/DataBuffer.h:114` | confirmed by test | Rate-limit both messages. |
| L11 | SpyServer | The first SIGTERM does not interrupt connect or the handshake, which can wait up to `timeout` (at most 600 s). Only a second signal ends it. | `sfmbase/TcpClient.cpp`, `sfmbase/SpyServerSource.cpp` | confirmed by test | Pass a cancel flag to `wait_connect` and `read_by_deadline`. |
| L12 | DSP | After one NaN sample, the IF level on the status line and in the `-T` file stays NaN (or Inf) for the rest of the run. Decoding is not affected. | `main.cpp:1342`, `include/Utility.h:95-109` | confirmed by test | Update `if_level` only when `if_rms` is finite. |
| L13 | DSP | Finite but huge samples (below about 1.8e19) still pass the IF AGC. A 3000-sample burst of 3e38 gave AM output samples up to 4e17. One sample of 1e18 muted AM for about 1 s. FM stayed clean. | `sfmbase/IfSimpleAgc.cpp:62-73` | confirmed by test | Treat a power after gain above about 1e14 like the overflow case (output 0, attack). |
| L14 | Output | libsndfile's MP3 encoder fails `sf_write_float` on one sample of magnitude 1e4 or more, NaN or Inf. Real audio cannot reach that; input like L13 can. The run then stops with exit status 0 (M1). | `sfmbase/AudioOutput.cpp`, MP3 mode | confirmed by a libsndfile test program | Clamp to [-1, 1] in MP3 mode. |
| L15 | Build | The build lacks some hardening flags: explicit `-fstack-protector-strong`, `CMAKE_POSITION_INDEPENDENT_CODE`, `-Wl,-z,relro,-z,now` on Linux, and `-D_GLIBCXX_ASSERTIONS` or `_LIBCPP_HARDENING_MODE`. `EXTRA_FLAGS` comes last and can override the others. The macOS release binary is PIE and has the stack protector by default. | `CMakeLists.txt:222-263` | confirmed by reading | Add the flags, at least for Linux, and test on GCC. |

## Informational

- **FileSource:**
  - `open()` of the user's path runs before the `S_ISREG` check, without `O_NOCTTY` or `O_CLOEXEC` (`FileSource.cpp:213`). Add both.
  - Truncating, overwriting or deleting the input during a run looks like a normal end, with exit status 0. A warning when fewer frames than `m_sfinfo.frames` were read would help.
  - The signature check and `sf_open_fd` use the same descriptor, so no file swap is possible. The `O_NONBLOCK` flag has no effect on regular-file reads.
- **Device callbacks:**
  - They trust `sample_count` and `len` from the library (`AirspySource.cpp:535`, `AirspyHFSource.cpp:471`, `RtlSdrSource.cpp:431-435`). A negative count throws `std::length_error`, which the new `try`/`catch` records. A bound check costs nothing.
  - `RtlSdrSource.cpp:54` applies `strerror()` to a libusb error code, so the message text can be wrong.
- **PortAudio** (by reading):
  - `add_paerror` can print a stale message ending in "Success" (`AudioOutput.cpp:247`, `:253`).
  - `Pa_Terminate()` runs even after a failed `Pa_Initialize()`, which is harmless.
  - `Pa_WriteStream` has no timeout, so only the second signal escapes a stalled device.
- **Output paths:**
  - `-R fifo` with no reader blocks in `open(2)` until a second signal.
  - Output files follow symlinks.
  - `-R f -T f` opens the same file twice.
  - A directory, `/`, a read-only file, a missing directory, `-R ""` and a closed stdout give clear errors with status 1.
- **Option parsing:**
  - `strtod` accepts hex floats and the `k`, `M` and `G` suffixes for `-l`, `-r` and `-L`.
  - `-l 1e300` makes the squelch never close.
  - `-d abc` lists the devices.
  - `-E`, `-X` and `-U` are silently ignored outside FM.
  - An unknown `-c` key is echoed with control characters unfiltered.
- **SpyServer:**
  - An empty I/Q message causes an "about 0 Hz" rate warning.
  - A server-chosen sequence number can inflate the dropped-sample statistic.
  - A stale `last_error` can appear in a close message.
  - `stop()` can wait longer than 100 ms on `m_write_mutex`.
  - A 1 GHz sample rate is accepted.
  - `Source` members `m_buf`, `m_stop_flag` and `m_confFreq` have no default initializer.
  - SpyServerSource keeps its own thread-error state, separate from the base class.
- **DSP:**
  - `AudioResampler::process` and `rms_level_sample` allocate a vector per block. This is not growth.
  - `MovingAverage` keeps a running float sum.
  - Unused members: `HighPassFilterIir::m_iirfilter`, `FmDecoder::m_buf_baseband_raw`, and three `AmDecoder` buffers.
  - `FmDecode.cpp:233` and `:262` check equal vector sizes only with `assert()`. They are equal today.
- **r8brain-free-src 7.7:** clang-analyzer reports `NewDeleteLeaks` at `r8bbase.h:356` and uninitialized fields at `CDSPFIRFilter.h:230`. `leaks` and ASan did not reproduce them.
- **What the binary embeds:**
  - Gone: the author name, the email and the commit message.
  - Still present: the SHA, the branch and the commit date with its timezone offset.
  - The default build has 3 absolute paths into the `fmt` submodule; `-DSTRIP_BUILD_PATHS=ON` removes them.

## Yesterday's fixes

| Fix | Verified by |
|---|---|
| H1, `push_end()` in the Airspy `run()` functions | Mock libairspy under ASan and TSan. Device loss gives the end marker and "Airspy: the device stopped streaming". A start failure gives "Airspy: cannot start Rx". 60 TSan iterations were clean. |
| M1, `pull(stop)` slices, second signal, FIFO input, I/Q deadline | `DataBuffer` test: return within 100 ms of a stop. A FIFO input is rejected at once. On server D, a stalled output FIFO with two SIGTERMs gave exit 143. A healthy live stream never tripped the I/Q deadline. PONG-only, empty-I/Q and stalled fake streams fail after `timeout`. |
| M2, integer clipping | `-m dsb -R` gave samples at 32767 and -32768 with none wrapped. |
| M3, NaN and Inf | All 8 modes with NaN, Inf and 3e38 bursts: no NaN or Inf in any output, and recovery after the burst. One NaN costs 10.7 ms of AM audio instead of the rest of the run. |
| M4, input-file checks | About 20 special files and malformed WAV files are rejected in under 1 s with a message. The descriptor count is stable over 3000 `configure()` calls. |
| M5, lifetimes | By reading and with the mock: destroying a streaming source joins and closes cleanly. FileSource still has the latent form (L3). |
| M6, personal data in the binary | `strings` on a scratch build: none. |
| L1, byte cap | 2000 blocks of 512 KiB are capped at 256 blocks, and the byte counter does not drift. A 1 MiB-message flood held about 420 MB RSS under ASan. On server D, a stalled output held about 25 MB. |
| L2 to L5, RTL-SDR cancel retry, stop order, thread error, `try`/`catch` in callbacks | Mocks: `stop()` right after `start()` returned in 11 to 62 ms over 48 runs. A bad `sample_count` is recorded and ends the stream. |
| L6 to L8, close errors, parsing | Clean errors for bad paths, rates, block lengths and frequencies. Only close errors set the exit status (M1). |
| L10, `-Wextra` and `_FORTIFY_SOURCE` | Present in all 24 compile commands; 3 `_chk` symbols are linked. |
| CW hang AGC (`6652afb`) | Parameters match the README and CHANGES, and the mode runs clean under ASan and UBSan. |

## Live tests on server D (Airspy HF+, 384 kHz, 100 MHz FM)

| Test | Result |
|---|---|
| Release build, 15 s, `-W`, one SIGTERM | Exit 0, 0 dropped samples, no false I/Q deadline |
| ASan+UBSan build, 15 s | 0 reports, exit 0 |
| TSan build, 15 s | 0 reports, exit 0 |
| `leaks --atExit`, 12 s, SIGTERM | 0 leaks |
| `-R` to a FIFO whose reader never reads, 20 s | RSS steady at about 25 MB and one overflow line. The first SIGTERM did not end the run (main blocked in `write`); the second gave exit 143. |
| `blklen=65536`, default `build/` | `assert()` abort, exit 134 (H1) |
| `blklen=65536`, ASan Release build (`NDEBUG`) | ASan SEGV in `r8b::CDSPHBDownsampler::convolve4` (H1) |

## Inconsistencies between the documentation and the code

1. README.md line 243 says RTL-SDR `blklen` is in bytes with a default of 64k. The `--help` text (`main.cpp:182`) says "audio buffer size in seconds". The code uses samples, with a default of 16384, a cap at 65536 and rounding to a multiple of 4096 (`RtlSdrSource.cpp:247-262`, `RtlSdrSource.h:70`).
2. README.md line 268 allows SpyServer `blklen` up to 65536 without the 32768 limit of the FM audio resampler (H1). doc/CODEREVIEW_20261212.md says all sources respect the resampler limits, which is not true for SpyServer.
3. README.md line 141 and CHANGES.md say the CW AGC holds its gain for 500 ms "after a key-down". The code (`IfSimpleAgc.cpp:88-99`) restarts the hang on any sample with power above 1, including noise peaks.
4. README.md line 251 lists the WAV encodings as FLOAT, S24_LE, S16_LE and U8. The code also accepts `PCM_S8` (`FileSource.cpp:282`). The README does not say a WAV input must have two channels, and the code does not check it (L4).
5. README.md does not say that a second Ctrl-C or SIGTERM ends the program without cleanup (`main.cpp:384-392`). Only doc/FIXES_CODEREVIEW_20261212.md says so.
6. doc/FIXES_CODEREVIEW_20261212.md:
   - It says close failures give exit status 1. Write failures still give 0 (M1), and the comment at `main.cpp:1514-1516` describes the cause.
   - M3 calls the IF AGC the single place where non-finite input is stopped. That holds for non-finite values, not for huge finite ones (L13).
   - L4 does not mention the empty error at `main.cpp:1072` (L1).
   - M5 does not cover FileSource (L3).
7. doc/spyserver-source-design.md:
   - It says the timeout hint appears in `auto` mode. The code shows it only for an explicit `format=float` or `format=int24`.
   - It says SIGINT during connect exits cleanly. The first signal does not interrupt connect or the handshake (L11).
   - Several of its line references are stale, and it does not mention the `DataBuffer` byte cap.
8. `include/Source.h` says to check `thread_failed()`, but SpyServerSource uses its own `m_failed`.
9. README.md does not mention the `k` suffix of SpyServer `freq`, `srate` and `blklen`, or the `k`, `M` and `G` suffixes and hex floats that `-l`, `-r` and `-L` accept. `getopt_long` abbreviations (L8) are undocumented. Of the `-d` values, only `list` is documented, but any non-number lists the devices.
10. README.md and `.claude/skills/build/SKILL.md`:
    - Neither mentions `STRIP_BUILD_PATHS`, `-Wextra` or `-D_FORTIFY_SOURCE=2`.
    - The build skill does not say that sanitizer builds also need `CMAKE_EXE_LINKER_FLAGS`.
11. Comments:
    - `include/AmDecode.h:31` calls `AmDecoder` a "Complete decoder for FM broadcast signal".
    - `sfmbase/FmDecode.cpp:79` converts 288 stages to 750 µs, but with 4 taps per stage that is about 3 ms.
    - `include/AudioResampler.h` and `include/IfResampler.h` call the limit a "maximum input buffer size" without saying it is checked only by `assert()`.
12. doc/THREAD_REVIEW_20261121.md cites line numbers that no longer match, for example `main.cpp:1163-1170`, `AirspySource.cpp:448-456`, `RtlSdrSource.cpp:363-370` and `FileSource.cpp:415-420`.

## Not tested

- Real Airspy, Airspy HF+ and RTL-SDR devices. The mocks model the library behavior as read. The Airspy and Airspy HF+ transfer sizes, relevant to H1, are unknown. AirspyHFSource was reviewed by reading only.
- PortAudio output (`-P`), apart from one accidental 1 s run described below.
- Linux, GCC, x86 VOLK kernels, and the hardening flags on Linux.
- A failing `sf_close()`, a mid-run `-T` write error, IPv6 and multi-address DNS.
- Whether Homebrew's libsndfile 1.2.2_1 carries CVE patches, and a crafted-WAV corpus aimed at the CVEs in M4.
- The full fixes for M3 and H1. Only a scratch experiment was run for M3.
- Runs longer than 20 s (DSP) or 15 s (server D).

## Test notes

- **Accidental `-P` run:** one reviewer's option probe `-R file --pl 0` was taken by `getopt_long` as `--play 0`. PortAudio opened device 0 and played about 1 s of a test file, once. This is how L8 was found. No other run used PortAudio.
- **Files:** scratch builds, harnesses and logs are in the session scratchpad under `rev2/`. They are temporary and are not kept. No repository file was changed by the reviews.
