# Code review: vulnerabilities and memory leaks (2026-12-12)

Branch `dev` at `af4e71c`; the file and line references below are to that commit. The fixes are described in doc/FIXES_CODEREVIEW_20261212.md.

Five cpp-expert reviews ran in parallel. Each area got a read-through plus a dynamic test, except area 3:

1. SpyServer network path. It was tested against a hostile fake server on 127.0.0.1 under ASan, UBSan, TSan and `leaks`.
2. File input, command-line and config parsing. The test inputs were 47 malformed WAV files and about 55 command lines, run under ASan, UBSan and `leaks`.
3. SDR device sources, `DataBuffer`, `RealtimeThread` and the shutdown order. This area was reviewed by reading only, except for a TSan test of `DataBuffer`. No device was opened.
4. DSP chain and audio output. Every mode ran over synthetic and real inputs, about 250 runs under ASan and UBSan, plus a float-cast-overflow build, TSan and `leaks`.
5. Dependency CVEs, build hardening, a grep for risky functions and clang-tidy.

I checked each finding marked "confirmed" or "by reading" below against the source. Findings marked "plausible" depend on library behavior that nobody read in the library source.

## Summary

- **Memory leaks:** none. `leaks --atExit` reported 0 leaks in every run: all demodulator modes with `-W`, `-R` and `-C`, the error paths, FileSource, and the SpyServer harness under flood, stall and stop.
- **Memory-safety bugs in project code:** none. ASan and UBSan, including float-cast-overflow, gave zero reports over about 350 runs. TSan gave zero reports on the SpyServer source, `DataBuffer` and the status printer.
- **Untrusted network input** (SpyServer) is size-checked before every allocation. Fields are read with `load_le32` and `std::bit_cast`, and no type punning was found.
- **Unsafe C functions:** none in the project sources. There is no `strcpy`, `sprintf`, `atoi`, `system`, raw `new`/`delete` or `malloc`/`free`.
- The real problems are:
  - shutdown hangs, where Ctrl-C does not end the process;
  - int16 output that wraps instead of clipping;
  - NaN/Inf input that permanently silences the decoder;
  - input files parsed by libsndfile 1.2.2, which has open CVEs;
  - personal git metadata embedded in the binary.

## High

### H1. The Airspy and Airspy HF+ sources never call `push_end()`, so the main thread can hang forever

- **Where:** `sfmbase/AirspySource.cpp:444-486` and `sfmbase/AirspyHFSource.cpp:382-416`. The consumer side is `main.cpp:1200-1210`.
- **Status:** confirmed by reading.
- **Contrast:** `FileSource.cpp:490`, `RtlSdrSource.cpp:387` and `SpyServerSource.cpp:856` all call `m_buf->push_end()` when their thread ends. The two Airspy `run()` functions do not.
- **Scenario:**
  1. The device is unplugged or stalls.
  2. `airspy_is_streaming()` turns false and `run()` returns.
  3. The main thread is blocked in `DataBuffer::pull()`, a condition-variable wait with no timeout, and nothing wakes it.
  4. Ctrl-C only sets `stop_flag` (`main.cpp:379`), which `main` cannot see while blocked.
  5. Only SIGKILL ends the process, and `up_srcsdr->stop()` is never reached.
- **Fix:** call `m_buf->push_end()` at the end of both `run()` functions, as the other sources do. See also M1.

## Medium

### M1. Ctrl-C cannot end a main thread that is blocked

- **Where:** `main.cpp:362-387` (the `sigwait` thread) and `main.cpp:1210` (`pull()`).
- **Cause:** the signal thread only sets `stop_flag`. Any condition that blocks the main thread therefore ignores SIGINT and SIGTERM. Three such conditions were found besides H1:
  - **A FIFO with no writer as the input file.** `sf_open()` blocks in `open(2)` (`FileSource.cpp:185`). Confirmed: `timeout -s INT -k 6 3 ... -c filename=<fifo>` ended with exit code 137.
  - **A SpyServer that keeps sending zero-length IQ or PONG messages.** Each message resets the idle timeout, but no IQ block reaches the buffer (`SpyServerSource.cpp:915-937`). Confirmed with the fake server: 400000 messages produced no block and no error.
  - **A stalled pipe as the input.** `sf_read_float` blocks, so `FileSource::stop()` hangs in `join()`. By reading.
- **Fix:**
  - Have the signal thread call `source_buffer.push_end()` after setting `stop_flag`, or use `wait_for` in `pull()` and re-check `stop_flag`.
  - Let a second Ctrl-C force an exit.
  - Reject non-regular input files (`stat` with `S_ISREG`) before `sf_open`.
  - In SpyServerSource, fail when no IQ samples arrive within `m_timeout`, even while other messages keep arriving.

### M2. Int16 output wraps instead of clipping

- **Where:** `sfmbase/AudioOutput.cpp:117-125`.
- **Status:** confirmed dynamically.
- **Cause:** `SFC_SET_CLIPPING` is never set (no hit in `sfmbase/`). `Utility::adjust_gain` does not clamp.
- **libsndfile 1.2.2 behavior:** when it writes float to PCM_16, the value wraps:

  | Float in | PCM_16 out |
  |---|---|
  | 1.5 | −16386 |
  | 2.0 | −2 |
  | −1.5 | 16386 |
  | 3.0 | 32765 |
  | Inf | −1 |
  | NaN | 0 |

- **Real data triggers it:**
  - `-m dsb` on the joakfm test file peaks at 1.63, with 620 samples over 1.0. On the AirSpy test file it peaks at 1.54, with 1088 samples over 1.0.
  - `-m am` on the joakfm file peaks at 1.04.
  - A synthetic burst gave AM peaks of 2.98 and DSB peaks of 5.34.
- **Effect:** loud clicks with inverted polarity in `-R` and `-W` files.
- **PortAudio:** the PortAudio stream opens with `paClipOff` (`AudioOutput.cpp:272`), so that path does not clip either. By reading only; `-P` was not run.
- **Fix:** call `sf_command(m_sndfile, SFC_SET_CLIPPING, NULL, SF_TRUE)` for the integer formats, or clamp to [−1, 1] in `write()`.

### M3. One NaN or a burst of Inf samples silences the decoder for the rest of the run

- **Where:**
  - `sfmbase/IfSimpleAgc.cpp` (about lines 60-91);
  - `include/Utility.h:154-164` (`remove_nans`);
  - `sfmbase/AmDecode.cpp` (`m_dcblock`);
  - `sfmbase/FmDecode.cpp` (de-emphasis and pilot PLL state).
- **Status:** confirmed dynamically. This is not memory UB: the sanitizers stayed clean.
- **Reach:** float input from FileSource. A SpyServer stream in float format can also deliver huge finite values: SpyServerSource replaces NaN and Inf with 0, but ±3e38 passes through unchanged (`SpyServerSource.cpp:1048-1052`).
- **AM, DSB, USB, LSB, CW and WSPR:** a single NaN sample passes through the IF AGC into the double-precision DC-block IIR. Its state stays NaN, so all later output is NaN. With one NaN at t = 1 s, 95854 of 143794 output frames were NaN.
- **FM without `-E`:** about 300 Inf samples drive the IF AGC gain to a denormal value. `volk_32fc_s32f_atan2_32f` then returns ±Inf, which `remove_nans` does not catch. The Inf turns the de-emphasis and PLL states into NaN, and stereo never locks again. With `-E 36` the multipath filter reset recovers.
- **Fix:**
  - In `IfSimpleAgc::process`, treat a sample with a non-finite `norm()` as 0 and give the gain a lower bound.
  - Change `remove_nans` to test `!std::isfinite(v)`.
  - Optionally clamp float SpyServer samples to a sane range.

### M4. Input files are parsed by libsndfile 1.2.2, which has unfixed parser CVEs

- **Where:** `sfmbase/FileSource.cpp:185` (`sf_open(..., SFM_READ, ...)`) and `sf_read_float`.
- **Reach:** any file given with `-c filename=` goes through libsndfile's full format detection. That includes WAV, IRCAM, AU, MAT4, Ogg and FLAC. The sub-type check at `FileSource.cpp:360` runs only after `sf_open` has parsed the header.
- **CVEs:** the dependency review reported the following for 1.2.2. I took the IDs from its web searches and did not check each one against NVD.

  | CVE | Problem | Fix status |
  |---|---|---|
  | CVE-2026-37555 | IMA ADPCM WAV header integer overflow | no fix listed |
  | CVE-2025-52194 | `ircam_read_header` overflow | no fix listed |
  | CVE-2024-50612 | Ogg Vorbis out-of-bounds read | fixed only in distribution patches |
  | CVE-2022-33064 | WAV off-by-one | fix status disputed |
  | CVE-2022-33065 | au.c and mat4.c integer overflows | fixed after 1.2.2 |

- **Sources:**
  - https://www.rapid7.com/db/vulnerabilities/cve-2026-37555/
  - https://osv.dev/vulnerability/CVE-2025-52194
  - https://www.rapid7.com/db/vulnerabilities/cve-2024-50612/
  - https://security-tracker.debian.org/tracker/CVE-2022-33064
  - https://security-tracker.debian.org/tracker/CVE-2022-33065
- **What the malformed-WAV tests do and do not show:** none of the 47 files caused an error. ASan instruments only the project code, not the libsndfile dylib, so this does not show that libsndfile is safe.
- **Fix:**
  - Document that `-f` input files must be trusted.
  - Update libsndfile when a fixed release or a brew revision appears.
  - Optionally, check the magic bytes before `sf_open` and allow only RIFF/RF64 WAV and raw input.
- **Output side:** the output path only writes. It is exposed at most to CVE-2024-50613, an assertion in the MP3 encoder (`-C`), for which few details are known.

### M5. Lifetime hazards on an exception path

- **Status:** latent, by reading. `main.cpp` has no `try`/`catch`. Every path that follows a successful `start()` reaches `up_srcsdr->stop()` at `main.cpp:1506`, and an uncaught exception normally calls `std::terminate` without unwinding.
- **Declaration order:** `up_srcsdr` is declared at `main.cpp:534`, before `source_buffer` at `main.cpp:1047`, so `source_buffer` is destroyed first. If an exception ever unwinds that scope after `start()`, the source thread pushes into a destroyed `DataBuffer`.
- **Airspy destructors:** `AirspySource::~AirspySource` (`AirspySource.cpp:138-146`) and `AirspyHFSource::~AirspyHFSource` (`AirspyHFSource.cpp:118-126`) close the device without calling `stop()`. A joinable `std::thread` in a destroyed `unique_ptr` calls `std::terminate`. `RtlSdrSource` and `SpyServerSource` call `stop()` in their destructors.
- **Fix:**
  - Declare `source_buffer` before `up_srcsdr`, or stop the source in a scope guard.
  - Call an idempotent `stop()` from both Airspy destructors.

### M6. The binary embeds the author name, email, commit message and absolute source paths

- **Where:** `cmake-git-version-tracking/git.c.in`, which emits `@GIT_AUTHOR_NAME@`, `@GIT_AUTHOR_EMAIL@`, the subject and the body. fmt also contributes `/Users/<name>/...` paths, which appear through `__FILE__`.
- **Status:** confirmed with `strings` on `build/airspy-fmradion`.
- **Effect:** a privacy issue, not a code vulnerability. It matters only if the binary is distributed.
- **Fix:** add a CMake option to leave out the author and message fields, and build release binaries with `-ffile-prefix-map`.

## Low

- **L1. Memory use up to 512 MiB from a fast or flooding server.**
  - Where: `include/DataBuffer.h:66`.
  - The queue cap is 1024 blocks. With 65536-sample blocks of 8 bytes, that is 512 MiB.
  - Confirmed with the fake server: the queue reached 1024 blocks and RSS peaked at about 956 MB under ASan. The cap held.
  - Fix: cap by bytes, for example about 64 MiB.
- **L2. RTL-SDR `stop()` may lose the cancel and hang in `join()`.**
  - Where: `sfmbase/RtlSdrSource.cpp:335-354`. Plausible.
  - Trigger: `stop()` runs within about 1 ms of `start()`, before `rtlsdr_read_async()` is running. librtlsdr ignores `rtlsdr_cancel_async()` unless async reading is active.
  - Fix: retry the cancel until the thread has exited, or check `stop_flag` in the callback.
- **L3. `airspy_stop_rx()` can run in two threads at once.**
  - Where: `sfmbase/AirspySource.cpp:465-498`. Plausible.
  - Both `stop()` (main thread) and `run()` (after it sees `stop_flag`) call it on the same handle.
  - Fix: let only `run()` stop streaming. `stop()` then sets the flag and joins.
- **L4. Data race on `RtlSdrSource::m_error`.**
  - Where: `RtlSdrSource.cpp:380` and `include/RtlSdrSource.h:60`. By reading.
  - The source thread writes the `std::string` while the status printer thread may call `operator bool()` on it.
  - Fix: use an atomic failure flag, or guard the string with a mutex.
- **L5. Exceptions can escape C callbacks.**
  - Where: `AirspySource.cpp:523`, `AirspyHFSource.cpp:451` and `RtlSdrSource.cpp:410`.
  - `bad_alloc` from the vector resize or from `DataBuffer::push` would cross C library frames.
  - Fix: wrap each `rx_callback` body in `try { ... } catch (...) {}`.
- **L6. `sf_open_fd` failure closes the file descriptor twice.**
  - Where: `sfmbase/AudioOutput.cpp:96-103`. Confirmed.
  - `sf_open_fd(..., SF_TRUE)` already closes the fd on failure, and then `::close(m_fd)` runs on it again.
  - Effect: benign today, because the process exits right after.
  - Fix: remove the second close.
  - Related: `output_close()` ignores the return value of `sf_close()`.
- **L7. Empty `ERROR: configuration:` messages.**
  - Several `return false` paths set no `m_error`:
    - `FileSource.cpp` lines 87-141 (invalid `srate`, `freq`, `blklen` and `format`) and line 230;
    - `RtlSdrSource.cpp:154-158` (`blklen`).
  - Fix: set `m_error` on every failure path.
- **L8. Negative `srate` and `freq` wrap in FileSource.**
  - Where: `FileSource.cpp:81-104`. Confirmed.
  - `srate=-1` and `freq=-5` pass `parse_int` and are then cast to `uint32_t`. `freq` becomes about 4.29 GHz.
  - No crash results: libsndfile rejects the bad rate.
  - Fix: reject negative values, and 0 for `srate`.
- **L9. Name resolution and multi-address connect have no overall deadline.**
  - Where: `sfmbase/TcpClient.cpp:158-198`.
  - A host that resolves to N addresses can block for N × `timeout`.
  - Only the user's own `host=` value controls this, not the server.
- **L10. Build hardening.**
  - Flags: `CMAKE_CXX_FLAGS` is `-Wall -std=c++20 -O3 -ftree-vectorize`. There is no `-Wextra` and no `-D_FORTIFY_SOURCE=2`.
  - In place: PIE is on, the stack protector is on by default, and the binary has no RPATH.
  - No `-ffast-math` appears anywhere.

## Informational

- The `DataBuffer` overflow warning is printed from the USB callback thread. A stalled stderr would stall the driver thread.
- `-T` opens its file without `O_NOFOLLOW` (`main.cpp:806-813`). The other output files also follow symlinks. The user chooses these paths, so this is not a realistic attack.
- `-d abc` and `-d 99999999999` silently list the devices and exit 1 (`main.cpp:620-622`).
- SIGPIPE is not ignored, so `-R - | head` kills the process before the output is closed.
- With `-T -` together with `-R -` or `-F -`, text and binary data interleave on stdout, with no check.
- For two PortAudio errors, `add_paerror` prints a stale `m_paerror` ("Success") (`AudioOutput.cpp`, about line 262).
- `FmDecoder`, `AmDecoder` and `NbfmDecoder` store their filter coefficients as `const IQSampleCoeff &` members. These are safe today but would dangle if given a temporary.
- `IfResampler` (max 65536) and `AudioResampler` (max 32768) enforce their input limits only with `assert()`. All sources currently respect the limits. The default build has no `NDEBUG`, so the asserts are active.
- `MovingAverage` keeps a running sum. One NaN fed to `ppm_average` leaves the status-line ppm stuck at NaN. This affects the display only.
- `getopt_long` accepts abbreviations, so `--pl` means `--play`.
- In `-c` strings, `,` and `&` cannot be escaped, so a file name containing either cannot be passed. Duplicate keys keep the first value. Unknown keys are echoed with any control characters intact.
- `FileSource::configure()` would leak an earlier `m_sfp` if it were called twice. `main` calls it once.
- `transfer->sample_count` is a signed `int`. A negative value would become a huge length (`AirspySource.cpp:513`, `AirspyHFSource.cpp:441`). The driver never sends one, so this is a defensive note only.

## Checked and found clean

- **`TcpClient`:**
  - partial send and recv loops, with `EINTR` and `EAGAIN` handled;
  - non-blocking connect with an `SO_ERROR` check;
  - `freeaddrinfo` through a `unique_ptr`;
  - the fd closed on every failure path;
  - `SO_NOSIGPIPE` on macOS and `MSG_NOSIGNAL` on Linux;
  - atomic `m_fd` and `m_shutdown`;
  - a mutex serializing writers;
  - `close()` only after `join()`.
- **SpyServer protocol, tested with hostile inputs:**
  - body size capped at 1 MiB before `resize`;
  - truncated headers and bodies, unknown message types, sequence wraparound and large gaps;
  - device-info fields at 0 and 0xFFFFFFFF, including the stage count, decimation, gain index, device type and format;
  - decimation shifts kept below 32;
  - no server-supplied strings are printed;
  - the receive thread is always joined and always calls `push_end()`.
- **FileSource and options:**
  - `Utility::parse_int` and `parse_dbl` check `errno`, range, trailing characters, NaN, Inf and suffix overflow;
  - the numeric options are range-checked;
  - all rate divisions are guarded;
  - the block length is clamped to [1, 65536];
  - buffer sizes are computed in `sf_count_t`.
- **Device sources:**
  - device handles are closed on every failure after the open;
  - device lists use caller-owned vectors;
  - the RTL-SDR USB string buffers are 256 bytes, matching the header contract;
  - the RTL-SDR `blklen` is clamped to a multiple of 4096 within [4096, 65536];
  - `hf_att` is range-checked;
  - the static `m_this` pointers are atomic.
- **`DataBuffer`:** the wait uses a predicate under the mutex, and the counters are read under the lock. TSan stress test: 200 iterations of 3000 blocks each, with no warning and no hang.
- **`RealtimeThread`:** Mach ports and `vm_deallocate` are paired, there are no privileged calls, and the time-constraint inputs are guarded.
- **Signal handling:** the signals are blocked before any thread starts and handled by `sigwait` in a normal thread, so there is no async-signal-unsafe code in a handler.
- **DSP:**
  - FIR state and scratch indexing is safe for any block size;
  - the `MultipathFilter` ring buffer stays within 2N, and its NaN detection does not depend on fast-math;
  - r8brain objects are held in `unique_ptr`, and their output pointer is copied right away;
  - `FineTuner` and `FourthConverterIQ` indexing is safe;
  - the AGC gains have floors.
- **PortAudio:** `Pa_Initialize` and `Pa_Terminate` are paired on all paths, by reading.
- **Format strings:** every `fmt` format is a literal, and `%n{}` input prints literally.
- **Other dependencies with no applicable CVE found:** fmt 12.2.1, libusb 1.0.30, librtlsdr 2.0.3, libairspy 1.0.12, libairspyhf 1.8.1, PortAudio 19.7.0, libvolk 3.3.0, mpg123 1.34.1 and LAME. FLAC 1.5.0, Opus 1.6.1 and libogg 1.3.6 were not searched; they are reachable only through `-f`.

## Inconsistencies between the documentation and the code

1. `README.md:140` says "`-m devtype` is modulation type". The option is `-m modtype`; `devtype` belongs to `-t`.
2. `README.md:251` and the usage text at `main.cpp:217` list the input WAV encodings as FLOAT, S24_LE and S16_LE. `FileSource.cpp:223-227` and `:360-362` also accept PCM_S8 and PCM_U8.
3. `README.md:167` gives the `-r` range as "+-1000000ppm". `main.cpp` (about line 711) rejects `|ppm| >= 1000000`, so the end points are excluded.
4. `README.md:152` says `-C` writes "VBR -V 1". The code sets the libsndfile compression level to 0.1 in VBR mode. Whether that equals LAME `-V 1` was not checked.
5. `include/Utility.h:154-156` says `remove_nans` replaces "NaNs and infinities". The code tests `std::isnan` only (see M3).
6. `sfmbase/AmDecode.cpp:36, 40, 45` say the filters run at "12kHz". `internal_rate_pcm` is 48000, and the filters are the `_48khz_` tables.
7. `sfmbase/AmDecode.cpp:225` says "Measure baseband level after DC blocking". The code measures `m_buf_decoded`, which is taken before the DC block.
8. `include/AudioResampler.h:39` describes `output_rate` as the "input sampling rate".
9. `include/FileSource.h:82` says `configure` "returns true". It returns false on failure.
10. `sfmbase/FileSource.cpp:149-153` handles `FormatType::Unknown` and prints "no format specified. Apply S16_LE". `format_type` is already initialized to `S16_LE`, so the branch never runs.
11. `sfmbase/AirspySource.cpp:479, 483` say "Airspy HF Rx" in the Airspy R2/Mini source.
12. `doc/RTL_READ_ASYNC_20260713.md:39, 44, 87` cite `main.cpp:912` and `:1159`. Those lines are now `main.cpp:1210` (`pull()`) and `:1506` (`stop()`).
13. Spelling: `main.cpp:781, 794` print "unsuppored".

## Test artifacts

These were in a temporary directory of the review session. They are not kept in the repository.

- `review/net/`: the hostile SpyServer harness (`evil.cpp`) and its ASan, TSan and plain builds.
- `review/file/`: the sanitizer and release builds, the crafted-WAV generator (`gen.py`) and the command-line runner (`run.sh`).
- `review/dev/`: the `DataBuffer` TSan harness (`t.cpp`).
- `review/dsp/`: the ASan, float-cast, TSan and plain builds, input generators, and the libsndfile clipping and fd tests.
- `review/deps/`: the clang-tidy output (`tidy.txt`).
