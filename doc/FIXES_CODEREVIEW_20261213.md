# Fixes for the code review of 2026-12-13

**Date:** 2026-12-13
**Base:** branch `dev` at `3f0f008`
**Scope:** fixes for the findings H1, M1-M4, L1-L15 and the informational items of the code review of 2026-12-13 (doc/CODEREVIEW_20261213.md), and for the inconsistencies between the documentation and the code that the review listed.

**Process:**
- H1 was fixed first and tested against SpyServer "server D".
- Four cpp-expert agents then wrote the other fixes in separate copies of the tree, each on its own set of files.
- The coordinator merged the four sets and added the edits that span files.
- A fifth cpp-expert agent verified the merged tree and fixed two more defects (V1 and V2).

## Summary

| ID | Severity | File(s) | Fix |
|----|----------|---------|-----|
| H1 | High | `sfmbase/AudioResampler.cpp`, `sfmbase/IfResampler.cpp`, `include/AudioResampler.h`, `include/IfResampler.h` | `process()` accepts any input length. It feeds r8brain chunks of at most `max_input_length` samples and appends their outputs. The `assert()` is no longer the only guard |
| M1 | Medium | `main.cpp` | A write error during the run sets `output_failed`, so the exit status is 1 |
| M2 | Medium | `sfmbase/AudioOutput.cpp`, `include/AudioOutput.h` | libsndfile output to a seekable file goes through `sf_open_virtual()` with callbacks that record every failed `write(2)`. MP3 truncation on a full disk is now an error |
| M3 | Medium | `sfmbase/MultipathFilter.cpp`, `include/MultipathFilter.h`, `sfmbase/FmDecode.cpp`, `include/FmDecode.h` | The multipath filter adapts only while the window power per tap is between 0.1 and 10. After a stall or a divergence reset it is bypassed until the level after the IF AGC is back near 1 |
| M4 | Medium | `sfmbase/FileSource.cpp`, `README.md` | Before libsndfile parses the file, the fmt chunk is read. Format tags other than PCM, IEEE float, or EXTENSIBLE with a PCM or float subformat are rejected. This is a partial mitigation; a libsndfile update is still needed |
| L1 | Low | `main.cpp` | A source that fails right after `start()` is stopped before its error is printed, so the message is complete and the thread is joined |
| L2 | Low | `sfmbase/RtlSdrSource.cpp`, `include/RtlSdrSource.h` | A stop request flag. When `rtlsdr_read_async()` returns without a stop, the result is "RTL-SDR: the device stopped streaming" and exit status 1 |
| L3 | Low | `sfmbase/FileSource.cpp`, `include/FileSource.h` | A stop request flag checked in `run()`. The destructor calls `stop()` |
| L4 | Low | `sfmbase/FileSource.cpp` | A WAV input must have two channels |
| L5 | Low | `main.cpp` | A second termination signal is honored only when it arrives at least 1 s after the first |
| L6 | Low | `main.cpp` | The audio output and the timestamp file are opened after the source is configured |
| L7 | Low | `main.cpp`, `sfmbase/StatusPrinter.cpp`, all sources | SIGPIPE is ignored. `main()` wraps the program in `try`/`catch`. `StatusPrinter::run()` catches exceptions. Each source's `start()` catches a failed thread creation |
| L8 | Low | `main.cpp` | A long option must be written in full. `--pl` is rejected and the error names `--play` |
| L9 | Low | `sfmbase/SpyServerSource.cpp` | Each message must arrive completely within `timeout` |
| L10 | Low | `sfmbase/SpyServerSource.cpp`, `include/DataBuffer.h` | Messages caused by the server: at most 5 lines per second, then a count of the suppressed lines. The queue-overflow line: at most one per second |
| L11 | Low | `sfmbase/TcpClient.cpp`, `include/TcpClient.h`, `sfmbase/SpyServerSource.cpp`, `include/Source.h`, `main.cpp` | `set_cancel_flag(&stop_flag)`. The connect wait and the handshake reads check the flag every 100 ms |
| L12 | Low | `main.cpp`, `include/Utility.h` | The IF level on the status line and in the `-T` file is updated only with a finite value |
| L13 | Low | `sfmbase/IfSimpleAgc.cpp`, `include/IfSimpleAgc.h` | A sample whose power after the gain is above 1e14 gives output 0 and an attack, as an overflow did |
| L14 | Low | `sfmbase/AudioOutput.cpp` | MP3 output is clamped to [-1, 1], and NaN becomes 0 |
| L15 | Low | `CMakeLists.txt`, `.claude/skills/build/SKILL.md`, `README.md` | Added `-fstack-protector-strong`, PIE (`CMAKE_POSITION_INDEPENDENT_CODE`), and `-Wl,-z,relro,-z,now` on Linux. The standard-library hardening mode is behind `HARDENING_STDLIB`, off by default. Configure warns when `EXTRA_FLAGS` turns the hardening off |
| V1 | Medium (found in verification) | new `include/StderrLog.h`, `include/DataBuffer.h`, `sfmbase/RealtimeThread.cpp`, all sources | Messages printed outside the main thread go through `StderrLog::println()`, which ignores a failed write. With SIGPIPE ignored, `fmt::println()` to a broken stderr throws, which would call `std::terminate()` in a thread |
| V2 | Low (found in verification) | `sfmbase/FileSource.cpp` | The Wave64 chunk walk of the M4 check compares the chunk length with the remaining size before adding the padding, so a length near 2^64 cannot wrap around |

## H1: resampler input length

- `AudioResampler::process()` and `IfResampler::process()` loop over the input:
  - each chunk is `min(remaining, max_input_length)` samples (32768 and 65536);
  - each chunk's output is appended to `samples_out`;
  - an empty input still makes one call, as before.
- r8brain keeps its state between calls, so chunked output equals the output of feeding the same chunks to an unmodified resampler.
- Output for inputs at or below the limit is bit-identical to the old code.
- `AudioResampler` now keeps its double-precision input buffer as a member instead of allocating it for every block.
- The header comments describe `max_input_length` as the r8brain chunk size, not as a limit the caller must respect.
- The SpyServer `blklen` range (1024 to 65536) is unchanged.

## M1, M2, L14: output errors

- The `!written` branch in the main loop sets `output_failed`.
- The exit status is `(source_failed || output_failed) ? 1 : 0`, where `output_failed` covers:
  - a write error;
  - a close error;
  - a timestamp-file error.
- **The virtual I/O path** (`sf_open_virtual`) is used for libsndfile output to a seekable descriptor. Its write, seek, tell, read and get_filelen callbacks act on the descriptor and record the first error.
- **Non-seekable descriptors** (a pipe) still use `sf_open_fd()`. On a pipe the virtual path changed the MP3 output and stopped rejecting `-W -`.
- **MP3 to a pipe:** the encoder ignores a failed write. `write()` therefore checks the descriptor for POLLHUP or POLLERR before each block.
- **MP3 clamp:** the samples are limited to [-1, 1] and NaN becomes 0, because the libsndfile MP3 encoder fails on a sample of magnitude 1e4 or more.
- **Timestamp file (`-T`):** at the end of the run, `fflush()`, `ferror()` and `fclose()` are checked. A failure prints "cannot write the timestamp file" and gives exit status 1.

## M3: multipath filter after a burst

- **Power gate:** `MultipathFilter::update_coeff()` returns without updating the coefficients while the window power per tap is outside [0.1, 10] (`adapt_power_min`, `adapt_power_max`). The test is written as `!(p >= min && p <= max)`, so NaN is caught without relying on NaN comparisons.
- **Stall:** after 1000 consecutive skipped updates (10.4 ms at 384 kHz), `is_adaptation_stalled()` is true. `FmDecoder` then:
  - clears the delay line;
  - keeps the coefficients;
  - bypasses the filter.
- **Re-arm:** after a stall or a divergence reset, the bypass ends only after 20 consecutive blocks whose mean power after the IF AGC is between 0.5 and 2. The startup bypass of 20 blocks is unchanged.
- **Measurement:** 6 s of FM at 384 kHz, a 1 kHz tone at 40 kHz deviation, the burst at 2 s, SINAD 2 s after the burst. All values in dB.

| Burst | `-E 36` before | `-E 36` after | `-E 100` before | `-E 100` after |
|---|---|---|---|---|
| none | 107.3 | 107.3 | 104.5 | 104.5 |
| 100x, 3000 samples | 10.0 | 106.9 | 0.0 | 104.4 |
| 1000x, 3000 samples | 11.7 | 106.7 | -9.3 | 104.4 |
| 1e4x, 3000 samples | 62.4 | 106.5 | -0.3 | 104.2 |
| 1e6x, 30 samples | 9.2 | 106.7 | 10.9 | 104.3 |
| 1e18x, 30 samples | 13.9 | 107.1 | -10.9 | 103.5 |
| 1e18x, 3000 samples | 14.1 | 107.2 | -7.4 | 104.1 |

- The power gate alone gave 55 to 70 dB at `-E 36`. With the L13 change, a 1e18x burst becomes zeros and triggers no divergence reset, so the stall bypass is needed as well.
- doc/MULTIPATH_FILTER_DESIGN_20260724.md section 20 records the change.

## M4, L4: input file checks

- **Format tag check:** `check_wav_format_tag()` walks the RIFF, RIFX and Wave64 chunks up to the fmt chunk, with bounds checks against the file size and a limit of 256 chunks.
  - **Accepted:** format tag 1 (PCM), 3 (IEEE float), or 0xFFFE whose subformat is PCM or float.
  - **Rejected before `sf_open_fd()`:** every other tag (IMA ADPCM, MS ADPCM, A-law, MP3, and so on), data before fmt, a short fmt chunk, and a chunk that runs past the end of the file.
  - **Later correction:** this walk did not always find the same fmt chunk as libsndfile, so a crafted file could still reach the IMA ADPCM setup. See "Follow-up: stricter WAV header check" below.
  - **What it does not cover:** IMA ADPCM, the codec of CVE-2026-37555, no longer reaches libsndfile's codec setup (with the follow-up below). The use-after-free in `wavlike_subchunk_parse` (CVE-2026-109828) and the misaligned access in the fmt parser (CVE-2026-88386) are inside the parser itself and need a libsndfile update. Input files must still be trusted.
- **Channel count:** a WAV input must have two channels (I and Q). A mono or 6-channel file is rejected with a message.
- **Other changes:**
  - `open()` uses `O_NOCTTY | O_CLOEXEC`.
  - When the input ends before `m_sfinfo.frames` frames were read (the file was truncated during the run), a warning is printed. The exit status stays 0, because the samples already read are valid.

## L1, L5, L6, L7, L8: main program

- **L1:** in the start-up check, `up_srcsdr->stop()` runs before `error()`, then `output_close()`, then `exit(1)`.
- **L5:** a termination signal within 1 s of the first is ignored. A later one calls `write(2)` and `_exit(128 + signum)` as before. Two Ctrl-C presses in a row now close the output normally.
- **L6:** the "writing ... to" message now comes after the rate lines. `-d list` no longer opens the output.
- **L7:**
  - `signal(SIGPIPE, SIG_IGN)` runs at the start of `main()`, so a broken pipe gives a write error and exit status 1.
  - The former body of `main()` is `run()`, called inside a `try`/`catch`. The handler prints with `fputs()`, which cannot throw, stops the source, and returns 1.
- **L8:** after `getopt_long()` returns a long option, the text in `argv` is compared with the full name in `longopts`. The check runs before the option is handled, so no abbreviation can reach PortAudio.

## L2, L3, L9, L10, L11 and the source informational items

- **L2, L3:** RTL-SDR and FileSource now have a stop request flag, as the Airspy sources got in the 2026-12-12 fixes.
- **L9:** the receive loop reads each message header and body with the deadline overload of `read_exact()`.
- **L10:**
  - `print_line()` allows 5 lines per second and counts the rest. The count is printed as "N messages suppressed", and also at `stop()`.
  - The `DataBuffer` overflow line keeps its per-episode logic and is limited to one per second.
- **L11:**
  - `Source::set_cancel_flag()` takes a pointer to `stop_flag`.
  - `TcpClient::connect()` and the handshake reads check it every 100 ms.
  - A first SIGTERM during the handshake gives "the handshake with ... was cancelled" and exit status 1. Name resolution is not interrupted.
- **Device callbacks:**
  - Airspy and Airspy HF+: `sample_count` below 0 or above 1 << 20 records an error and ends the stream; 0 is ignored.
  - RTL-SDR: `len` above 1 << 20 does the same.
- **RTL-SDR error text:** `rtlsdr_error_text()` replaces `strerror()` for librtlsdr return codes, which are libusb codes or -1.
- **SpyServer items:**
  - An empty I/Q message no longer causes an "about 0 Hz" rate warning.
  - A sequence gap counts as loss only if it is at most 1000000 messages and fits in what the server could have sent. Otherwise it is treated as a resynchronization.
  - `last_error` is cleared in `connect()` and on an orderly close.
  - `stop()` sends its final command with `TcpClient::try_write_all()`, so it does not wait for the write mutex.
  - SpyServerSource now uses the base-class `fail_from_thread()` and `collect_thread_error()`.
- **`Source` class:** the members `m_buf`, `m_stop_flag` and `m_confFreq` have default initializers.

## L12, L13 and the DSP informational items

- **L12:** `if_level` is updated only when `std::isfinite(if_rms)`. `rms_level_sample()` documents that it can return NaN or Inf, and uses a `thread_local` scratch vector instead of allocating one per call. (Changed on 2026-12-14: `rms_level_sample()` now makes one `volk_32f_x2_dot_prod_32f` call and has no scratch vector; see doc/LIBVOLK_OPTIMIZATION_20261213.md section 11.)
- **L13:** `max_output_power = 1e14f`. The largest legitimate power after the gain is about 2e12 (AM, `max_gain` 1e6, full-scale input), which leaves a factor of 50. The test `!(power <= max_output_power)` also catches NaN.
- **Unused members removed:**
  - `HighPassFilterIir::m_iirfilter`;
  - `FmDecoder::m_buf_baseband_raw`;
  - `AmDecoder::m_buf_filtered`, `m_buf_baseband_preagc` and `m_buf_mono`.
- **Size checks:** `FmDecoder::demod_stereo()` and `stereo_to_left_right()` use the smaller of the two vector sizes instead of an `assert()`.
- **`MovingAverage`:** not changed. It is fed only finite values (the ppm offset and the pilot level).
- **CW hang AGC:** the behavior is not changed. The comments now say that the hang restarts on any sample whose power after the gain is above 1, including noise peaks.

## V1, V2: found during verification

- **V1:** the source threads, the library callbacks (through `DataBuffer::push()`) and `ProducerPolicy` printed with `fmt::println(stderr, ...)`.
  - Once SIGPIPE was ignored (L7), a broken stderr made that call throw, and an exception that leaves a thread calls `std::terminate()`.
  - Test: a truncated file input with stderr piped into a reader that exits. The merged tree exited 134; with the fix it exits 1.
  - `SpyServerSource::run()` also gets a `catch (...)`.
- **V2:** the Wave64 bound in `check_wav_format_tag()` is checked before the padding is added. It was not memory-unsafe, because every read was bounded, but a hostile length could skip the check. The follow-up below replaced this walk.

## Documentation fixes

- **README.md and `--help`:**
  - RTL-SDR `blklen` is in samples: default 16384, range 4096 to 65536, rounded down to a multiple of 4096.
  - The WAV encodings list includes `S8`, and a WAV input needs two channels and a PCM or float format.
  - A new "Option syntax" section covers:
    - exact long option names;
    - the `k`, `M` and `G` suffixes and hexadecimal floats for `-l`, `-r` and `-L`;
    - the `k` suffix for `freq`, `srate` and SpyServer `blklen`.
  - A new "Exit status and termination" section covers:
    - write errors, including MP3 and `-T`;
    - SIGPIPE;
    - the second-signal rule.
  - `-d` takes `list` or a device number. `-l` accepts 0 to 200.
  - The SpyServer "Errors" note covers a slow message, the cancel of connect and handshake, and the message limits.
  - The build section covers `-Wextra`, `_FORTIFY_SOURCE`, the hardening flags, `HARDENING_STDLIB` and `STRIP_BUILD_PATHS`.
  - The CW AGC sentence says the hang restarts on any sample with power above 1.
- **CHANGES.md:** the CW hang AGC entry has the same correction.
- **`.claude/skills/build/SKILL.md`:**
  - a new section on warnings, hardening and path stripping;
  - a new section on sanitizer builds, which states that `CMAKE_EXE_LINKER_FLAGS` is needed. `CMakeLists.txt` now keeps a `CMAKE_CXX_FLAGS` given on the command line; before, it was overwritten.
- **doc/spyserver-source-design.md:**
  - the timeout-hint row matches the code (an explicit `format=float` or `format=int24` only);
  - the SIGINT-during-connect rows match L11;
  - every `file:line` reference is replaced by a function or section name;
  - the `DataBuffer` byte cap, the message limits and the cancel are added.
- **doc/THREAD_REVIEW_20261121.md:** a note under the title says its line references are to the commit it reviewed and are stale.
- **Code comments:**
  - `include/AmDecode.h` describes the AM-family decoder.
  - `sfmbase/FmDecode.cpp` gives 288 stages as 1153 taps over 3.0 ms.
  - `include/Source.h` describes the thread-error state that every source now uses.
  - The resampler headers describe the chunking.

## Behavior changes

- SpyServer `blklen` up to 65536 works in every mode and at every rate.
- `-E` output changes slightly on three of the seven test recordings: AirSpy_20260727_125800Z_89700kHz_IQ, piano_iqtest-a0p9-t3us and piano_iqtest-a1p2-t8us.
  - The difference is -40 to -76 dB relative to the signal.
  - The cause is that the power gate holds the adaptation once while the IF AGC settles after the startup bypass.
  - Output for a clean signal is unchanged.
- **Exit status 1 instead of 0 for:**
  - a write error during the run, including MP3 to a full disk and a closed pipe;
  - a `-T` write error;
  - an RTL-SDR that stops streaming.
- **Broken pipe:** a pipe whose reader exits gives "write failed (... Broken pipe)" and exit status 1. It used to give exit status 141 with no message.
- **Closed stderr:** gives exit status 1. It used to abort with status 134.
- **Second signal:** a second termination signal within 1 s of the first is ignored.
- **Output files:** a failed configuration no longer truncates an existing output file.
- **Rejected options:**
  - abbreviated long options;
  - `-l` above 200;
  - `-d` with anything other than `list` or a number.
- **New warnings:** `-E`, `-X` and `-U` outside FM print a warning, and an unknown `-c` key is printed with control characters escaped (`sfmbase/ConfigParser.cpp`).
- **Rejected WAV inputs:**
  - files with a channel count other than 2;
  - compressed formats;
  - files whose fmt chunk is not reachable within 256 chunks;
  - with the follow-up below, header layouts that libsndfile 1.2.2 could parse differently.
- **SpyServer:**
  - a server that sends a message slowly fails after `timeout`;
  - the first signal ends the connect wait and the handshake;
  - server-caused messages are limited in rate.
- **Build:**
  - new hardening flags;
  - `-DCMAKE_CXX_FLAGS` on the command line is no longer discarded.

## Tests

Apple clang on macOS. Scratch builds only; the repository `build/` was not used.

| Test | Result |
|------|--------|
| Plain, Release, ASan+UBSan (Release, so `NDEBUG`), TSan and `STRIP_BUILD_PATHS=ON` builds of the merged tree | 0 warnings; clang-format and cmake-format clean |
| Resampler harness: Audio 384k to 48k and 48k to 44.1k, IF 1M to 384k and 192k to 384k, sizes 0 to 200000, with and without `NDEBUG`, ASan+UBSan | 36 of 36 identical to the reference, 0 reports |
| All 7 test files x 8 modes, plus FM `-E 36`, against an unmodified `3f0f008` build | 60 of 63 byte-identical; the 3 that differ are `-E 36` on the three files under "Behavior changes" |
| `-R`, `-F`, `-W`, `-G` and `-C` to files and to stdout | byte-identical to `3f0f008` |
| ASan+UBSan and TSan: 3 files x 8 modes plus `-E 36` and `-E 100` | 60 runs, exit 0, 0 reports |
| Synthetic NaN, Inf, 3e38 and 1e18 inputs, all modes, ASan+UBSan (528 runs) | 0 reports, no NaN or Inf in any output |
| Hostile fake SpyServer: 8 modes x Release, ASan+UBSan and TSan builds | 0 reports, expected exit codes |
| Slow message, 1 byte per 1.5 s, `timeout=2000` | fails after 2.3 s with exit status 1 (it used to run until killed) |
| CLIENT_SYNC flood for 8 s | 4 KB of stderr (131 MB before) |
| I/Q flood | 8 overflow lines (40873 and 61301 before) |
| SIGTERM during a stalled handshake, `timeout=60000` | exit 1 after 47 to 134 ms (the unmodified build waited 28 s) |
| 6000 mutated WAV headers (RIFF, RIFX, Wave64, extensible) through the binary, ASan+UBSan | 0 reports, 0 hangs, exit 0 or 1 only |
| IMA ADPCM, MS ADPCM, A-law, MP3-in-WAV, mono and 6-channel WAV | rejected with a message before libsndfile opens the file |
| Full disk (1 MB image) with `-R`, `-F`, `-W`, `-G`, `-C`; `ulimit -f` | exit 1 with "write failed" (exit 0 before; silent for `-C`) |
| `-R existing.raw -c filename=/nonexistent` | exit 1, the file keeps its 5000 bytes |
| `-R - \| head -c 1000`, `-C - \| head -c 1000` | exit 1 with "Broken pipe" (141 before) |
| `2>&-`; stderr piped into a reader that exits, with file and SpyServer sources | exit 1, no `std::terminate` (134 before) |
| `--pl=0`, `-R x --pla 0`, `--quie`, `--wavf=`, `--modt=` | rejected; `x` is not created. The full names are accepted |
| Two SIGTERMs 0.1 to 0.3 s apart | exit 0, complete WAV and MP3 |
| Two SIGTERMs at least 1 s apart, stalled output FIFO | exit 143 |
| Mocks of librtlsdr and libairspy, ASan and TSan | device loss and read failure give exit 1 with a message (exit 0 before); a bad transfer length is recorded (an abort before); the early-failure check (L1) prints the full message in 30 of 30 runs with `--realtime` |
| `leaks --atExit`: normal runs, configuration errors, closed stderr, full disk, RTL-SDR mock failure, rejected options | 0 leaks |
| Hardening flags, instructions retired for 4 s of FM with `-E 36` | +0.2 percent; `HARDENING_STDLIB` +4.1 percent, so it is off by default |

**Live tests on SpyServer "server D"** (an Airspy HF+ at 384 kHz):

| Test | Result |
|------|--------|
| `blklen=65536` at 384 kHz, default build and ASan Release build | exit 0, 0 reports (an `assert()` abort and an ASan SEGV before the fix) |
| `srate=192000,blklen=65536` (the IF resampler doubles the block), both builds | exit 0, 0 reports |
| Merged build: normal run, one SIGTERM | exit 0, 0 dropped samples |
| Merged build: `-E 36`, and `-E 36` with `blklen=65536` | exit 0 |
| Merged build: `-C`, two SIGTERMs 0.3 s apart | exit 0, complete MP3 of 5.9 s |
| Merged build: `-R` to a FIFO that is never read, SIGTERM, then SIGTERM 1.5 s later | RSS steady at about 25 MB, one overflow line, exit 143 |
| Merged build: `-R -` into `head -c 100000` | "write failed (System error : Broken pipe.)", exit 1 |

**Not tested:**

- Real Airspy, Airspy HF+ and RTL-SDR devices. The device paths of L2, L7, the callback bounds and V1 were tested with mocks or reviewed by reading. Airspy HF+ has no mock.
- PortAudio output (`-P`), including the `add_paerror` and `Pa_Terminate()` changes, which were compiled and reviewed by reading.
- Linux and GCC, including the `-Wl,-z,relro,-z,now` flag.
- A connect that blocks, for L11. Only the handshake cancel was tested; a connect to 127.0.0.1 completes at once.
- A mid-run `-T` write error. Only the check at close was tested, with a closed stdout.
- A failed `std::thread` construction, and a stuck writer in `SpyServerSource::stop()`.
- Whether the changed `-E 36` output on the three recordings sounds better or worse.

## Follow-up: stricter WAV header check

An automated security review of the commit reported that `check_wav_format_tag()` and libsndfile could find different fmt chunks in the same file. A cpp-expert agent compared the walk with the header parser of libsndfile 1.2.2 (`src/wav.c`, `src/w64.c`, `src/wavlike.c`) and tested crafted files.

**Differences confirmed with crafted files** (the old check accepted the file, and libsndfile set up the IMA ADPCM decoder):

- **RIFX:** a chunk ID that is not printable at an unaligned position. libsndfile steps back 3 bytes and parses again, and finds a hidden IMA fmt chunk.
- **RIFF:** a `fact` chunk shorter than 4 bytes. libsndfile always reads 4 bytes and lands on a hidden IMA fmt chunk.
- **Wave64:** libsndfile uses the last fmt chunk, not the first.
- **Wave64:** libsndfile compares a weak hash of each GUID, so a chunk with another GUID can be its fmt chunk.
- **Wave64:** after the data chunk, libsndfile skips 24 bytes too many and can land on a fmt chunk.

Odd chunk sizes are padded to even by libsndfile 1.2.2, as the old walk did, so that rule caused no difference.

**New rules** (`sfmbase/FileSource.cpp`):

- **RIFF and RIFX, before the fmt chunk:** reject a chunk ID that is not 4 printable ASCII characters, an odd size, a size of 2^31 or more, a `fact` chunk shorter than 4 bytes, a `LIST` chunk that is not a plain `INFO` list, and the chunks that libsndfile parses in its own way (`RIFF`, `RIFX`, `data`, `PEAK`, `cue `, `smpl`, `acid`, `INFO`, `cart`).
- **Wave64:** reject a size that is not a multiple of 8, a second fmt chunk, a GUID that has the hash of a chunk libsndfile handles but is not that chunk's GUID, a `fact` chunk other than 32 bytes, and any chunk after the data chunk.

**Files that libsndfile accepts but the check now rejects:** an odd-sized chunk or one of the listed chunks before the fmt chunk, a Wave64 file with a chunk after the data chunk, and a Wave64 fmt chunk of 18 bytes. None of the test files has such a layout.

**Tests:**

- No warnings in the Release and ASan+UBSan builds.
- 21/21 outputs (7 test files in fm, am and nbfm) byte-identical to `dd1f342`; 6/6 under ASan, with no reports.
- About 44 crafted hostile files rejected before `sf_open_fd()`. A RIFF file with two fmt chunks (PCM first) passes the check; libsndfile uses the first one and then fails to open the file.
- 13 valid layouts still accepted, including `LIST`/INFO, `JUNK`, `bext`, `fact` and `auxi` before the fmt chunk, RIFX, float and Wave64.
- A property fuzz of about 1.23 million generated headers: libsndfile never read a format tag other than PCM, float or EXTENSIBLE in a file the check accepted. The old check failed on 55 of 60,000 such files.

**Remaining issue:** a `LIST` chunk after the fmt chunk, before or after the data chunk, can make libsndfile 1.2.2 loop forever inside `sf_open_fd()`. The cause is a sub-chunk whose size is close to 2^32: libsndfile's bounds check wraps around in 32 bits, and the skip that follows moves the read position backward. The loop is endless when the backward jump lands on the start of an earlier sub-chunk. Whether it does depends on the file contents, not on a fixed range of sizes; for example, 0xFFFFFFF3, 0xFFFFFFF4, 0xFFFFFFF7, 0xFFFFFFF8 and 0xFFFFFFE8 hang in the test files, while most values between them do not. This check did not look past the fmt chunk. Upstream master has the same bug (libsndfile issue #1118; the fix in pull request #1211 is not merged). Fixed by the next follow-up, "LIST chunks after the fmt chunk".

**Version:** the rules follow libsndfile 1.2.2. Other versions, including 1.1.x, which CMake accepts, have not been checked.

## Follow-up: LIST chunks after the fmt chunk

The investigation is in doc/LIBSNDFILE_20261213.md. Root cause in libsndfile 1.2.2 and in master `396a715`: in the default case of `wavlike_subchunk_parse()` (`src/wavlike.c`), the check `bytesread + chunk_size > chunk_length` wraps in `uint32_t`. The skip passes the size through an `int` in `psf_binheader_readf()`, so a padded size of 2^32 - k moves the read position back k bytes. If it lands on an earlier sub-chunk, the parse never ends. The top-level chunk loop in `src/wav.c` cannot loop this way, because it stops when a chunk size is at least the file size.

**Signals:** the first SIGINT, SIGQUIT or SIGTERM only sets `stop_flag`, which libsndfile never reads. A second signal sent 1 s or more after the first ends the process with status 128 + signal, as designed. An earlier test that seemed to need SIGKILL had sent only one SIGTERM.

**New rules** (`sfmbase/FileSource.cpp`, RIFF and RIFX only):

- **The walk continues past the fmt chunk and past the data chunk.** It follows libsndfile 1.2.2:
  - odd sizes are padded;
  - the data length is clamped to the file;
  - the same stop conditions are used: a chunk size at least the file size, a zero marker, an unknown chunk with size 0xffff0000 or more, an ID3 trailer, and a non-printable ID at an aligned position;
  - the 3-byte step back after a non-printable ID at an unaligned position is copied.
- **Each `LIST` or `INFO` chunk is checked by a copy of the sub-chunk loop of `wavlike_subchunk_parse()`.** A sub-chunk of unknown type is rejected when its padded size, computed in 64 bits, is larger than the rest of the chunk. This is the rule of pull request #1211.
  - The named `INFO` sub-chunks, `labl`, `DISP`, `ltxt` and `note` follow libsndfile's own limits, so long comments are still accepted.
  - A `LIST` chunk with an `exif` sub-chunk is rejected, because libsndfile's `exif` parser was not reviewed.
- **Chunks that libsndfile reads field by field** (`fact`, `cue `, `smpl`, `acid`, a `bext` of 602 bytes or more, a `cart` of 2048 bytes or more) must lie within the file and hold the fields libsndfile reads.
- **Rejected outright:**
  - `RIFF` or `RIFX` after the fmt chunk;
  - more than 256 chunks after the fmt chunk;
  - in a RIFX file, `cue ` and a `cart` of 2048 bytes or more, which switch libsndfile to little-endian reads for the rest of the header.
- **Wave64 is unchanged.** libsndfile only logs its `list` chunks, and the check already rejects any chunk after the data chunk. RF64 is rejected before libsndfile opens the file.

**Files that libsndfile opens but the check now rejects:** all of these are corrupt or unusual.

- A `LIST` sub-chunk larger than the rest of its chunk, which libsndfile skips as "too big".
- A `LIST` chunk with an `exif` sub-chunk, or with a sub-chunk header cut off by the end of the file.
- `fact`, `smpl` or `acid` chunks that are too short.
- A `cue ` chunk shorter than its point count.
- A field-by-field chunk that extends past the end of the file.
- 5 to 7 stray bytes at the end of the file.
- In a file larger than 2 GiB, a skipped chunk of 2^31 bytes or more.

**Tests:**

- No warnings in the Release and ASan+UBSan builds.
- 21/21 outputs (7 test files in fm, am and nbfm) byte-identical to `f27285d`; 9/9 under ASan, with no reports.
- 108 test files: the hang files and hand-made files, the earlier crafted sets, and 34 generated valid layouts.
  - Every file that hangs libsndfile is rejected.
  - The 44 earlier crafted files give the same results as `f27285d`.
  - 32 valid layouts are still accepted. These include `LIST`/INFO before and after the data chunk; `LIST` adtl with `labl`, `note` and `ltxt`; `JUNK`, `bext`, `fact`, `cue `, `smpl`, `inst`, `PEAK`, `acid`, `cart` and `PAD ` after the fmt chunk; odd data chunks; data sizes of 0 and 0xFFFFFFFF; RIFX; trailing zeros and an ID3 trailer.
  - The other 2 generated files fail for other reasons: one is malformed, and libsndfile rejects it too; the other is mono.
- A property fuzz with a 1 s hang limit on `sf_open_fd()` in a child process, over 300,000 generated headers:
  - 143,180 headers were accepted, and none of them hung libsndfile, set up a codec, or contained a `LIST` chunk the walk had missed.
  - On the first 40,000 of these headers, the `f27285d` check accepted 1,511 that hang libsndfile.

**Not tested:** files larger than 2 GiB; exact offsets of chunks other than `LIST` against libsndfile (the fuzz compares hangs, codec setup and the `LIST` chunks found); libsndfile versions other than 1.2.2 and master `396a715`.
