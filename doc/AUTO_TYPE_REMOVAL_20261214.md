# Removal of `auto` placeholder type specifiers (2026-12-14)

Scope: `main.cpp`, `include/*.h`, `sfmbase/*.cpp` on branch `dev` at
`fb08b3c`. Not in scope: `r8brain-free-src/`, `fmt/`,
`cmake-git-version-tracking/`, `work/`.

Task: find every variable and function declared with the `auto` placeholder
type specifier, and replace it with a type that is not a placeholder.

Status: done. Every use of `auto` in the scope is replaced, in commit
`6181731` (Replace auto with explicit types). All tests below pass.

Project policy: this project does not recommend the use of `auto` unless it
is absolutely necessary and there is no other way to write the code. In C++20
there are two such cases:

- a structured binding;
- a variable whose type is a lambda's closure type.

In this code base each use of these can be written another way, as section 3
shows, so the scope now has no `auto`. The policy is also stated in
`CONTRIBUTING.md`, in the section "Avoid `auto`".

Environment: Apple M2 Pro (arm64), Apple clang, Release build with
`-O3 -ftree-vectorize`.

Reviews: the cpp-expert agent analyzed the replacement for each case before
the edit (section 3) and verified the finished diff (section 5.1).

## Summary

- The scope had 54 uses of `auto` as a placeholder in 11 files:
  - 47 are variables whose type is easy to write;
  - 6 are lambdas stored in variables;
  - 1 is a structured binding.

  There were no `auto` return types, no `decltype(auto)`, no `auto&&`, and
  no generic lambdas.
- Each of the 47 simple cases now names the type, for example
  `std::uint64_t`, `Clock::time_point`, `std::chrono::milliseconds`,
  `ConfigParser::map_type::const_iterator` and
  `std::array<std::uint8_t, spyserver::setting_command_size>`.
- The type of a lambda cannot be named, so each of the 6 lambdas needed a
  choice:
  - 3 lambdas became named functions;
  - 2 lambdas (`stop_requested` in the Airspy and Airspy HF+ sources) became
    local classes with `operator()`;
  - 1 lambda (`read_by_deadline` in the SpyServer handshake) became a
    `std::function` object.
- The structured binding became a reference to the map's `value_type`.
- **Generated code:** 22 of the 24 object files of the program compile to
  the same machine code as before. These include the Airspy and Airspy HF+
  sources and every file that uses the two changed headers. The other 2
  differ only by one `std::function` wrapper and one function pointer.
- **Runtime tests:** all passed.
  - File-source FM decodes are byte-identical to the old binary.
  - On a local Airspy HF+ and on SpyServer server D (an Airspy HF+), both
    binaries gave the same results.

## 1. Inventory

Counts exclude the word `auto` inside string literals (the usage text in
`main.cpp`, option values such as `ifshift=auto` and `format=auto`) and
inside comments.

| File | Uses | Kinds |
|---|---|---|
| `main.cpp` | 2 | `steady_clock::now()` results |
| `include/DataBuffer.h` | 2 | `static_cast` results |
| `include/SpyServerProtocol.h` | 3 | 2 `static_cast` results, 1 lambda (`load24`) |
| `sfmbase/AirspySource.cpp` | 1 | lambda (`stop_requested`) |
| `sfmbase/AirspyHFSource.cpp` | 1 | lambda (`stop_requested`) |
| `sfmbase/AudioOutput.cpp` | 6 | 5 pointer casts, 1 lambda (`to_frames`) |
| `sfmbase/ConfigParser.cpp` | 1 | structured binding |
| `sfmbase/FileSource.cpp` | 3 | 1 pointer cast, 2 `std::chrono::microseconds` |
| `sfmbase/RtlSdrSource.cpp` | 1 | lambda (`divide_by_ten`) |
| `sfmbase/SpyServerSource.cpp` | 24 | 10 map iterators, 7 clock values, 4 command buffers, 1 `static_cast` result, 1 lambda (`read_by_deadline`), 1 duration (`left`) |
| `sfmbase/TcpClient.cpp` | 10 | 3 durations, 3 clock values, 2 pointer casts, 2 `static_cast` results |
| **Total** | **54** | |

## 2. Replacements with an obvious type

| Kind | Sites | Replacement |
|---|---|---|
| `const auto x = static_cast<T>(...)` | DataBuffer.h (2), SpyServerProtocol.h (2), TcpClient.cpp (2) | `const T x = static_cast<T>(...)` |
| Pointer from `static_cast` | AudioOutput.cpp (5), FileSource.cpp (1), TcpClient.cpp (2) | the pointer type; `vio_write` keeps a non-const `SndfileOutput::FdSink *` and the other four keep `const SndfileOutput::FdSink *` |
| `std::chrono::steady_clock::now()` | main.cpp (2) | `std::chrono::steady_clock::time_point` |
| `Clock::now()`, `Clock::now() + timeout`, and a copy of one | SpyServerSource.cpp (7), TcpClient.cpp (3) | `Clock::time_point` (`Clock` is a file-local alias of `std::chrono::steady_clock`) |
| `std::chrono::ceil<std::chrono::milliseconds>(...)` and `std::clamp` of milliseconds | SpyServerSource.cpp (1), TcpClient.cpp (3) | `std::chrono::milliseconds` |
| `std::chrono::microseconds(...)` | FileSource.cpp (2) | `std::chrono::microseconds` |
| `if (auto it = m.find("key"); ...)` | SpyServerSource.cpp (10) | `ConfigParser::map_type::const_iterator` |
| `spyserver::encode_hello()` | SpyServerSource.cpp (1) | `std::vector<std::uint8_t>` |
| `spyserver::encode_setting(...)` | SpyServerSource.cpp (3) | `std::array<std::uint8_t, spyserver::setting_command_size>` |
| `static_cast<DeviceType>(...)` | SpyServerSource.cpp (1) | `DeviceType` |
| **Total** | **47** | |

Notes on these replacements, from the cpp-expert analysis:

- **Deadlines.** `Clock::now() + timeout`, with `timeout` of type
  `std::chrono::milliseconds`, has the type
  `time_point<steady_clock, common_type_t<nanoseconds, milliseconds>>`. On
  libc++ and libstdc++, `steady_clock::duration` is `nanoseconds`, so this
  is exactly `Clock::time_point` and no conversion happens. It is also the
  `Deadline` parameter type of `TcpClient::read_exact`.
- **`std::clamp`.** It returns `const T &`. `slice` in TcpClient.cpp is a
  value, not a reference, so it does not refer to the temporaries passed to
  `std::clamp`.
- **Map iterators.** In `SpyServerSource::parse_configuration`, `m` is not
  const, so `m.find()` returns `iterator`. It converts implicitly to
  `const_iterator`. The iterator is only read, so `const_iterator` states
  the intent.
- **Return values.** `encode_hello()` and `encode_setting()` return by value.
  Initializing a named type from the prvalue uses the same guaranteed copy
  elision as `auto`.
- **Includes.** `#include <array>` is added to SpyServerSource.cpp, which now
  names `std::array`.

## 3. Cases that needed a choice

### 3.1 Lambdas

The type of a lambda (its closure type) has no name, so a lambda stored in a
variable cannot be declared without `auto`. The options are:

- a named function, if the lambda captures nothing or its captures can be
  passed as arguments;
- `std::function`, which costs a type-erased wrapper and an indirect call;
- a function pointer, for a lambda without captures;
- a local class with `operator()`, which is longer to write.

| Lambda | Captures | Calls | Choice |
|---|---|---|---|
| `load24` in `spyserver::convert_iq` (SpyServerProtocol.h) | none | 2 per I/Q sample, int24 format | new `inline std::int32_t spyserver::load_le24_signed(const std::uint8_t *p)` next to `load_le32`, same body |
| `divide_by_ten` in the RtlSdrSource constructor | none | once per tuner gain value, at open | function in the file's anonymous namespace, passed by name to `std::views::transform` |
| `to_frames` in `PortAudioOutput::prime` | `this` (for `m_samplerate`) | 2, once per run | `long ms_to_frames(double ms, unsigned int rate)` in the file's anonymous namespace |
| `stop_requested` in `AirspySource::run` | `stop_flag`, `self` | every 100 ms | local class `StopCheck` in `run()` |
| `stop_requested` in `AirspyHFSource::run` | `stop_flag`, `self` | every 100 ms | local class `StopCheck` in `run()` |
| `read_by_deadline` in `SpyServerSource::handshake` | `deadline`, `this` | a few times, at connect | `const std::function<TcpClient::Result(std::uint8_t *, std::size_t)>` |

Reasons:

- **`load24`.** It runs per sample, so it must stay inlined. An inline
  function in the same header is inlined like the lambda was. The return
  type was already `std::int32_t`.
- **`divide_by_ten`.** `std::views::transform` now holds a function pointer
  (`double (*)(int)`) instead of an empty closure. This is valid, and the
  printed gain list is the same. The pointer call may not be inlined, but
  it runs only at open.
- **`ms_to_frames`.** The parameter stays `unsigned int`, so the conversion
  to `double` happens at the same point as in the lambda
  (`ms * m_samplerate / 1000.0`). The result is bit-identical, and the
  object code is identical (section 5.2).
- **`stop_requested` and `read_by_deadline`.**
  - These lambdas read private members (`m_stop_request`, `m_tcp`,
    `m_cancel_flag`) and the protected `Source::thread_failed()`, so a
    function outside the class cannot replace them.
  - A new static member function would need edits to the class headers.
- **`stop_requested`: a local class.** A class defined inside `run()` has
  the same access to the class members as `run()` itself. The code in
  `AirspySource::run` (the `AirspyHFSource::run` code differs only in the
  type of `self`):

  ```cpp
  struct StopCheck {
    const std::atomic_bool *flag;
    AirspySource *self;
    bool operator()() const {
      return flag->load() ||
             (self && (self->m_stop_request.load() || self->thread_failed()));
    }
  };
  const StopCheck stop_requested{stop_flag, self};
  ```

  - The call sites `stop_requested()` are unchanged.
  - The machine code is identical to that of the original lambda
    (section 5.2).
  - It cannot throw. This matters because `AirspySource::run` and
    `AirspyHFSource::run` are thread entry functions with no
    `try`/`catch`: an exception thrown inside them would call
    `std::terminate`.
- **First version, replaced.** The first version of this change used
  `const std::function<bool()>` for `stop_requested`. It worked and was
  tested (section 5.4), but:
  - it added 344 and 364 bytes of wrapper code to the two object files;
  - it could throw `bad_alloc` if constructing it allocated. It did not
    allocate, because libc++ and libstdc++ store a closure this small inline,
    but that guarantee comes from the library, not from the code.

  At the user's request the local class replaced it.
- **`read_by_deadline`: `std::function`.**
  - `SpyServerSource::handshake` is not a thread entry function. It runs
    once per connection, so the wrapper's cost does not matter.
  - A local class would be longer, because it would need `deadline` and
    `this` as members. cpp-expert recommended keeping `std::function`
    here.

### 3.2 Structured binding

`for (const auto &[key, value] : parsed)` in
`ConfigParser::warn_unknown_keys` is a structured binding, which the
language allows only with `auto`. It is replaced with
`for (const map_type::value_type &entry : parsed)`, and `key` with
`entry.first`. `value` was not used.

`value_type` is `std::pair<const std::string, std::string>`, the element type
of the map, so the reference binds without a copy. The object code is
identical.

## 4. Left unchanged

- **`decltype(&::freeaddrinfo)`** in `TcpClient::connect`
  (`std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)>`).
  - It is a decltype specifier, not a placeholder: its type is exact.
  - `void (*)(addrinfo *)` would also compile on macOS and glibc. glibc
    declares `freeaddrinfo` `noexcept` in C++, and a pointer to it converts
    implicitly.
  - The change would gain nothing, so it was not made.
- **`auto` in string literals and comments**: the usage text, the
  `ifshift=auto`, `format=auto` and `gain=auto` option values, and
  comments in `RtlSdrSource.h` and `SpyServerSource.h`.

## 5. Verification

### 5.1 Build and review

- Release build, Apple clang, `-O3 -ftree-vectorize`: no warnings.
- `clang-format` was applied to every changed file.
- cpp-expert verified the full diff:
  - every replacement is correct;
  - no placeholder `auto` remains in the scope;
  - no lifetime problem: the `[&]` captures of `read_by_deadline` outlive
    its `std::function`, which is never stored or returned.
- cpp-expert also verified the local class `StopCheck`:
  - it can access the private `m_stop_request` and the protected
    `Source::thread_failed()` through `self`;
  - `{stop_flag, self}` is aggregate initialization, and
    `std::atomic_bool *` converts to `const std::atomic_bool *` without
    narrowing;
  - the evaluation order and memory order of the loads are the same as in
    the lambda;
  - neither file needs `<functional>` any more, so the include was removed
    from both.

### 5.2 Object code compared with `fb08b3c`

A copy of the repository at `fb08b3c` was built with the same flags. For
each object file of `libsfmbase` and for `main.cpp.o`, the output of
`objdump -d --no-show-raw-insn --no-leading-addr` was compared.

- **Identical machine code:** all object files except the two below. This
  includes:
  - `main.cpp.o`;
  - `AirspySource.cpp.o` and `AirspyHFSource.cpp.o` (the local class
    `StopCheck` compiles to the same code as the lambda; the `__text`
    sizes are the same, 28428 and 23552 bytes);
  - `AudioOutput.cpp.o` (`ms_to_frames` is inlined);
  - `FileSource.cpp.o`, `TcpClient.cpp.o` and `ConfigParser.cpp.o`;
  - every file that includes `DataBuffer.h` or `SpyServerProtocol.h`
    (`load_le24_signed` is inlined like `load24`).
- **Different:**

| Object file | `__text` before | after | Cause |
|---|---|---|---|
| `SpyServerSource.cpp.o` | 33276 | 33756 (+480) | `std::function<TcpClient::Result(std::uint8_t *, std::size_t)>`: `__func<...>` members, `bad_function_call` type info and throw path |
| `RtlSdrSource.cpp.o` | 51232 | 51308 (+76) | `divide_by_ten` is an out-of-line function called through a pointer in `transform_view` |

### 5.3 File-source decodes

The old binary is `build/`, built at `e9fb054`. From `e9fb054` to `fb08b3c`
only documentation changed, so it has the same code as `fb08b3c`. The new
binary is the scratch build. All cases are FM decodes.

| Case | Input | Output | Result |
|---|---|---|---|
| `-G` | `piano_iqtest.wav` | RF64/WAV float through the libsndfile virtual I/O callbacks | byte-identical |
| `-W` | `piano_iqtest.wav` | RF64/WAV int16 | byte-identical |
| `-F` | `piano_iqtest.wav` | raw float | byte-identical |
| unknown keys `foo=1,bar` | `piano_iqtest.wav` | raw float | byte-identical; same warning ("unknown configuration key(s) ignored: bar, foo") |
| `-F` | `joakfm-20260715045930z-iq.wav` | raw float | byte-identical |
| `-G` | `interfm-20260724102822z-iq.wav` | RF64/WAV float | byte-identical |

- The logs are identical except for the output file name, the version line,
  and the timing figures. The timing figures are the status lines, whose
  choice of blocks depends on real-time pacing, and the summary lines.
- All runs exited with status 0.

### 5.4 Airspy HF+ (local)

Airspy HF+ Discovery, FM at 82.5 MHz, `srate=384000`, `-E100 -v -G`. The old
and new binaries ran one after the other. Each run lasted 15 s and was
stopped with SIGTERM. This exercises the `stop_requested` check in
`AirspyHFSource::run`.

The new binary in this test had the first version of `stop_requested`
(`std::function`). The final version (the local class) was not run on the
device. Its object code is identical to that of the old binary (section
5.2), so the "old" row also applies to it.

| Binary | Stereo | SDR dropped samples | Queue dropped blocks | Stop | Exit status |
|---|---|---|---|---|---|
| old | locked | 0 | 0 | "Stopping by getting signal: Terminated", no device-loss error | 0 |
| new | locked | 0 | 0 | same | 0 |

### 5.5 SpyServer server D (Airspy HF+)

FM at 82.5 MHz, `-v -F`, 15 s per run, stopped with SIGTERM. Old and new
binaries ran one after the other. Every run includes the unknown key
`foo=1`.

These runs exercise:

- the handshake (`read_by_deadline`, `encode_hello`);
- `encode_setting`;
- the configuration iterators;
- the receive loop's clock values;
- with `format=int24`, `load_le24_signed`.

| Case | Binary | Format | IF (median) | Pilot (median) | ppm (median) | SDR dropped | Exit status |
|---|---|---|---|---|---|---|---|
| default | old | int16 | -17.9 dB | 0.105 | -0.648 | 0 | 0 |
| default | new | int16 | -18.0 dB | 0.106 | -0.640 | 0 | 0 |
| `format=int24` | old | int24 | -17.9 dB | 0.104 | -0.635 | 0 | 0 |
| `format=int24` | new | int24 | -17.9 dB | 0.105 | -0.627 | 0 | 0 |

- In all four runs:
  - the startup lines are the same: device type, protocol, IQ rate and
    format, gain index, "low-IF server; Fs/4 shift off", and the
    unknown-key warning;
  - stereo was locked;
  - the stop was clean.
- The differences in the medians are within the run-to-run variation of a
  live signal.

### 5.6 Not tested

- **Airspy R2 or Mini.** `AirspySource` was not run. Its object code is
  identical to that of `fb08b3c` (section 5.2).
- **RTL-SDR.** This leaves the gain list printed through `divide_by_ten`
  unrun.
- **The SpyServer handshake timeout path.** `read_by_deadline` was not run
  with a deadline that expires.
- **gcc and libstdc++ builds on Linux.**

## 6. Note for test scripts

A test script that starts the program as a background job (`&`) in a
non-interactive bash, then sends SIGINT, does not stop it. A non-interactive
shell starts background jobs with SIGINT and SIGQUIT ignored. `main.cpp`
waits for its signals with them blocked, so an ignored SIGINT is discarded
and never arrives. The first HF+ run of section 5.4 kept running for this
reason. Send SIGTERM instead (`main.cpp` handles it in the same way). This
is a property of the shell, not a bug in the program.
