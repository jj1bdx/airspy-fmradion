# Fixes for the code review of 2026-12-12

**Date:** 2026-12-12
**Base:** branch `dev` at `af4e71c`
**Scope:** fixes for the findings H1, M1-M6 and L1-L10 of the code review of
2026-12-12 (doc/CODEREVIEW_20261212.md), and for the inconsistencies between the documentation and the code
that the review listed. cpp-expert agents analyzed each item, proposed the
patches, and verified the combined change under sanitizers.

## Summary

| ID | Severity | File(s) | Fix |
|----|----------|---------|-----|
| H1 | High | `sfmbase/AirspySource.cpp`, `sfmbase/AirspyHFSource.cpp` | `run()` calls `m_buf->push_end()` when it ends, and records a failure when the device stops streaming without a stop request or when the start call fails |
| M1 | Medium | `include/DataBuffer.h`, `main.cpp`, `sfmbase/FileSource.cpp`, `sfmbase/SpyServerSource.cpp` | The main loop pulls with `pull(stop_flag)`, which checks the stop flag every 100 ms. A second termination signal forces an exit. FileSource accepts only regular files. SpyServer fails when no I/Q samples arrive for `timeout` ms |
| M2 | Medium | `sfmbase/AudioOutput.cpp` | `SFC_SET_CLIPPING` is set on libsndfile output, so integer output saturates instead of wrapping. PortAudio output is limited to [-1, 1] |
| M3 | Medium | `sfmbase/IfSimpleAgc.cpp`, `include/IfSimpleAgc.h`, `include/Utility.h` | The IF AGC replaces a sample with non-finite power by zero and has a gain floor of 1e-6. `remove_nans` also replaces infinities |
| M4 | Medium | `sfmbase/FileSource.cpp`, `README.md` | Without `raw`, the input must start with a RIFF/RIFX `WAVE` or Wave64 signature before libsndfile parses it. The README says input files must be trusted |
| M5 | Medium | `main.cpp`, `sfmbase/AirspySource.cpp`, `sfmbase/AirspyHFSource.cpp` | `source_buffer` is declared before the source, so it outlives it. Both Airspy destructors call an idempotent `stop()` |
| M6 | Medium | `CMakeLists.txt`, `cmake/git.c.in` | The git version library is built from a project template without the author name, the e-mail address and the commit message. New option `STRIP_BUILD_PATHS` maps the source directory to `.` |
| L1 | Low | `include/DataBuffer.h` | A byte cap of 128 MiB is added to the cap of 1024 blocks |
| L2 | Low | `sfmbase/RtlSdrSource.cpp`, `include/RtlSdrSource.h` | `stop()` repeats `rtlsdr_cancel_async()` every 5 ms until `run()` has returned |
| L3 | Low | `sfmbase/AirspySource.cpp`, `sfmbase/AirspyHFSource.cpp` | Only `run()` calls `airspy_stop_rx()` and `airspyhf_stop()`. `stop()` sets a per-instance stop request and joins |
| L4 | Low | `include/Source.h`, the three device sources | Source-thread failures go through `fail_from_thread()` (an atomic claim, the message, then an atomic flag). `stop()` moves the message into `m_error` after the join |
| L5 | Low | the three device sources | Each `rx_callback` catches exceptions, records the failure, and ends the stream |
| L6 | Low | `sfmbase/AudioOutput.cpp`, `main.cpp` | The second `close()` after a failed `sf_open_fd()` is removed. A failed `sf_close()` is reported, and the exit status is then 1 |
| L7 | Low | `sfmbase/FileSource.cpp`, `sfmbase/RtlSdrSource.cpp` | Every configuration failure sets `m_error` |
| L8 | Low | `sfmbase/FileSource.cpp` | Negative `srate` and `freq`, and `srate=0`, are rejected |
| L9 | Low | none | Not changed; see below |
| L10 | Low | `CMakeLists.txt`, `main.cpp`, `sfmbase/IfResampler.cpp` | `-Wextra` is on, and `-D_FORTIFY_SOURCE=2` is on for optimized builds. The two new warnings are fixed |

## H1: Airspy sources and the end of the stream

`AirspySource::run()` and `AirspyHFSource::run()` now end with
`self->m_buf->push_end()`, as `RtlSdrSource`, `FileSource` and
`SpyServerSource` already did. When a device is unplugged or stalls, the
main loop sees the end marker and leaves. `stop()` then collects the error,
and main prints `ERROR: source: Airspy: the device stopped streaming` (or
`Airspy HF: ...`) and exits with status 1.

`run()` tells a requested stop from a lost device. The poll loop ends on the
caller's `stop_flag`, on the new per-instance `m_stop_request`, or on a
recorded callback failure. If none of these is set when streaming ends, the
device was lost. A failed `airspy_start_rx()` or `airspyhf_start()` is now
also recorded as a failure. Before, it was only printed, and main then
waited in `pull()` forever.

## M1: termination signals and a blocked main thread

- **Timed pull.** `DataBuffer::pull(const std::atomic_bool &stop)` waits on
  the condition variable in slices of 100 ms. It returns an empty vector
  only on the end marker or on `stop`, never on a plain timeout, so the
  block counter and the status cadence do not change. A block that is
  already queued is returned even if `stop` is set. The main loop uses this
  overload. The old `pull()` remains.
- **Second signal.** `process_signals()` counts SIGINT, SIGQUIT and SIGTERM
  in a separate counter, not `stop_flag`, because `stop_flag` is also set by
  the end of the stream and by write errors. On the second signal it writes
  `Second termination signal: exiting without cleanup` with `write(2)` and
  calls `_exit(128 + signum)`, which gives 130 for SIGINT and 143 for
  SIGTERM. Destructors do not run, so a WAV or RF64 file may lack its final
  header update and an MP3 file its last frames.
- **Regular files only.** `FileSource` opens the file with
  `open(O_RDONLY | O_NONBLOCK)`, checks `S_ISREG` with `fstat()` on that
  descriptor, and passes it to `sf_open_fd(..., SF_TRUE)`. A FIFO without a
  writer is rejected at once instead of blocking `open(2)`. A pipe or a
  device can no longer stall `sf_read_float()` and hang `stop()` in
  `join()`.
- **SpyServer I/Q deadline.** Every message resets the read timeout of
  `TcpClient`. `receive_loop()` now also tracks the time of the last I/Q
  message that carried samples. It fails with `SpyServer: no IQ samples from
  the server for N ms` when none arrived within `timeout`, even if PONG,
  CLIENT_SYNC or empty I/Q messages keep arriving. The clock restarts after
  `settle()`. The hint for `format=float` and `format=int24` is shown when
  no samples have arrived at all.

The other places where main can block are covered by the second signal:
`Pa_WriteStream()` on a stalled audio device, a write to a stdout pipe
whose reader stalls, and `stop()` joining an Airspy `run()` stuck in a USB
call. `getaddrinfo()` during the SpyServer configuration is still not
interruptible by the first signal.

## M2: clipping of integer output

`SndfileOutput` calls `sf_command(m_sndfile, SFC_SET_CLIPPING, NULL,
SF_TRUE)` after the file is opened. Before, libsndfile wrapped values beyond
full scale: 1.5 became -16386. Now integer output saturates at 32767 and
-32768. libsndfile ignores the setting for float output, so `-F` and `-G`
are not changed. MP3 output was not affected, because the decoder
saturates.

The PortAudio stream uses `paFloat32` with `paClipOff`. `PortAudioOutput::
write()` now limits the samples to [-1, 1] while copying them. A NaN passes
through unchanged; M3 keeps NaN out of the decoders.

## M3: NaN and Inf input

- `IfSimpleAgc::process()` replaces a sample whose power `std::norm(x)` is
  not finite (NaN, Inf, or a magnitude above about 1.8e19) with zero and
  leaves the gain unchanged. If the power of the gained sample overflows,
  the output is zero and the AGC attacks. The gain has a new floor,
  `min_gain = 1e-6`, so it cannot reach the denormal range.
- `Utility::remove_nans()` tests `!std::isfinite(v)`, as its comment says.
  Clang vectorizes both versions, and the new test is not slower.
- The IF AGC runs right after the IF filter in both the AM-family and the FM
  decoders, so it is the single place where non-finite input is stopped.
  FileSource and SpyServerSource do not sanitize the samples.
- The multipath filter detects divergence with a limit on its output and
  error, not with a NaN test, so it is not affected.

## M4: input files and libsndfile

Without `raw`, `FileSource` reads the first 16 bytes with `pread()` and
accepts only `RIFF` or `RIFX` followed by `WAVE` at offset 8 (WAV and
WAVE_FORMAT_EXTENSIBLE), or the Wave64 GUID. Other containers (AIFF, AU,
IRCAM, MAT4, Ogg, FLAC and the rest) are rejected before libsndfile's format
detection runs. RF64 and BW64 get their own message; RF64 was already
rejected after parsing, and libsndfile 1.2.2 does not read BW64. Raw input
is opened as `SF_FORMAT_RAW` and is not parsed.

A crafted WAV file can still reach the WAV parser of libsndfile 1.2.2. The
README now says that input files must come from trusted sources. Updating
libsndfile when a fixed release appears remains open.

## M5: lifetimes on an exception path

- `DataBuffer<IQSample> source_buffer` is declared before `up_srcsdr` in
  `main()`. Locals are destroyed in reverse order, so the source and its
  thread go first.
- `AirspySource::~AirspySource()` and `AirspyHFSource::~AirspyHFSource()`
  call `stop()` before closing the device. `stop()` acts only while
  `m_thread` is set, the same as `RtlSdrSource::stop()`.

## M6: personal data and paths in the binary

`main.cpp` uses only `git::IsPopulated()`, `git::CommitSHA1()`,
`git::AnyUncommittedChanges()` and `git::Branch()`. The submodule's
`CMakeLists.txt` hardcodes its own template, so the top-level
`CMakeLists.txt` no longer calls `add_subdirectory()` on it. It sets
`PRE_CONFIGURE_FILE` to the new `cmake/git.c.in`, includes the submodule's
`git_watcher.cmake`, and builds the `cmake_git_version_tracking` library
itself. The new template returns empty strings for the author name, the
author e-mail address, the commit subject and the commit body. The
submodule is not modified, and `include/git.h` is unchanged.

The new option `-DSTRIP_BUILD_PATHS=ON` adds
`-ffile-prefix-map=<source dir>=.`, which removes the absolute paths that
fmt puts into the binary through `__FILE__`. It is off by default, because
a debugger then needs a source path substitution.

## L1-L10

- **L1.** `DataBuffer` keeps the byte size of each queued block and drops
  the oldest block while the queue holds more than 1024 blocks or more than
  128 MiB. The newest block is always kept. 128 MiB is 256 blocks, or about
  1.7 s, of Airspy R2 data at 10 MS/s; smaller blocks reach the block cap
  first. The earlier worst case was 512 MiB.
- **L2.** `RtlSdrSource::run()` sets `m_run_finished` as its last action on
  every path. `stop()` calls `rtlsdr_cancel_async()` every 5 ms until that
  flag is set, then joins. librtlsdr ignores a cancel that arrives before
  `rtlsdr_read_async()` is streaming, so a single cancel right after
  `start()` could be lost.
- **L3.** See H1. `stop()` sets `m_stop_request`, makes the last
  `ProducerPolicy::check()` while the library threads are alive, and joins.
  `run()` makes its own check and then stops streaming.
- **L4.** `Source` has `fail_from_thread()`, `thread_failed()` and
  `collect_thread_error()`. An `std::atomic_flag` gives the first caller the
  right to write the message; the release store of `m_thread_failed` then
  publishes it. On the Airspy sources, the library callback thread and
  `run()` can both fail at the same time. `operator bool` of the three
  device sources also checks `thread_failed()`. `m_error` is written by the
  main thread only.
- **L5.** `rx_callback()` of the Airspy, Airspy HF+ and RTL-SDR sources
  wraps the call of `callback()` in `try`/`catch`. A caught exception is
  recorded with `fail_from_thread()`. `run()` then ends the stream (the
  RTL-SDR callback also calls `rtlsdr_cancel_async()`), and main reports
  the error.
- **L6.** After a failed `sf_open_fd(..., SF_TRUE)`, libsndfile has already
  closed the descriptor, so `SndfileOutput` no longer closes it again.
  `output_close()` checks the return value of `sf_close()`. `main()` prints
  a close error and then exits with status 1.
- **L7.** The FileSource checks of `srate`, `freq`, `blklen` and `format`,
  the FileSource sub-type check, and the RTL-SDR `blklen` check now set
  `m_error`, so main prints `ERROR: configuration: <reason>` instead of an
  empty message.
- **L8.** FileSource rejects `srate` below 1 and `freq` below 0 before the
  cast to `uint32_t`. `freq=0` stays valid.
- **L9.** Not changed. An overall deadline over all the addresses of a host
  would make a host with an unreachable IPv6 address fail before its working
  IPv4 address is tried. Only the user's own `host=` value sets the number of
  addresses.
- **L10.** `CMAKE_CXX_FLAGS` includes `-Wextra`. `-U_FORTIFY_SOURCE
  -D_FORTIFY_SOURCE=2` is added when `OPTIMIZATION_FLAGS` contains
  `-O1`, `-O2`, `-O3` or `-Os`. The two new warnings were fixed: the unused
  `arg` of `process_signals()` and the unused `output_length_im` in
  `IfResampler.cpp`. `-ffast-math` is not used.

## Documentation fixes

- `README.md`: `-m devtype` is now `-m modtype`. The `-r` range says that
  the end points are excluded. `filename=` lists the `U8` WAV encoding and
  states the new input rules (regular files, the WAV family without `raw`,
  trusted sources). The SpyServer error note mentions the I/Q deadline.
- `main.cpp` usage: the WAV encodings line lists `U8`. "unsuppored" is now
  "unsupported" in two messages.
- Comments: `AmDecode.cpp` gives the filter rate as 48 kHz and says that
  the baseband level is measured before the DC block. The `output_rate`
  comment in `AudioResampler.h` and the return value comment of
  `FileSource::configure()` in `FileSource.h` are corrected. The
  copy-pasted "Airspy HF Rx" in `AirspySource.cpp` is now "Airspy Rx".
- `FileSource.cpp`: the unreachable `FormatType::Unknown` branch is
  removed.
- `doc/RTL_READ_ASYNC_20260713.md`: the `main.cpp` line numbers are updated,
  and a dated note describes the changes to the shutdown path.
- `.claude/skills/build/SKILL.md`: describes the new way the git version
  library is built.
- README item 4 of the review (`-C` writes "VBR -V 1") needed no change. The
  Xing header of an MP3 file written with `-C` has the quality value 90,
  which LAME writes for `-V 1`.

## Behavior changes

- `filename=` must name a regular file. A pipe, a FIFO, `/dev/stdin` from a
  pipe, or a device is rejected. Nothing in the documentation described
  pipe input.
- Without `raw`, only WAV and Wave64 files are accepted.
- A second termination signal ends the program at once.
- A SpyServer that sends messages without I/Q samples for `timeout` ms is an
  error.
- When an Airspy or Airspy HF+ device stops streaming, the program ends with
  status 1 instead of waiting forever.
- A failure to close the audio output file gives exit status 1.
- `-W` and `-R` output saturates at full scale.
- The source queue holds at most 128 MiB.
- Default builds use `-Wextra` and, when optimized, `_FORTIFY_SOURCE=2`.

## Tests

Apple clang on macOS. Scratch builds only; the repository `build/` was not
used.

| Test | Result |
|------|--------|
| Release build with `-Wextra` and `_FORTIFY_SOURCE`, an ASan+UBSan build, a TSan build, and a `STRIP_BUILD_PATHS=ON` build | 0 warnings |
| All seven files in `test-files/`, FM, release build | exit 0 |
| Three inputs x 8 modes x `-W`/`-G`/`-R`, ASan+UBSan | 72 of 72 runs exit 0, 0 sanitizer reports |
| 55 malformed and valid WAV, Wave64 and WAVE_FORMAT_EXTENSIBLE files, ASan | 0 sanitizer reports; the valid files load |
| AIFF, AU, MP3, random bytes, RF64, FIFO, `/dev/null`, `/dev/zero`, a directory | rejected with a message; the FIFO in under 0.3 s |
| One NaN at t = 1 s, `-G`, AM-family modes | NaN samples in the output: 95854 before, 0 after |
| 300 Inf samples, `-G` | FM: 191608 NaN samples before, 0 after; AM-family: 95999 before, 0 after |
| joakfm IQ file, `-m dsb`, `-W` | all 2075 samples above full scale saturated, 0 wrapped |
| Hostile SpyServer harness under ASan+UBSan and TSan: normal, PONG only, empty I/Q, silence, truncated body, stalled body, flood | 0 sanitizer reports; the expected messages; PONG only and empty I/Q fail after `timeout`; the flood queue stops at 256 blocks (128 MiB) |
| `DataBuffer` stress under TSan and ASan, including `pull(stop)` and the byte cap | 0 reports; a stalled `pull(stop)` returns within about 100 ms of the stop |
| One SIGTERM during a file run | exit 0, complete WAV output |
| Two SIGTERM with a stalled stdout reader | the first leaves the write blocked; the second exits with 143 |
| `leaks --atExit` | 0 leaks |
| `strings` on the release binary | no author name, e-mail address or commit message; the commit SHA1 and the branch are still printed at startup |

Not tested:

- The Airspy, Airspy HF+ and RTL-SDR paths (H1, L2, L3, L5), because no
  device was opened. They were compiled and reviewed by reading.
- PortAudio output (`-P`), including the new clamp.
- A Linux or GCC build with the new flags.
