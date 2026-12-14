# Implicit double-to-float conversions in airspy-fmradion

Date: 2026-12-14

Repository: airspy-fmradion, branch dev, HEAD 7d9f3ca. The inventory, the tables and the evaluation describe the sources at 7d9f3ca, before any change. The changes made afterwards are described in "Changes applied (2026-12-14)".

Scope: `main.cpp`, `include/*.h` and `sfmbase/*.cpp`. Submodules and other directories are excluded. A conversion inside a project header counts even when the header is compiled through a `.cpp` file. C++20. The project build uses `/usr/bin/c++` (Apple clang 21.0.0) with `-O3 -ftree-vectorize`, as recorded in `build/compile_commands.json`. The analysis used Homebrew clang 23.1.7 tools with the same compile commands; the list of conversions depends on the language rules, not on the compiler version.

## Method

The list comes from the clang AST, not from warnings, because clang skips `-Wimplicit-float-conversion` for constants whose value does not change.

Tools: `clang-query` from `/opt/homebrew/opt/llvm/bin`, run once per project translation unit (`main.cpp` and the 23 `sfmbase/*.cpp` files) with `-p build`. Default AsIs traversal, so template instantiations are included. The matcher file `q.txt`:

```
set output dump
set traversal AsIs
match implicitCastExpr(anyOf(hasType(hasCanonicalType(asString("float"))), hasType(hasCanonicalType(asString("const float")))), hasSourceExpression(anyOf(hasType(hasCanonicalType(asString("double"))), hasType(hasCanonicalType(asString("const double"))))))
```

Notes on this matcher:

- `hasCanonicalType` resolves the aliases (`Sample`, `IQSample::value_type`, `value_type`). The `const float` alternative is required: the implicit casts that initialize `const float` objects and `std::initializer_list<const float>` elements have the type `const float`, and a first run without it missed all 5948 conversions in `FilterParameters.cpp` and 6 others.
- This clang-query version has no `isPartOfExplicitCast` matcher and no usable `hasCastKind(FloatingCast)`. Implicit casts that belong to an explicit cast (for example the inner cast in `static_cast<Sample>(x)`) are dumped with the flag `part_of_explicit_cast`. They were removed from the result by filtering the dump text for that flag.
- Hits were deduplicated by source location (header hits recur in several translation units). Locations are those of the converted expression.

Compound assignments are not represented by an `ImplicitCastExpr`, so a second file `q2.txt` holds, for each of `+=`, `-=`, `*=`, `/=`, matchers of the form `binaryOperator(hasOperatorName("*="), <float type>, hasRHS(<double type>))` (CompoundAssignOperator is a BinaryOperator in the matcher language). It also holds the same form with a `long double` right-hand side, a float left-hand side with a non-float, non-double, non-integer right-hand side, plus matchers for `float` casts from `long double`, `std::complex<float>` from `std::complex<double>`, `_Complex float` casts, and casts to `float` from any non-float, non-double, non-integer, non-pointer, non-bool source. (`q2.txt` also contains one rule per operator for a double left-hand side, which is not relevant to this report; the 18 hits it produced are all double-typed and were discarded.) The full text of `q.txt` is shown above; `q2.txt` was a temporary file and is not kept.

Commands as run (working directory: the repository root; `S` is a temporary scratch directory that holds `q.txt` and `q2.txt`):

```
B=/opt/homebrew/opt/llvm/bin
for f in main.cpp sfmbase/*.cpp; do n=$(basename $f .cpp)
  $B/clang-query -p build -f $S/q.txt  $f >| $S/out/$n.q1 2>&1 &
  $B/clang-query -p build -f $S/q2.txt $f >| $S/out/$n.q2 2>&1 &
done; wait
```

Python scripts in the same scratch directory (`parse.py`, `rows.py`, `gen.py`, `report.py`; not kept) read the dumps, keep roots located in `main.cpp`, `include/` or `sfmbase/`, drop `part_of_explicit_cast` hits, deduplicate, extract the source text from the recorded range, classify, and compute exact-or-lossy for literals (a literal is lossy when `(double)(float)x != x`).

Validation of the matchers: a test file in the scratch directory (`t/t.cpp`) with member initializers, `static constexpr float`, default arguments, `std::vector<float>{0.1, 0.2}`, `IQSample(0.5, 0.0)`, ternaries, `std::min`/`std::clamp` results, macros, template instantiations, compound assignments, `long double`, and array initializers. Every conversion in it was reported, explicit casts were excluded, and the compound-assignment rules reported `x += 1.0` (the other operators appear as `CompoundAssignOperator` roots with `ComputeLHSTy=double` in the same way).

Preprocessor coverage: the matcher run was repeated with `--extra-arg=-DCOEFF_MONITOR -DDEBUG_AIRSPYHFSOURCE -DDEBUG_AIRSPYSOURCE -DDEBUG_AUDIORESAMPLER -DDEBUG_IFRESAMPLER -DDEBUG_MULTIPATH_FILTER -DDEBUG_PLL_FILTER` (each as its own `--extra-arg`) to parse the conditionally compiled debug code. The result outside `FilterParameters.cpp` was identical (55 conversions), so no conversion exists only in those blocks. `#ifdef __APPLE__` blocks are active on this host and were parsed in the normal run; the non-Apple branches were not parsed.

Cross-check: each translation unit was also compiled with `-fsyntax-only -Wimplicit-float-conversion -Wdouble-promotion` (command line from `compile_commands.json`, with `-o` and `-c` removed). Result: 2715 distinct project source lines carry a `double` to `float` precision-loss warning, and every one of them lies inside a line range of the AST list (the AST list is a superset). Of the 6003 AST rows, 15 have no warning on their own line: 13 exact literals (`0.0`, `1.0`, `100000.0`, `1000000.0`) and 2 ternaries whose warnings are reported on the arm lines (`AmDecode.cpp` lines 77, 79, 84, 85 and 94). The 4 remaining exact literals share a line with a lossy conversion and so are on warned lines.

## Summary

Total implicit double-to-float conversions: **6003**.

| Category | Count |
|---|---|
| A: floating literal converted directly | 5961 |
| B: constant expression made only of literals (for example `1.0 / 3.0`, `M_PI * 2`) | 0 |
| C: non-constant double expression, variable or function result | 42 |
| D: compound assignment (`float op= double`) | 0 |
| `long double` to `float` | 0 |

Lossy and exact (category A only, computed): 5944 lossy, 17 exact. All 42 category C conversions are possibly lossy; three of them are ternaries whose arms are literals (arm values are given in the tables).

A signed literal such as `-3.867158920421356e-07` (a unary minus applied to a literal) is counted as category A. A conversion of a call such as `std::exp(...)` or `log10(...)` is category C even when its arguments are constants.

| File | Conversions |
|---|---|
| `include/AmDecode.h` | 1 |
| `include/FmDecode.h` | 1 |
| `include/NbfmDecode.h` | 1 |
| `main.cpp` | 8 |
| `sfmbase/AfSimpleAgc.cpp` | 2 |
| `sfmbase/AmDecode.cpp` | 8 |
| `sfmbase/Filter.cpp` | 9 |
| `sfmbase/FilterParameters.cpp` | 5948 |
| `sfmbase/FineTuner.cpp` | 3 |
| `sfmbase/FmDecode.cpp` | 9 |
| `sfmbase/MultipathFilter.cpp` | 3 |
| `sfmbase/NbfmDecode.cpp` | 6 |
| `sfmbase/PhaseDiscriminator.cpp` | 2 |
| `sfmbase/PilotPhaseLock.cpp` | 2 |

Per initializer array in `FilterParameters.cpp` (all category A):

| Array | Conversions | Lossy | Exact |
|---|---|---|---|
| `delay_3taps_only_iq` | 3 | 0 | 3 |
| `jj1bdx_48khz_fmaudio` | 127 | 127 | 0 |
| `jj1bdx_48khz_nbfmaudio` | 63 | 63 | 0 |
| `delay_3taps_only_audio` | 3 | 0 | 3 |
| `jj1bdx_am_48khz_narrow` | 255 | 255 | 0 |
| `jj1bdx_am_48khz_medium` | 255 | 255 | 0 |
| `jj1bdx_am_48khz_default` | 255 | 255 | 0 |
| `jj1bdx_am_48khz_wide` | 127 | 127 | 0 |
| `jj1bdx_nbfm_48khz_default` | 127 | 127 | 0 |
| `jj1bdx_nbfm_48khz_narrow` | 127 | 127 | 0 |
| `jj1bdx_nbfm_48khz_medium` | 127 | 127 | 0 |
| `jj1bdx_nbfm_48khz_wide` | 127 | 127 | 0 |
| `jj1bdx_fm_384kHz_narrow` | 127 | 127 | 0 |
| `jj1bdx_fm_384kHz_medium` | 127 | 127 | 0 |
| `jj1bdx_cw_48khz_500hz` | 2049 | 2049 | 0 |
| `jj1bdx_ssb_48khz_1500hz` | 2049 | 2049 | 0 |

## Tables

Columns: line:column of the converted expression, source text (trimmed), context, category, exact or lossy. Rows are ordered by file, then line. Where a ternary supplies the value, the row lists the arm literals and their status. Line numbers refer to HEAD 7d9f3ca. `sfmbase/FilterParameters.cpp` is the exception: its section gives only the number of lossy values per member.

### `include/AmDecode.h` (1)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 55:50 | `m_afagc.get_current_gain()` | return value of AmDecoder::get_af_agc_current_gain() (float); source is double from AfSimpleAgc::get_current_gain() | C | possibly lossy |

### `include/FmDecode.h` (1)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 72:44 | `m_baseband_mean * freq_dev` | return value of FmDecoder::get_tuning_offset() (float); float * double constant freq_dev | C | possibly lossy |

### `include/NbfmDecode.h` (1)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 50:44 | `m_baseband_mean * m_freq_dev` | return value of NbfmDecoder::get_tuning_offset() (float); float * double member m_freq_dev | C | possibly lossy |

### `main.cpp` (8)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 1402:26 | `(fm.get_tuning_offset() / tuner_freq) * -1.0e6` | argument to MovingAverage<float>::feed(float) | C | possibly lossy |
| 1404:26 | `(nbfm.get_tuning_offset() / tuner_freq) * -1.0e6` | argument to MovingAverage<float>::feed(float) | C | possibly lossy |
| 1409:31 | `20 * log10(if_level + 1e-9)` | variable init: const float if_level_db; 20 * log10(float + 1e-9) is double | C | possibly lossy |
| 1438:18 | `0.75 * if_level + 0.25 * if_rms` | assignment to float if_level | C | possibly lossy |
| 1455:19 | `0.95 * audio_level + 0.05 * audio_rms` | assignment to float audio_level | C | possibly lossy |
| 1495:37 | `fm.get_pilot_level()` | variable init: const float pilot_level; FmDecoder::get_pilot_level() returns double | C | possibly lossy |
| 1518:33 | `20 * log10(audio_level + 1e-9) + 3.01` | assignment to status_snapshot.af_db (float) | C | possibly lossy |
| 1537:15 | `20 * log10(am.get_if_agc_current_gain() + 1e-9)` | assignment to status_snapshot.agc_db (float); statement starts on line 1536 | C | possibly lossy |

### `sfmbase/AfSimpleAgc.cpp` (2)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 45:17 | `x * m_current_gain` | variable init: Sample x2; float promoted to double, product is double | C | possibly lossy |
| 46:22 | `x2 * m_reference` | assignment to samples_out[i] (float) | C | possibly lossy |

### `sfmbase/AmDecode.cpp` (8)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 30:37 | `0.0` | member initializer m_if_rms(0.0) in AmDecoder constructor | A | exact |
| 73:15 | `1.0` | argument initial_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 74:15 | `1000000.0` | argument max_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 76:15 | `((m_mode == ModType::CW) \|\| (m_mode == ModType::WSPR)) ? 0.0006 : 0.0003` | argument rate (float) of IfSimpleAgc constructor, member initializer m_ifagc; ternary | C | arms: 0.0006 lossy, 0.0003 lossy |
| 83:15 | `(m_mode == ModType::CW) ? 0.0001 : (m_mode == ModType::WSPR ? 0.0006 : 0.0003)` | argument release_rate (float) of IfSimpleAgc constructor, member initializer m_ifagc; nested ternary | C | arms: 0.0001 lossy, 0.0006 lossy, 0.0003 lossy |
| 94:15 | `(m_mode == ModType::CW) ? 0.0001 : 0.0` | argument fast_floor (float) of IfSimpleAgc constructor, member initializer m_ifagc; ternary | C | arms: 0.0001 lossy, 0.0 exact |
| 229:21 | `0.95 * m_baseband_mean + 0.05 * baseband_mean` | assignment to float m_baseband_mean | C | possibly lossy |
| 230:22 | `0.95 * m_baseband_level + 0.05 * baseband_rms` | assignment to float m_baseband_level | C | possibly lossy |

### `sfmbase/Filter.cpp` (9)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 156:36 | `-std::exp(-1 / m_timeconst)` | member initializer m_a1 (const Sample) in LowPassFilterRC constructor | C | possibly lossy |
| 166:22 | `m_filter0.process(samples_in[i])` | assignment to `samples_out[i]` (float) | C | possibly lossy |
| 177:22 | `m_filter0.process(samples_in[i])` | assignment to `samples_out[i]` (float) | C | possibly lossy |
| 178:26 | `m_filter1.process(samples_in[i + 1])` | assignment to `samples_out[i + 1]` (float) | C | possibly lossy |
| 188:18 | `m_filter0.process(x)` | assignment to `samples[i]` (float) | C | possibly lossy |
| 199:18 | `m_filter0.process(x0)` | assignment to `samples[i]` (float) | C | possibly lossy |
| 200:22 | `m_filter1.process(x1)` | assignment to `samples[i + 1]` (float) | C | possibly lossy |
| 266:22 | `BiquadIirFilter::process(samples_in[i])` | assignment to `samples_out[i]` (float) | C | possibly lossy |
| 275:16 | `BiquadIirFilter::process(samples[i])` | variable init: Sample y; BiquadIirFilter::process(double) returns double | C | possibly lossy |

### `sfmbase/FilterParameters.cpp` (5948)

All 5948 conversions are category A: each is a double literal in the braced initializer list of a `const std::vector<float>` static data member (`SampleCoeff` or `IQSampleCoeff`, both `std::vector<float>`). The table gives the number of lossy values per member; the individual literals are not listed.

| Member | Lossy values |
|---|---|
| `FilterParameters::delay_3taps_only_iq` | 0 |
| `FilterParameters::jj1bdx_48khz_fmaudio` | 127 |
| `FilterParameters::jj1bdx_48khz_nbfmaudio` | 63 |
| `FilterParameters::delay_3taps_only_audio` | 0 |
| `FilterParameters::jj1bdx_am_48khz_narrow` | 255 |
| `FilterParameters::jj1bdx_am_48khz_medium` | 255 |
| `FilterParameters::jj1bdx_am_48khz_default` | 255 |
| `FilterParameters::jj1bdx_am_48khz_wide` | 127 |
| `FilterParameters::jj1bdx_nbfm_48khz_default` | 127 |
| `FilterParameters::jj1bdx_nbfm_48khz_narrow` | 127 |
| `FilterParameters::jj1bdx_nbfm_48khz_medium` | 127 |
| `FilterParameters::jj1bdx_nbfm_48khz_wide` | 127 |
| `FilterParameters::jj1bdx_fm_384kHz_narrow` | 127 |
| `FilterParameters::jj1bdx_fm_384kHz_medium` | 127 |
| `FilterParameters::jj1bdx_cw_48khz_500hz` | 2049 |
| `FilterParameters::jj1bdx_ssb_48khz_1500hz` | 2049 |
| Total | 5942 |

### `sfmbase/FineTuner.cpp` (3)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 47:27 | `pcos` | argument 1 of std::complex<float> constructor IQSample(pcos, psin); pcos is a double variable | C | possibly lossy |
| 47:33 | `psin` | argument 2 of std::complex<float> constructor IQSample(pcos, psin); psin is a double variable | C | possibly lossy |
| 48:24 | `phi` | assignment to m_phase_table[i] (float); phi is a double variable | C | possibly lossy |

### `sfmbase/FmDecode.cpp` (9)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 38:16 | `0.0` | member initializer m_if_rms(0.0) in FmDecoder constructor | A | exact |
| 77:15 | `1.0` | argument initial_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 77:20 | `100000.0` | argument max_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 77:30 | `0.0001` | argument rate (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | lossy |
| 185:21 | `0.95 * m_baseband_mean + 0.05 * baseband_mean` | assignment to float m_baseband_mean | C | possibly lossy |
| 186:22 | `0.95 * m_baseband_level + 0.05 * baseband_rms` | assignment to float m_baseband_level | C | possibly lossy |
| 304:16 | `1.017 * samples_stereo[i]` | variable init: Sample s; 1.017 literal times float promoted to double | C | possibly lossy |
| 318:20 | `0.0` | assignment to audio[2 * i] (float) | A | exact |
| 319:24 | `0.0` | assignment to audio[2 * i + 1] (float) | A | exact |

### `sfmbase/MultipathFilter.cpp` (3)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 74:12 | `m_alpha / m_filter_order` | member initializer m_mu (float); m_alpha is const double | C | possibly lossy |
| 186:10 | `m_alpha / (state_mag_sq_sum + 1e-10)` | assignment to float m_mu | C | possibly lossy |
| 189:24 | `error * m_mu` | variable init: const float factor; error is const double | C | possibly lossy |

### `sfmbase/NbfmDecode.cpp` (6)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 30:57 | `0.0` | member initializer m_if_rms(0.0) in NbfmDecoder constructor | A | exact |
| 46:15 | `1.0` | argument initial_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 46:20 | `100000.0` | argument max_gain (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | exact |
| 46:30 | `0.0001` | argument rate (float) of IfSimpleAgc constructor, member initializer m_ifagc | A | lossy |
| 86:21 | `0.95 * m_baseband_mean + 0.05 * baseband_mean` | assignment to float m_baseband_mean | C | possibly lossy |
| 87:22 | `0.95 * m_baseband_level + 0.05 * baseband_rms` | assignment to float m_baseband_level | C | possibly lossy |

### `sfmbase/PhaseDiscriminator.cpp` (2)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 28:26 | `max_freq_dev * 2.0 * M_PI` | member initializer m_normalize_factor (const Sample); M_PI is a macro expanding to a double literal | C | possibly lossy |
| 30:18 | `1.0 / (max_freq_dev * 2.0)` | member initializer m_boundary (const float) | C | possibly lossy |

### `sfmbase/PilotPhaseLock.cpp` (2)

| line:col | source text | context | cat | exact/lossy |
|---|---|---|---|---|
| 93:24 | `2 * pcos * pcos - 1` | assignment to samples_out[i] (float); pcos is a double variable | C | possibly lossy |
| 97:24 | `2 * psin * pcos` | assignment to samples_out[i] (float); psin, pcos are double variables | C | possibly lossy |

## Evaluation (excluding FilterParameters)

`sfmbase/FilterParameters.cpp` (5948 rows) is excluded because it is the output of the filter design software and consists of literal constants; the remaining 55 rows are evaluated below. Code was read at HEAD 7d9f3ca; nothing was modified.

### Summary

Verdict codes used in the tables:

- **K-f**: keep. A literal gets an `f` suffix for clarity only. The float value is identical (checked for 0.0001, 0.0003, 0.0006, 1.017, 0.95, 0.05, 1e-9, 1e-10: the float rounding of the double literal equals the correctly rounded float literal), so object code and output bits do not change.
- **K-cast**: keep the double computation and make the final narrowing explicit with `static_cast<float>`. Object code and output bits do not change.
- **F?**: could be computed in float. Output changes in the last bits (not byte-identical to the current build).

| Verdict | Rows |
|---|---|
| K-f | 16 (11 exact literals, 5 IfSimpleAgc rate literals) |
| K-cast | 38 |
| F? (optional) | 1 (`FmDecode.cpp:304`) |
| Conversion that needs a fix to be correct | 0 |

No row is a defect. Every narrowing is either a constant whose float rounding error (relative 2^-24, about 6e-8, at most 6e-8 for the literals here) is far below the tolerance of the parameter, a value that is stored or consumed as float afterwards (so the float state precision limits it either way), or a display value. The double state variables (AF AGC gain, PLL phase and filters, biquad states) are kept in double and narrowed only on output.

Where a row is in a per-sample loop it is marked "per sample". Loops with a recurrence through a double state (`AfSimpleAgc::process`, the IIR `process` loops in `Filter.cpp`, `PilotPhaseLock::process`) are not vectorized with or without the conversion: `-Rpass-missed=loop-vectorize` reports "loop not vectorized" for `AfSimpleAgc.cpp:43`, `Filter.cpp:165, 176, 186, 196, 265, 274` and `PilotPhaseLock.cpp:81`. Their conversions cost one `fcvt` per sample and no vectorization is lost.

### Header getters (3 rows)

| File:line | Verdict | Reason |
|---|---|---|
| `include/AmDecode.h:55` | K-cast | AF AGC gain (double, at most `max_gain` 1.5) returned as float. Float has 7 digits; the value is only a display quantity. `get_af_agc_current_gain()` has no caller in `main.cpp` or `sfmbase/`. The sibling `get_baseband_level()` returns double, so the accessor types are inconsistent. Once per call. |
| `include/FmDecode.h:72`, `include/NbfmDecode.h:50` | K-cast | `m_baseband_mean * freq_dev`: float times double constant (75000, 8000 or 17000), narrowed to the float return type. The mean is a float state, so the product already has at most 24 significant bits of input; the result of about 75 Hz has an error near 4e-6 Hz. Used only for the ppm display (`main.cpp:1402/1404`). Once per call (per block). |

### `main.cpp` (8 rows, all once per block or once per status update)

| Line | Verdict | Reason |
|---|---|---|
| 1402, 1404 | K-cast | `(offset / tuner_freq) * -1.0e6` in double, narrowed to the float argument of `MovingAverage<float>::feed`. The result is a ppm value of order 1 to 100; float error 6e-8 relative is far below display resolution. The division by a double of order 1e8 would lose nothing in float either (the exponent range is sufficient), so the double is not needed for accuracy but costs nothing. Per block. |
| 1409 | K-cast | `20 * log10(if_level + 1e-9)`: `if_level` is float, so `+ 1e-9` and `log10` run in double. The 1e-9 only prevents `log10(0)` at startup (result about -180 dB). For `if_level` of 0.01 to 1 the 1e-9 is a relative 1e-7 to 1e-9 change, which is at or below the float epsilon (6e-8 relative), so it is lost in float but changes the dB value by at most 4e-7 dB in double. Display only. Per block (executed every block, not only at the status rate). In float (`1e-9f`) the guard would still work: 1e-9f is a normal float. |
| 1438, 1455 | K-cast | `if_level = 0.75 * if_level + 0.25 * if_rms` and `audio_level = 0.95 * audio_level + 0.05 * audio_rms`. The state is float in either case, so double only removes intermediate roundings. If the weights were float literals, 0.95f is 0.94999999 and 0.05f is 0.05000000075; the fixed point is `0.05f / (1 - 0.95f)` = 1 - 2.2e-7 of the input, a gain error of 2.2e-7 (about 2e-6 dB). Harmless, but it is a reason to keep double weights or to write `x += 0.05f * (in - x)`, which has unity DC gain exactly. Display only (squelch uses `if_rms`, not `if_level`). Per block. |
| 1495 | K-cast | `const float pilot_level = fm.get_pilot_level()`: the double pilot level (about 0.1) goes into a float moving average and the pilot display. Per status update. |
| 1518, 1537 | K-cast | dB values computed in double (`20 * log10(x + 1e-9) + 3.01`) and stored in float status fields. Float resolution at 100 dB is 7.6e-6 dB. Per status update. At 1537 the argument is the float IF AGC gain (up to 1e6), far below float limits. |

### `sfmbase/AfSimpleAgc.cpp` (2 rows, per sample)

| Line | Verdict | Reason |
|---|---|---|
| 45 | K-cast | `Sample x2 = x * m_current_gain`: the double product (gain state is double) is rounded to float. `x2` is then squared in float and used in `z = 1 + rate * (1 - x2 * x2)`. The float rounding (6e-8 relative) enters the gain update multiplied by `rate` (about 1e-3), so it moves the gain by about 6e-11 relative per sample, random in sign, and the gain state itself stays double and does not accumulate it. Making `x2` a double would change the output bits slightly and the feedback marginally; there is no accuracy reason to do it. The loop has a recurrence through `m_current_gain` and is not vectorized either way (`AfSimpleAgc.cpp:43`). |
| 46 | K-cast | `samples_out[i] = x2 * m_reference`: double product of a float and a double constant (0.24 or 0.6), narrowed to the output sample. The output is a float sample, so this rounding is required. Computing it in float would differ from the current result in at most the last bit (double rounding is the only difference). |

### `sfmbase/AmDecode.cpp` (8 rows)

| Line | Verdict | Reason |
|---|---|---|
| 30 | K-f | `m_if_rms(0.0)`: exact. Constructor, once. |
| 73, 74 | K-f | `IfSimpleAgc(1.0, 1000000.0, ...)`: exact in float. Constructor, once. |
| 76, 83, 94 | K-f | Rate and release constants (0.0006, 0.0003, 0.0001) and the ternary arms. Float rounding error is relative 2.5e-8 to 4.7e-8 (0.0001 becomes 9.99999975e-5, 0.0006 becomes 6.0000003e-4), against an AGC time constant that is a tuning choice with tolerance of tens of percent. The `f` suffix gives the same float, so no bit changes. The 0.0 arm at line 94 is exact. In a ternary, write `f` on all arms so that the conditional expression stays float. Constructor, once. |
| 229, 230 | K-cast | `0.95 * m_baseband_mean + 0.05 * baseband_mean` and the level counterpart. Same analysis as `main.cpp:1438/1455`: float state, display quantities (`get_baseband_level()` and the tuning offset are not used for decisions), per block. Keep double weights; making them float changes the last bits of two display values and shifts the fixed point by 2.2e-7 relative. |

### `sfmbase/FmDecode.cpp` (9 rows) and `sfmbase/NbfmDecode.cpp` (6 rows)

| File:line | Verdict | Reason |
|---|---|---|
| FmDecode 38, 77:15, 77:20; NbfmDecode 30, 46:15, 46:20 | K-f | `m_if_rms(0.0)`, initial gain 1.0, max gain 100000.0: exact. Constructors, once. |
| FmDecode 77:30; NbfmDecode 46:30 | K-f | Rate 0.0001: float rounding error relative 2.5e-8; same float with an `f` suffix. Constructor, once. |
| FmDecode 185, 186; NbfmDecode 86, 87 | K-cast | Smoothing pairs, same as `AmDecode.cpp:229/230`. Per block. |
| FmDecode 304 | F? | `Sample s = 1.017 * samples_stereo[i]`: float promoted to double, multiplied by the double 1.017, narrowed. Per sample (stereo output rate, 48 kHz), in a loop that clang vectorizes. With `1.017f` the product is a single float multiply and the result may differ from the current one by 1 ulp in some samples (1.017f is 1.01699996, a relative 3.9e-8 below 1.017; the double product rounds once, the float product rounds once with the slightly different factor). The 1.017 boost is a separation tweak with no tolerance below percent, so the change is inaudible but the output is not byte-identical. See the evidence below: both forms vectorize, the double form uses 2-lane double multiplies with `fcvtl`/`fcvtn` conversions instead of 4-lane float multiplies. The saving is small in absolute terms (this loop is a few instructions per sample at 48 kHz). |
| FmDecode 318, 319 | K-f | `audio[2 * i] = 0.0`: exact; the compiler already folds it to a float zero. Per sample, but the code is identical with `0.0f`. |

### `sfmbase/Filter.cpp` (9 rows)

| Line | Verdict | Reason |
|---|---|---|
| 156 | K-cast | `m_a1(-std::exp(-1 / m_timeconst))` is stored as `const Sample`, and `m_b0(1 + m_a1)` is then computed in float from the stored value. The filter pole is therefore the float-rounded value (absolute error at most 3e-8). `1 + m_a1` with `m_a1` in (-1, -0.5] is an exact float subtraction (operands within a factor of two), so `m_b0` equals `1 - |a1|` exactly and the DC gain `b0 / (1 + a1)` is exactly 1. The pole error shifts the time constant by about `3e-8 / (1 - a)` relative: for the 50 microsecond and 75 microsecond FM deemphasis at 384 kHz, `a` is about 0.95 to 0.97 and `1 - a` about 0.03 to 0.05, so the error is below 1e-6. Harmless. Constructor, once. Making the members double would change the filter output in the last bits; it is not needed. |
| 166, 177, 178, 188, 199, 200, 266, 275 | K-cast | `samples_out[i] = m_filterN.process(...)` and `Sample y = BiquadIirFilter::process(...)`: the IIR recursion runs in double on purpose (the high-pass DC blocker has poles near z = 1, where float state would lose precision), and the result is narrowed once per sample to the float sample. Per sample, but the loop carries a double state through every iteration and is not vectorized; the `fcvt` costs one instruction. Keep. |

### `sfmbase/FineTuner.cpp` (3 rows, constructor, once)

| Line | Verdict | Reason |
|---|---|---|
| 47 | K-cast | `IQSample(pcos, psin)`: the table is `complex<float>` and is consumed by `volk_32fc_x2_multiply_32fc`, so rounding to float is required. Relative error 6e-8 per entry. Computing the table in double and rounding once is the most accurate way to fill it. |
| 48 | K-cast | `m_phase_table[i] = phi` stores the phase in a float vector (error up to 2.4e-7 rad near 2 pi). It is read back only in `set_freq_shift()` (`fmod(m_phase_table[m_index], 2 pi)`) to keep phase continuity, and `set_freq_shift()` is called only from the constructor, where the value read is 0. If it is ever called again at run time, the phase offset would carry an error of up to about 5e-7 rad (a phase step of that size, inaudible). Storing it as double would remove it; this is a possible latent issue, not a current one. |

### `sfmbase/MultipathFilter.cpp` (3 rows)

| Line | Verdict | Reason |
|---|---|---|
| 74 | K-cast | `m_mu(m_alpha / m_filter_order)`: constructor, once. The value is overwritten at line 186 before its first use (`update_coeff` only reads `m_mu` after assigning it), so the initial value is never used. |
| 186 | K-cast | `m_mu = m_alpha / (state_mag_sq_sum + 1e-10)`: runs every 4th sample (96000 per second at 384 kHz), after the power gate. The gate at line 174 returns early unless `power_per_tap >= 0.1`, so `state_mag_sq_sum` is at least about 0.1 times the filter order (about 115 for 1153 taps) and the `+ 1e-10` is a relative 1e-12 change of the sum, far below the float epsilon (6e-8) that applies once the result is stored in `m_mu`; it has no effect on the stored value (the division-by-zero it guards against cannot occur past the gate). The result is rounded to float (6e-8 relative) against a documented step-size tolerance of 10 percent. The cost (one double division and one narrowing per 4 samples) is negligible next to the 1153-tap VOLK update on the same path. `m_mu` is a float member that is only written and read inside `update_coeff`; it could be a local double, which would remove one rounding but would change the adaptation in the last bits (the NLMS output would no longer be byte-identical, with the same statistical behavior). Not needed. |
| 189 | K-cast | `const float factor = error * m_mu`: `error` is a double (`1.0 - env`, where `env` is a float `std::norm` promoted to double, so the subtraction is exact in double and in float for env in [0.5, 2]); the product is narrowed to float because the VOLK update takes float factors. No cancellation problem is introduced by the narrowing: the product is formed first and rounded once. |

### `sfmbase/PhaseDiscriminator.cpp` (2 rows, constructor, once)

| Line | Verdict | Reason |
|---|---|---|
| 28 | K-cast | `m_normalize_factor(max_freq_dev * 2.0 * M_PI)` (about 4.7e5 for 75 kHz): computed in double and rounded once to float, which is the type the VOLK atan2 function takes. Relative error 6e-8 is a scale error of 0.005 Hz at 75 kHz deviation. |
| 30 | K-cast | `m_boundary(1.0 / (max_freq_dev * 2.0))`: rounded once to float for `volk_32f_s32f_32f_fm_detect_32f`. The boundary and the normalize factor are rounded independently, so the unwrap step and the phase wrap differ by up to about 1.2e-7 relative; the residual at each wrap is about 1e-7 of full scale (about -140 dB). Not audible; it cannot be removed while the VOLK API takes floats. |

### `sfmbase/PilotPhaseLock.cpp` (2 rows, per sample)

| Line | Verdict | Reason |
|---|---|---|
| 93, 97 | K-cast | `samples_out[i] = 2 * pcos * pcos - 1` and `2 * psin * pcos`: the PLL runs in double on purpose (the code comment says so), and the double-angle output is narrowed once to the float output. Computing `2 cos^2 - 1` in double avoids cancellation near zero crossings (absolute error 1e-16 instead of 6e-8); the narrowing error 6e-8 is below the float sample precision. Per sample, but the loop contains `sin`, `cos`, `atan2` and double IIR state and is not vectorized (`PilotPhaseLock.cpp:81`); the `fcvt` is not measurable. Keep. |

### Evidence

All commands used Homebrew clang 23.1.7 (`/opt/homebrew/opt/llvm/bin/clang++`) with the project flags (`-std=c++20 -O3 -ftree-vectorize -arch arm64`) and the include paths of `build/compile_commands.json`, on copies of the sources in a temporary scratch directory. The recorded compiler in `compile_commands.json` is `/usr/bin/c++` (Apple clang), so the build may differ in detail.

- `-Rpass=loop-vectorize -Rpass-missed=loop-vectorize` on `FmDecode.cpp`, original and with `1.017f`: both report `vectorized loop (vectorization width: 4, interleaved count: 2)` at `stereo_to_left_right` (line 300). The double form still vectorizes.
- Assembly (`-S`) for the whole `FmDecode.cpp` translation unit, original versus `1.017f`: `fmul.2d` 5 versus 1, `fcvtl` 6 versus 2, `fcvtn` 5 versus 1, `fmul.4s` 0 versus 2. The float form uses 4-lane multiplies; the double form widens, multiplies two lanes at a time and narrows. No timing was measured.
- Same remark flags on `AfSimpleAgc.cpp`, `Filter.cpp` and `PilotPhaseLock.cpp`: the loops listed in the summary are not vectorized (recurrence through double state).

### Most worth changing, in order

1. `sfmbase/FmDecode.cpp:304`: `1.017f * samples_stereo[i]`. The only per-sample row in a vectorized loop where a float computation is natural. Saves a few instructions per sample; output differs from the current build in the last bit of some samples.
2. Explicit `static_cast<float>` on the final narrowing in `AfSimpleAgc.cpp:45/46`, `PilotPhaseLock.cpp:93/97`, `MultipathFilter.cpp:189` and `Filter.cpp` (process results). Documents that the double computation is intentional. No change in object code or output.
3. `f` suffix on the exact and rate literals (16 rows). No change in object code or output; removes warnings under `-Wimplicit-float-conversion`.
4. `FineTuner.cpp:48`: store the phase table as double only if `set_freq_shift()` is ever called after construction. No current effect.
5. Optional cleanups outside the conversion question: `m_mu` as a local in `update_coeff`, the dead `+ 1e-10` after the power gate, and the unused `AmDecoder::get_af_agc_current_gain()`.

## Changes applied (2026-12-14)

All the items in "Most worth changing, in order" were applied in commit `b9b9ef3` (Make double-to-float conversions explicit), on top of 7d9f3ca. The tables above still describe the sources at 7d9f3ca.

- `f` suffixes on the 16 K-f literals: `m_if_rms(0.0f)` in the three decoders, the `IfSimpleAgc` constructor arguments in `AmDecode.cpp`, `FmDecode.cpp` and `NbfmDecode.cpp` (all ternary arms included), and `0.0f` in `FmDecoder::zero_to_left_right()`.
- `static_cast<float>` or `static_cast<Sample>` on every K-cast narrowing: `get_tuning_offset()` in `include/FmDecode.h` and `include/NbfmDecode.h`, the eight `main.cpp` lines, `AfSimpleAgc.cpp:45/46`, the smoothing pairs in the three decoders, the `Filter.cpp` `process()` results and `m_a1`, the `IQSample` constructor arguments in `FineTuner.cpp`, `PhaseDiscriminator.cpp` members, `PilotPhaseLock.cpp:93/97` and `MultipathFilter.cpp` (`mu` and `factor`).
- `1.017f` in `FmDecoder::stereo_to_left_right()` (`sfmbase/FmDecode.cpp:306`). See the next section.
- `FineTuner::m_phase_table` is now `std::vector<double>`, so the `phi` store no longer narrows.
- `MultipathFilter`: the member `m_mu` was removed. The step size is a local `const float mu = static_cast<float>(m_alpha / state_mag_sq_sum);`. The `+ 1e-10` offset was removed, because the power gate just above returns unless `state_mag_sq_sum / m_filter_order >= adapt_power_min` (0.1), and the negated comparison also rejects NaN. The comment on the estimated size of mu moved from the constructor to `update_coeff()`.
- `AmDecoder::get_af_agc_current_gain()` was removed for the measurement below and then restored, with an explicit `static_cast<float>`, at the user's request (it is used for measurements). It has no caller, and the rebuilt binary is byte-identical to the one measured.

Checks:

- The `clang-query` matcher from the Method section, rerun on all translation units except `FilterParameters.cpp`, finds no implicit double-to-float conversion located in `main.cpp`, `include/` or `sfmbase/`. Every remaining hit belongs to an explicit cast.
- The cpp-expert agent reviewed the diff. It found no bug. `-Wall -Wextra -Wimplicit-float-conversion -Wshadow -Wreorder` with `/usr/bin/c++` on the changed files gives no double-to-float warning; the debug blocks (`-DDEBUG_MULTIPATH_FILTER -DCOEFF_MONITOR`) still compile. No `auto` was added.
- Release builds with no warnings. `clang-format` clean.

Output comparison, file source, 20 cases (the case list is in the next section). "Old" is `build/` at 7d9f3ca; "new without `1.017f`" is the working tree with only `1.017f` reverted. Two runs of the old binary give byte-identical output in every case, so the decoding is deterministic.

- Old against new without `1.017f`: byte-identical in the 14 cases without the multipath filter, including NBFM, AM, DSB, USB, LSB, CW and WSPR. So the casts, the `f` suffixes and the phase table change do not change output.
- The 6 cases with `-E 100` differ. This is the `+ 1e-10` removal: dividing by `state_mag_sq_sum` instead of `state_mag_sq_sum + 1e-10` changes the float `mu` by 1 ulp in a small fraction of updates (the review estimated 4e-7 to 2e-6 of updates for 1153 and 289 taps), and the adaptive filter carries each such change forward. The differences are below -130 dB relative to the signal:

| Case | Samples | Differing | Max abs diff | Diff to signal (dB) | Mid (dB) | Side (dB) |
|---|---|---|---|---|---|---|
| `piano_iqtest`, `-E 100` | 1919544 | 59.9% | 1.19e-07 | -139.9 | -143.6 | -136.4 |
| `piano_iqtest-a0p5-t5us`, `-E 100` | 1919544 | 76.3% | 1.79e-07 | -136.4 | -142.5 | -132.0 |
| `piano_iqtest-a0p9-t3us`, `-E 100` | 1919544 | 68.0% | 3.87e-07 | -131.6 | -141.6 | -126.4 |
| `piano_iqtest-a1p2-t8us`, `-E 100` | 1919544 | 81.7% | 5.36e-07 | -130.5 | -141.2 | -125.2 |
| JOAK FM, `-E 100` | 5759544 | 75.5% | 1.64e-07 | -137.9 | -143.2 | -131.2 |
| InterFM, `-E 100` | 9599544 | 75.8% | 2.68e-07 | -137.2 | -141.1 | -130.9 |

  The status lines with the same block number agree in every case without `-E`. With `-E`, a few lines differ in the last printed digit of the pilot level (for example 0.103570 against 0.103569).

AM broadcast recordings (added at the user's request): 30 s of IQ from the local Airspy HF+ at 594 kHz and 810 kHz, recorded with `airspyhf_rx -a 768000` (float32, station at the IQ center), decoded with `-m am` and `-f default` or `-f wide` through the file source (`freq=594000` or `810000`, `srate=768000`, `raw`, `format=FLOAT`), 48 kHz mono float32 output (`-F`):

| Station | Filter | Old against old (second run) | Old against new without `1.017f` | Old against new |
|---|---|---|---|---|
| 594 kHz | default | identical | identical | identical |
| 594 kHz | wide | identical | identical | identical |
| 810 kHz | default | identical | identical | identical |
| 810 kHz | wide | identical | identical | identical |

All 16 runs exited with 0. The recordings carry program audio: IF about -58 dB (594 kHz) and -38 dB (810 kHz), AF RMS about -21 dBFS and -18 dBFS. The status values on the blocks printed by both runs are identical. This is the expected result: none of the changes is on the AM path except the `f` suffixes and casts, which do not change values, and `1.017f` is only on the FM stereo path.

## Effect of `1.017f` on decoded FM broadcasts

### The change

In `FmDecoder::stereo_to_left_right()` (`sfmbase/FmDecode.cpp:306`), `Sample s = 1.017 * samples_stereo[i];` became `Sample s = 1.017f * samples_stereo[i];`. Then `L = m + s` and `R = m - s`, as before.

- Before: the float sample is promoted to double, multiplied by the double 1.017 and rounded to float.
- After: one float multiply by `1.017f`, which is 1.0169999599456787109375, 3.94e-8 (relative) below 1.017.

The L-R boost factor therefore changes by 3.94e-8 relative, which is 3.4e-7 dB, and the rounding is now done once in float with the slightly different factor. Each `s` changes by at most 1 ulp, and the change is carried into `L` and `R`.

The function is only used for FM stereo output when stereo is detected. It is not used with `-M` (mono), with `-X` (pilot shift: `mono_to_left_right()` is used instead), or for NBFM and the AM modes.

### Method

- Three Release builds with the project build compiler (`/usr/bin/c++`, Apple clang 21.0.0, `-O3 -ftree-vectorize`): old (`build/` at 7d9f3ca), new without `1.017f` (all other changes in the previous section), and new (all changes). Comparing the last two isolates the effect of `1.017f`.
- File source decodes with raw float32 output (`-F`), 48 kHz stereo:
  - `piano_iqtest.wav` (FM 82.5 MHz test signal) with no option, `-X`, `-U`, `-M` and `-E 100`;
  - the three multipath test files `piano_iqtest-a0p5-t5us.wav`, `-a0p9-t3us.wav` and `-a1p2-t8us.wav` with `-E 100`;
  - the JOAK FM and InterFM broadcast recordings, each without and with `-E 100`;
  - the 89.7 MHz broadcast recording (`AirSpy_20260727_125800Z_89700kHz_IQ.wav`, 400 s);
  - `piano_iqtest.wav` with `-m nbfm`, `am`, `dsb`, `usb`, `lsb`, `cw` and `wspr`.
- The float32 outputs were compared with a numpy script written by the numpy-expert agent (`f32cmp.py`, a temporary script that is not kept): bit-exact count of differing samples, maximum absolute difference, ULP distance, and the RMS of the difference relative to the RMS of the signal, for L, R, all samples, mid `(L+R)/2` and side `(L-R)/2`.
- 16-bit output (`-W`) was compared for `piano_iqtest.wav` and the JOAK FM recording, with `cmp` and `sox ... stats` on the difference.
- The status lines (ppm, IF, AF and pilot) were compared on the block numbers printed by both runs.

### Results

`1.017f` changes the output in the 11 FM stereo cases and in no other case. `-M`, `-X`, NBFM and the AM modes are byte-identical.

| Case | Samples | Differing | Max abs diff | Diff to signal (dB) | Mid (dB) | Side (dB) |
|---|---|---|---|---|---|---|
| `piano_iqtest` | 1919544 | 26.3% | 5.96e-08 | -147.8 | -153.8 | -143.5 |
| `piano_iqtest`, `-U` | 1919544 | 26.2% | 5.96e-08 | -147.8 | -153.9 | -143.4 |
| `piano_iqtest`, `-E 100` | 1919544 | 26.6% | 5.96e-08 | -147.7 | -153.8 | -143.5 |
| `piano_iqtest-a0p5-t5us`, `-E 100` | 1919544 | 26.3% | 5.96e-08 | -147.8 | -153.9 | -143.4 |
| `piano_iqtest-a0p9-t3us`, `-E 100` | 1919544 | 25.8% | 5.96e-08 | -148.0 | -154.2 | -143.4 |
| `piano_iqtest-a1p2-t8us`, `-E 100` | 1919544 | 25.5% | 5.96e-08 | -148.1 | -154.2 | -143.3 |
| JOAK FM | 5759544 | 24.2% | 2.98e-08 | -150.2 | -157.1 | -143.0 |
| JOAK FM, `-E 100` | 5759544 | 24.3% | 2.98e-08 | -150.2 | -157.0 | -143.0 |
| InterFM | 9599544 | 19.4% | 5.96e-08 | -150.6 | -157.3 | -142.1 |
| InterFM, `-E 100` | 9599544 | 21.5% | 5.96e-08 | -149.9 | -156.5 | -142.7 |
| 89.7 MHz recording | 19199544 | 14.4% | 5.96e-08 | -152.4 | -159.4 | -141.9 |

Samples are L and R values (two per frame). "Diff to signal" is `20 * log10(rms(A - B) / rms(A))` over all samples.

- In every case the largest change is at most 2^-24 (5.96e-8), which is 1 ulp for values between 0.5 and 1, and half of a 24-bit LSB.
- 14% to 27% of the output samples change. The others are unchanged because the 1-ulp change of `s` disappears when `m + s` and `m - s` are rounded.
- The ULP distance is large (up to about 8e8) only for samples very close to zero, where `m + s` or `m - s` almost cancels. The absolute difference there is still at most 5.96e-8.
- The side signal changes by -142 to -143 dB relative to its RMS. The mid signal changes by -154 to -159 dB; it changes at all only because `L` and `R` are rounded separately.
- 16-bit WAV output (`-W`): 96 of 1919544 samples (`piano_iqtest`) and 142 of 5759544 samples (JOAK FM) differ, each by 1 LSB (peak difference -90.3 dBFS, RMS of the difference -133 to -136 dB).
- The status lines with the same block number are identical in all cases.

Speed: the evaluation above found that the loop now uses 4-lane float multiplies instead of 2-lane double multiplies with conversions. The decode-time summary shows a mean of 0.5 to 0.6 ms per 5.3 ms block for all three builds. That log resolution (0.1 ms) cannot show a difference of a few instructions per sample, and no separate benchmark was run.

### Conclusion

`1.017f` changes the decoded FM stereo output only by rounding: at most 5.96e-8 per sample, about -148 to -152 dB below the signal, and 1 LSB in about 1 of 20000 to 40000 samples of 16-bit output. The 3.94e-8 relative change of the boost factor itself is far below any separation effect. The change is inaudible, and the output is no longer byte-identical to builds before this change.

## Conversions in some instantiations or through macros only

- None of the 6003 conversions occurs only in a template instantiation. The three hits in `include/AmDecode.h`, `include/FmDecode.h` and `include/NbfmDecode.h` are in non-template inline member functions, each seen in two translation units and listed once. The templates in the project (`DataBuffer`, `MovingAverage`, `StderrLog`, `FileSource.cpp:227`) contain no double-to-float conversion in any instantiation.
- No conversion happens inside a macro body. `M_PI` (system header `math.h`) appears in the expression at `sfmbase/PhaseDiscriminator.cpp:28`; the conversion applies to the whole product, and the row is reported at the project line. `MF_ALPHA` and `MF_ALPHA_MAX` in `include/MultipathFilter.h` are double literals assigned to `static constexpr double`, so they involve no conversion.
- Float scalar arguments of VOLK functions (`volk_32f_s32f_multiply_32f` in `Utility::adjust_gain`, `volk_32fc_s32f_atan2_32f` and `volk_32f_s32f_32f_fm_detect_32f` in `PhaseDiscriminator.cpp`) receive `float` values already (`float gain`, `m_normalize_factor`, `m_boundary`). The conversions happen earlier, at the member initializers in the rows for `PhaseDiscriminator.cpp:28` and `:30`.
- `IQSample` constructor calls with double arguments: only `FineTuner.cpp:47` (two arguments). There are no `float` template arguments with double values, no `long double` conversions, and no `std::complex<double>` to `std::complex<float>` conversions in project code.

## Notes: what looked like a conversion and was excluded

- Explicit casts: `static_cast<Sample>(output0[i])` (`sfmbase/AudioResampler.cpp:68`), `static_cast<float>(output0_re[i])` and `static_cast<float>(output0_im[i])` (`sfmbase/IfResampler.cpp:80`), and `static_cast<float>(std::pow(10.0, (-3.0 / 20.0)))` (`sfmbase/NbfmDecode.cpp:93`). The AST holds an inner implicit cast marked `part_of_explicit_cast` for each; they were removed on purpose. The double literals inside the `std::pow` call are arguments to a `double` parameter, so they are not conversions either.
- Literals with an `f` suffix (for example `0.0f`, `1.0f`) are float already.
- Float to double promotions: `-Wdouble-promotion` reports 39 distinct project source lines (for example `float * double` products where the float operand is promoted). They are the reverse direction and are not listed. The narrowing back to float at the end of such expressions is listed (for example `Sample x2 = x * m_current_gain`).
- Integer to float conversions (for example `m_baseband_mean(0)` and `m_baseband_level(0)` in `AmDecode.cpp:29-30`, `MfCoeff(1, 0)` in `MultipathFilter.cpp`) are not double-to-float and are not listed.
- Compound assignments with a float left-hand side and a double right-hand side: none exist in the project sources. The compound assignments that mix types in the project all have a `double` left-hand side.
- Conversions to `double` or to `long double` from float and integer types are outside the question.

A fix for any entry would usually be an `f` suffix on the literal or a `static_cast<float>` of the expression. This report proposes no change.

## Items that could not be determined

- The non-Apple branch (`#else` of `#ifdef __APPLE__`, `sfmbase/RealtimeThread.cpp` lines 637-689; the other `__APPLE__` blocks have no `#else`) and the branch `#if VOLK_VERSION < 030100` of `MultipathFilter.cpp` (inactive with the installed VOLK 3.3) were not parsed. Both were read by hand: the VOLK branch contains no floating literal, and the non-Apple branch holds only empty stub definitions with unnamed `double` parameters, so neither contains a double-to-float conversion.
- Category C rows are listed as possibly lossy; whether a specific value changes at run time depends on the data.
