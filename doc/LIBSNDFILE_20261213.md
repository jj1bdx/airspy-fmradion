# libsndfile: hang on a hostile `LIST` sub-chunk size (2026-12-13)

This report covers the issue left open by commit `f27285d` ("FileSource: make
the WAV header check follow libsndfile 1.2.2"). A WAV file with a crafted
`LIST` chunk after the `fmt ` chunk makes `sf_open_fd()` spin forever.

## Summary

- **Where:** `wavlike_subchunk_parse()` in libsndfile `src/wavlike.c`, the
  `default:` case for unknown sub-chunks of a `LIST` or `INFO` chunk.
- **Cause:** a 32-bit overflow. The bounds check `bytesread + chunk_size > chunk_length`
  wraps around. Then the skip is passed through an `int` inside
  `psf_binheader_readf()`, so it becomes a negative number. The read position
  moves backward, `bytesread` goes back to an earlier value, and the loop
  parses the same sub-chunks again without end.
- **Effect:** one CPU core runs at 100 % inside `sf_open_fd()` on the main
  thread. Memory does not grow: RSS stayed at 16928 KB from 1 s to 6 s.
- **Versions:** libsndfile 1.2.2 (Homebrew `1.2.2_1`) and upstream master
  `396a715` (fetched 2026-12-13) both hang on the same files.
- **Upstream status:** reported as libsndfile issue #1118 (open since
  2026-03-31). Pull request #1211 fixes it and has been open, not merged,
  since 2026-11-03. No libsndfile release contains the fix.
- **airspy-fmradion:**
  - The pre-open check in `sfmbase/FileSource.cpp` rejects such a `LIST`
    chunk when it comes before `fmt `.
  - It does not look at chunks after `fmt `, so a file with the hostile
    `LIST` after `fmt `, before or after the data chunk, reaches libsndfile
    and hangs.
  - A second termination signal sent at least 1 s after the first ends the
    process with status 143, as designed.
- **The earlier "only SIGKILL stopped it" result** came from the test
  harness, not from a bug. It used `timeout 8`, which sends only one
  SIGTERM; the harness then sent SIGKILL. The first signal only sets
  `stop_flag`, which a thread stuck inside libsndfile never reads.

## Root cause

libsndfile 1.2.2, `src/wavlike.c:1087-1098`:

```c
default :
        bytesread += psf_binheader_readf (psf, "4", &chunk_size) ;
        chunk_size += (chunk_size & 1) ;
        if (bytesread + chunk_size > chunk_length)
        {       psf_log_printf (psf, "  *** %M : %u (too big)\n", chunk, chunk_size) ;
                goto cleanup_subchunk_parse ;
                }
        else
        {       psf_log_printf (psf, "    %M : %u\n", chunk, chunk_size) ;
                bytesread += psf_binheader_readf (psf, "j", chunk_size) ;
                } ;
        break ;
```

`bytesread`, `chunk_size` and `chunk_length` are all `uint32_t`.

The `'j'` (relative seek) case in `psf_binheader_readf()`, `src/common.c:1152-1156`:

```c
case 'j' :      /* Seek to position from current position. */
        count = va_arg (argptr, size_t) ;
        header_seek (psf, count, SEEK_CUR) ;
        byte_count += count ;
        break ;
```

Here `count` and `byte_count` are `int`, and the function returns `int`.

Step by step, for a sub-chunk whose padded size is `2^32 - k`:

1. The marker and size have been read, so `bytesread` is some value `B`.
2. `B + (2^32 - k)` wraps to `B - k`. If `k <= B`, this is at most
   `chunk_length`, so the check passes.
3. The size `2^32 - k` is truncated to the `int` `-k`. `header_seek()` moves
   the read position back `k` bytes.
4. The function returns `-k`. `bytesread` becomes `B - k`.
5. The loop condition `bytesread < chunk_length` still holds, and parsing
   continues `k` bytes earlier.

If the new position is the start of an earlier sub-chunk, the parser reaches
the same state again and loops forever. If the new position falls inside a
sub-chunk, the bytes there are read as a marker and a size. That usually
gives a "too big" size, which ends the parse; whether it does depends on
the file contents.

Other places that were checked:

- **The top-level chunk loop in `wav.c`** has the same kind of skip
  (`psf_binheader_readf (psf, "j", chunk_size)` for `JUNK`, `PAD `, unknown
  printable IDs and others). After the `switch` it stops parsing when
  `chunk_size >= psf->filelength` (`wav.c:650`). A wrapped backward skip
  there therefore ends the parser instead of looping.
- **The named INFO sub-chunks** (`ISFT`, `INAM`, ...), `labl`, `DISP`,
  `ltxt` and `note` check `chunk_size >= sizeof (buffer)` (2048) first, so
  a huge size takes the "too big" path.
- **`exif_subchunk_parse()`:** its `olym` case checks `dword > length`
  before the sum. Its other cases were not audited.
- **RF64:** `rf64.c:281` calls the same function. The upstream issue
  confirms the hang through the RF64 path on master. airspy-fmradion
  rejects RF64/BW64 before libsndfile opens the file
  (`FileSource.cpp:594-599`), so this path does not matter here.

## Which sizes hang

### The sample from the fuzz run

The sample is `hang_list_after_fmt.wav`. Its `LIST` body is:

- `INFO`;
- `ABCD` with a 32-bit size;
- 8 more bytes.

So `B` is 12 when the skip runs. The size field at file offset 0x34 was
patched with each value below, and the file was opened with `sfview`
(`sf_open_fd()` only) under `gtimeout -s KILL 2`:

| Size | Padded | Backward jump `k` | Lands on | Result |
|---|---|---|---|---|
| 0xFFFFFFE0 to 0xFFFFFFF2 | | more than 12, or misaligned | | opens (exit 0) |
| 0xFFFFFFF3, 0xFFFFFFF4 | 0xFFFFFFF4 | 12 | `INFO` | **hang** |
| 0xFFFFFFF5, 0xFFFFFFF6 | 0xFFFFFFF6 | 10 | inside `INFO` | opens |
| 0xFFFFFFF7, 0xFFFFFFF8 | 0xFFFFFFF8 | 8 | `ABCD` | **hang** |
| 0xFFFFFFF9 to 0xFFFFFFFE | | 6, 4, 2 | inside a sub-chunk | opens |
| 0xFFFFFFFF | 0 | none (the padding wraps the size to 0) | | opens |

### Hand-built files

These are 16-bit stereo 48 kHz PCM files with the `LIST` body: `INFO`,
`ISFT` (4 bytes, `abc\0`), `ABCD` with size `2^32 - k`, then 8 filler bytes.
Here `B` is 24.

| `k` | Lands on | `LIST` before `data` | `LIST` after `data` |
|---|---|---|---|
| 4 | `ABCD` size field | opens | opens |
| 8 | `ABCD` | **hang** | **hang** |
| 12 | `abc\0` | opens | opens |
| 16 | `ISFT` size field | opens | opens |
| 20 | `ISFT` | **hang** | **hang** |
| 24 | `INFO` | **hang** | **hang** |
| control (`ABCD` size 8) | | opens | |

The `LIST` chunk after `data` hangs too: libsndfile seeks past the data of a
seekable file and keeps parsing chunks (`wav.c:438-446`).

Libsndfile master `396a715`, built as a static library in the scratchpad,
gave the same result for every file in both tables. It also hangs on the
file with the `LIST` chunk moved before `fmt `.

The range "0xFFFFFFF4 to 0xFFFFFFFC" in the earlier notes is therefore not
exact. The hang needs two things:

- the padded size is `2^32 - k` with `k` no larger than the bytes already
  read in the `LIST` chunk;
- the jump lands on a sub-chunk boundary, or on bytes that parse back into
  the same state.

A long `LIST` chunk allows larger jumps.

## Behavior in airspy-fmradion (build/ at `f27285d`)

| File | Result |
|---|---|
| Hostile `LIST` before `fmt ` (`list_before_fmt.wav`) | Rejected before libsndfile: `unsupported WAV file: a LIST chunk before the fmt chunk is not a plain INFO list`, exit 1 |
| Hostile `LIST` after `fmt `, before `data` (`before_data_k24.wav`) | Hangs in `FileSource::configure()` (state `RN`, 100 % CPU) |
| Hostile `LIST` after `data` (`after_data_k8.wav`) | Hangs the same way |
| Fuzz sample `hang_list_after_fmt.wav` | Hangs the same way |

The stack of the hung `sfview`, taken with `sample`, is:
`psf_open_file` → `wav_open` → `wavlike_subchunk_parse` →
`psf_binheader_readf` / `header_read` / `psf_log_printf`. All reads come from
the header cache; no file I/O happens while it loops.

### Signals

The signal thread (`main.cpp:399-440`) is started before the source is
configured (`main.cpp:591-605` against `main.cpp:911`).

- **First SIGINT, SIGQUIT or SIGTERM:** prints "Stopping by getting signal"
  and sets `stop_flag`. libsndfile never checks it, so the open keeps
  spinning.
- **A second signal within 1 s of the first** is ignored on purpose
  (`second_signal_grace_ns`).
- **A second signal 1 s or more after the first** prints
  "Second termination signal: exiting without cleanup" and calls
  `_exit(128 + signum)`.

In the test, a second SIGTERM sent 1.5 s or 2 s after the first ended each
hung run with exit status 143. A user who presses Ctrl-C twice, more than
1 s apart, gets out. With a single `timeout`/`kill`, or with two signals less
than 1 s apart, the process keeps running.

## Options for airspy-fmradion

### A. Extend the pre-open check to every `LIST`/`INFO` chunk (recommended)

How it would work:

- Walk the top-level chunks of RIFF/RIFX files past `fmt ` and past `data`,
  following libsndfile 1.2.2's rules. The relevant rules are:
  - odd-size padding;
  - the stop at `chunk_size >= filelength`;
  - continuing after `data` at `dataoffset + datalength + (size & 1)`, with
    `datalength` clamped to the file.
- For each `LIST` or `INFO` chunk, simulate `wavlike_subchunk_parse()`:
  - `adtl` and `INFO` are bare 4-byte markers;
  - `data`, a zero marker, `DISP`, `ltxt` and `note` end the parse;
  - `labl` reads its size and the mark ID.
- Reject the file when a sub-chunk's padded size is larger than the bytes
  left in the `LIST` chunk, computed in 64 bits.

The 64-bit check is the same as the one in upstream PR #1211. Libsndfile with
that fix skips such a sub-chunk as "too big"; airspy-fmradion would refuse
the file instead, which is the rule the check already uses for malformed
headers before `fmt `.

| Pros | Cons |
|---|---|
| Fits the existing design: the check already models 1.2.2 up to `fmt `. | The walk past `data` must land on the same offsets as libsndfile, or a hostile `LIST` can hide behind a chunk the two parsers read differently. |
| Valid `LIST adtl`/`labl` chunks after `data`, as audio editors write for markers, stay accepted. | `exif` inside a `LIST` has its own parser; the simplest safe rule is to reject `exif` after `fmt `. |
| No threads, processes or timeouts. | Like the rest of the check, it is tied to 1.2.2. |

Validation: extend the existing property fuzz harness
(`fmtck/tools/fuzz.cpp` with `sfview`). Add a hang oracle (open under a
1 s limit) and generate chunks after `fmt ` and after `data`. The property is
that no file accepted by the check hangs or sets up a codec. The earlier run
already found 4 accepted files that hang; the new check should bring that
to 0. Byte identity on `test-files/` should be checked as before.

### B. Make the open interruptible by one signal

How it would work: run `sf_open_fd()` in a worker thread, and have
`configure()` wait for it while it checks `stop_flag`. If the flag is set,
print an error and `_exit(1)`. A thread stuck in libsndfile cannot be
cancelled or joined, so a normal return is not possible.

- **Pros:** one Ctrl-C works for any libsndfile parser hang in any version.
- **Cons:**
  - It does not stop the hang: unattended runs still spin until a signal
    or a time limit.
  - It adds a thread to the open path.

A time limit on the wait could end unattended runs. Any limit needs a value
that a slow file system never reaches; 5 s would be safe.

### C. Pre-open in a child process

How it would work: `fork()`, call `sf_open_fd()` and `sf_close()` in the
child, and wait with a time limit in the parent. If the child does not
finish, kill it and refuse the file.

- **Pros:** catches every hang or crash in libsndfile's header parser, in
  any version.
- **Cons:**
  - Forks a multi-threaded process; the signal thread already exists.
  - Opens every file twice.
  - Is the most code of the three options.

### D. Wait for upstream

Keep the known-issue note until a libsndfile release with PR #1211 (or
another fix for issue #1118) reaches Homebrew and the Linux distributions.
Then retest with the files above.

### Recommendation

Choose **A**, since the check already models libsndfile 1.2.2. Validate it
with the fuzz harness and a hang oracle. **B** without a time limit is a
small addition if one Ctrl-C should be enough to get out of any hang. When
a fixed libsndfile release ships, rerun `lh/sweep.sh` and the `lh/gen/`
files against it; the rule from A can stay, because it only refuses
malformed files.

## Docs that do not match these results

- `doc/FIXES_CODEREVIEW_20261213.md:300` says the hang needs "a sub-chunk
  size from 0xFFFFFFF4 to 0xFFFFFFFC". As shown above, it depends on where
  the backward jump lands: 0xFFFFFFF3 and 0xFFFFFFF7 also hang, most values
  in that range do not, and longer `LIST` chunks allow smaller sizes such as
  0xFFFFFFE8. The same sentence says the `LIST` chunk is after the `fmt `
  chunk; it can also be after the `data` chunk.
- The `CHANGES.md` known issue (line 39) says "after the `fmt ` chunk",
  which also covers chunks after `data`. It is correct.
- No committed doc repeats the "only SIGKILL stopped it" claim. The
  `--help` text (`main.cpp:199`) describes the second-signal exit correctly.

## Test material

All paths are in the session scratchpad
`/private/tmp/claude-501/-Users-kenji-src-airspy-fmradion/bac759f1-4b52-4754-8fff-35af5f4f6303/scratchpad/`:

- `fmtck/hang_list_after_fmt.wav`: the fuzz sample.
- `fmtck/src/libsndfile/`: libsndfile source at tag `1.2.2`, with upstream
  `master` fetched as `origin/master`.
- `fmtck/tools/sfview.c`, `fmtck/tools/sfview`: open-only test program,
  linked against Homebrew libsndfile 1.2.2.
- `lh/sweep.sh`: patches the size field of the fuzz sample and runs
  `sfview` (first table).
- `lh/mk.sh`, `lh/gen/*.wav`: the hand-built files (second table) and
  `list_before_fmt.wav`.
- `lh/sf-master/`, `lh/sf-master-build/libsndfile.a`, `lh/sfview-master`:
  the master build used for the cross-check.
- `lh/fm_*.log`, `lh/run1.log`: airspy-fmradion runs with two spaced
  SIGTERMs.

The scratchpad is temporary; copy the files above elsewhere if they are
needed later.

## Sources

- libsndfile issue #1118, "`sf_open()` hangs on a malformed WAV `INFO`
  chunk": https://github.com/libsndfile/libsndfile/issues/1118
- libsndfile pull request #1211, "wavlike: Fix hang on oversized LIST
  sub-chunk": https://github.com/libsndfile/libsndfile/pull/1211
- libsndfile issue #873, "WAV: Check chunk boundary while parsing LIST
  subchunks": https://github.com/libsndfile/libsndfile/issues/873
- CVE-2026-109828 (a different bug in the same function, uninitialized
  memory): https://app.opencve.io/cve/CVE-2026-109828

## Follow-up: option A implemented (same day)

A cpp-expert agent implemented option A in `sfmbase/FileSource.cpp` (about
370 lines added, before-fmt logic unchanged). The rules and test results are
recorded in `doc/FIXES_CODEREVIEW_20261213.md`, section "Follow-up: LIST
chunks after the fmt chunk". In short:

- The RIFF/RIFX walk now continues past `fmt ` and past `data` with
  libsndfile 1.2.2's padding, clamping and stop rules. Each `LIST`/`INFO`
  chunk goes through a copy of the `wavlike_subchunk_parse()` loop. A
  sub-chunk larger than the rest of the chunk (64-bit sum) is rejected, and
  so is `exif`.
- The fuzz sample and the `lh/gen` files that hang `sfview` are all rejected:
  `unsupported WAV file: a sub-chunk of a LIST chunk after the fmt chunk is
  larger than the rest of the chunk`. `control_ok.wav` runs normally.
- The k4/k12/k16 files, which libsndfile opens, are now refused too, by the
  64-bit rule.
- Fuzz with a 1 s hang oracle, 300,000 headers: 143,180 accepted, 0 of them
  hang. The `f27285d` check accepted 1,511 hanging headers out of the first
  40,000.
- 21/21 test outputs byte-identical to `f27285d`; 32 of 34 generated valid
  layouts accepted (the other two are a malformed file and a mono file).
- Test material: scratchpad `lst/` (harness in `lst/tools/`, valid layouts in
  `lst/valid/`, hand-made files in `lst/hand/`).
