---
name: build
description: Build airspy-fmradion with CMake — full clean build, incremental rebuild, optimization flags, MP3 feature requirement, submodule dependencies, and the submodule check. Use when compiling the project, editing CMakeLists.txt, or investigating build errors.
---

# Building airspy-fmradion

## Full clean build

```sh
/bin/rm -rf build
mkdir build
git submodule update --init --recursive
cmake -S . -B build
cmake --build build --target all
```

## Incremental build after changes

```sh
cmake --build build --target all
```

There are no automated tests; correctness is verified by running the binary
against an SDR device or file source.

## Submodule check

```sh
cmake --build build --target check_submodules
```

Fails when a submodule is not initialized, is not at its pinned commit, or
has local changes. It is not part of `all`. Configure runs the same check
and only warns; a missing submodule stops configure with an error. The check
is `cmake/CheckSubmodules.cmake`.

## Optimization constraints

**Never add `-ffast-math`** to `OPTIMIZATION_FLAGS` (see CLAUDE.md — it
silently breaks the multipath filter). The current flags are
`-O3 -ftree-vectorize`.

## Warnings, hardening and path stripping

- The compile flags include `-Wall -Wextra`. A build must have no warnings.
- Hardening flags: `-fstack-protector-strong`; `-U_FORTIFY_SOURCE
  -D_FORTIFY_SOURCE=2` (only when `OPTIMIZATION_FLAGS` has an `-O1`, `-O2`,
  `-O3` or `-Os` level); a position-independent executable
  (`CMAKE_POSITION_INDEPENDENT_CODE`); and on Linux (not Apple)
  `-Wl,-z,relro,-z,now` appended to `CMAKE_EXE_LINKER_FLAGS`.
- `-DHARDENING_STDLIB=ON` adds `-D_GLIBCXX_ASSERTIONS` and
  `-D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_FAST`. It is off by
  default. Measured on macOS (Apple clang, libc++, arm64)
  with FM `-E 36` on a 4 s I/Q file, median of 6 runs: 1.798 G instructions
  without the hardening flags, 1.802 G with them (+0.2 percent), and 1.872 G
  with `-DHARDENING_STDLIB=ON` (+4.1 percent over the baseline; user CPU time
  0.53, 0.51 and 0.56 s). User CPU time on a shared machine varied by
  a factor of 2, so use `/usr/bin/time -l` (instructions retired).
- `EXTRA_FLAGS` is the last item of `CMAKE_CXX_FLAGS`, so it can override the
  hardening flags (for example with `-fno-stack-protector`). Configure prints
  a warning when `EXTRA_FLAGS` or `EXTRA_LIBS` contains one of the common
  overrides. `CMAKE_CXX_FLAGS` given on the command line comes first and is
  kept.
- `-DSTRIP_BUILD_PATHS=ON` adds `-ffile-prefix-map=<source dir>=.` to remove
  the absolute source paths that `fmt` puts into the binary. It is off by
  default; a debugger then needs a source path substitution.
- Never add `-ffast-math` (see above).

## Sanitizer builds

A sanitizer must be in the compiler flags and in the link flags. Set all three
of `CMAKE_C_FLAGS`, `CMAKE_CXX_FLAGS` and `CMAKE_EXE_LINKER_FLAGS` (the
`cmake_git_version_tracking` library is C code; a link without the sanitizer
option fails or loses the runtime):

```sh
san="-fsanitize=address,undefined -fno-omit-frame-pointer -g"
cmake -S . -B build-asan -DCMAKE_C_FLAGS="$san" -DCMAKE_CXX_FLAGS="$san" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan --target all
```

`-DEXTRA_FLAGS="$san" -DEXTRA_LIBS=-fsanitize=address,undefined` works too, for
the C++ code only.

VOLK (`libvolk`) is used for vectorized float operations (e.g.,
`volk_32fc_s32f_atan2_32f` in `PhaseDiscriminator`, and the dot products
in the FIR filters and `MultipathFilter`). Run `volk_profile` once after
installation to generate device-optimized kernel selection.

## MP3 output and libsndfile

MP3 output (`-C` flag / `OutputMode::MP3_FMAUDIO`) is always compiled.
`CMakeLists.txt` requires libsndfile ≥ 1.1
(`pkg_check_modules(... sndfile>=1.1)`) and stops at configure time with an
older version. CMake 3.21 or later is required.

## Dependencies in git submodules

All three are git submodules at the repository root.

- `cmake-git-version-tracking` (jj1bdx fork) — only its `git_watcher.cmake`
  is used. The top-level `CMakeLists.txt` builds the static library that
  implements the functions declared in `include/git.h` (`git::CommitSHA1()`
  etc.) from the project template `cmake/git.c.in`, which leaves out the
  author name, the author e-mail address and the commit message
- `fmt` (`{fmt}`) — used throughout for all formatted output (`fmt::print`,
  `fmt::println`); added with `add_subdirectory`, static library only
- `r8brain-free-src` — used header-only through the include path, with no
  `R8B_*` defines

To update a dependency, check out the new commit in the submodule (for
example `git -C fmt checkout <tag>`), build and test, then commit the
submodule path to record the new pin.
