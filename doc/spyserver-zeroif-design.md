# SpyServer source: Fs/4 shift for zero-IF servers (plan)

Status: implemented on 2026-12-09 (section 9, steps 2 to 4) and
committed to `dev` with the code (section 9, step 5). This plan was kept
in `work/` (untracked) until then and moved to `doc/` for the commit.
Written 2026-12-09 against `dev` at
`0ce5985`. Revised the same day with the user's answers to the three open
questions (section 8.1): all yes. Decision 1 (R2/Mini) was then reversed
by the user after a survey of libairspy and the Airspy firmware (section
2.4): R2/Mini servers are low IF and get no shift by default.

## 1. Purpose

The SpyServer source (`-t spyserver`) never applies the Fs/4 shift:
`SpyServerSource::is_low_if()` always returns true. That is correct for an
Airspy HF+ server at a low-IF rate (384000 Hz on server D, the setup in
current use). For a zero-IF server, the device's DC spike sits at the IQ
center, and the IQ center is the station frequency. This plan reuses the
existing Fs/4 mechanism of `main.cpp` for every zero-IF server, as is done
for the zero-IF sources attached locally.

## 2. Background

### 2.1 The memo this plan is based on

- Current use is HF+ servers only, preferably at low-IF rates, so the DC
  spike is not a problem today.
- Server-side decimation does not remove the DC spike.
- The spike occurs on HF+ servers at zero-IF rates (768000 Hz and higher),
  and at all base rates of Airspy R2/Mini and RTL-SDR servers. (The R2/Mini
  part was later revised; see section 2.4.)
- Zero IF is the same condition as "the base (not decimated) sample rate is
  768000 Hz or higher".
- The fix: apply the existing Fs/4 shift whenever the server is zero IF.
  The shift works on zero-IF SDRs attached directly, so it should also work
  on their IQ streams sent over the network.

### 2.2 Observed server behavior that the plan relies on

These were recorded in the earlier tests (design memo, section 11).

- With control, `IQ_FREQUENCY` moves the device center to exactly the
  requested IQ center, with no CLIENT_SYNC. The DC spike is therefore at the
  center of the IQ stream at every decimation, which is why decimation does
  not help. This was observed on server D only (HF+, 384000 Hz).
- Without control, the device center belongs to another client. The
  IQ center can be set anywhere inside the window of the last CLIENT_SYNC.
- The base rate is DEVICE_INFO's MaximumSampleRate. The IQ rate is
  `MaximumSampleRate >> decimation`.

### 2.3 How the local sources do it

- `main.cpp:949` sets `enable_fs_fourth_downconverter = !is_low_if()`,
  read once after `configure()`.
- The source tunes to `freq - Fs/4`, so the station arrives at `+Fs/4`.
  `FourthConverterIQ(false)` (`include/FourthConverterIQ.h`) moves it to 0
  and the DC spike to `-Fs/4`. The IF resampler then removes the spike.
- `RtlSdrSource::configure()` always does this (`is_low_if()` is false).
- `AirspyHFSource` does it when `airspyhf_is_low_if()` is 0.
- `AirspySource::is_low_if()` returns true with the comment "Airspy
  R2/Mini are always using Low-IF by definition". The survey in 2.4
  confirms this, and the plan treats R2/Mini servers the same way
  (section 8.1, item 1).

For FM, the decoder rate is 384000 Hz. The local HF+ at 768000 Hz puts the
station at +192000 Hz, and the spike ends up at -192000 Hz. That is the
Nyquist frequency of the 384000 Hz output, so the resampler's low-pass
filter removes it. This plan copies that geometry.

### 2.4 How the Airspy R2/Mini produce IQ (survey, 2026-12-09)

From the source code of libairspy (`airspyone_host`) and the Airspy
firmware (`airspyone_firmware`) on GitHub:

- `airspy_set_freq()` (`libairspy/src/airspy.c`) sends the requested
  frequency to the device unchanged.
- The firmware's R820T driver (`common/r820t.c`) sets
  `lo_freq = freq + priv->if_freq`. The tuner outputs a real IF, and the
  ADC samples it as real samples.
- The IF is a quarter of the ADC clock (`common/airspy_nos_conf.c`,
  `common/airspy_mini_conf.c`): 5 MHz at 10 MSPS (20 MHz ADC), 1.25 MHz
  at 2.5 MSPS, 3 MHz at 6 MSPS, 1.5 MHz at 3 MSPS.
- libairspy converts the real samples to IQ (`iqconverter_float.c`,
  `iqconverter_int16.c`): first DC removal on the real samples (a running
  average with coefficient 0.01, subtracted; a one-pole high-pass), then
  a translation by a quarter of the ADC rate, then a half-band filter and
  decimation by 2.
- Result: the tuned frequency is at 0 Hz in the IQ stream. The ADC's DC
  is removed before the translation, and without that removal it would
  land at the band edge, not at the center. The analog DC offset and LO
  leakage that cause the RTL-SDR spike cannot reach the IQ center.
- The Airspy R2 and Mini product pages describe a "low-IF architecture"
  with "no IQ imbalance, DC offset or 1/F noise at the center of the
  spectrum".
- Forum reports of a center spike on Airspy receivers exist, but the
  threads found were not readable (login required), and one says that
  the Airspy and Airspy Mini do not have the DC problem. The code alone
  cannot rule out a spur at exactly a quarter of the ADC clock in the
  analog path, which would land at the IQ center.
- SpyServer is not open source, so whether it uses libairspy's conversion
  is not confirmed. Test 7.2 item 5 checks it.

The local `-t airspy` source asks for `AIRSPY_SAMPLE_FLOAT32_IQ`
(`sfmbase/AirspySource.cpp:123`), that is, this conversion, and applies
no Fs/4 shift.

Sources:
- https://github.com/airspy/airspyone_host (`libairspy/src/airspy.c`,
  `iqconverter_float.c`, `iqconverter_int16.c`)
- https://github.com/airspy/airspyone_firmware (`common/r820t.c`,
  `common/airspy_nos_conf.c`, `common/airspy_mini_conf.c`)
- https://airspy.com/airspy-r2/ and https://airspy.com/airspy-mini/

## 3. Rules

1. **Zero-IF server:** `MaximumSampleRate >= 768000` and the device type
   is not Airspy R2/Mini (`DeviceType::AirspyOne`), or the device type is
   RTL-SDR (`DeviceType::RTLSDR`) at any base rate. This covers HF+
   servers at 768000 Hz and higher, all RTL-SDR servers, and servers of
   unknown device types at 768000 Hz and higher. Airspy R2/Mini servers
   are low IF (section 2.4, section 8.1, item 1). The RTL-SDR clause
   matters only for base rates below 900 kHz, which are not practical
   for a SpyServer and are not considered further (section 8.1, item 2).
2. **Shift on:** a zero-IF server whose chosen IQ rate is at least twice
   the demodulator rate (`2 * get_target_rate()`). That is 768000 Hz for
   FM, and 96000 Hz for AM, NBFM, CW, WSPR, USB, LSB and DSB.
3. **IQ center with the shift:** `freq - Fs_iq / 4`, where `Fs_iq` is the
   chosen IQ rate (not the base rate). The shift must use the rate of the
   samples that `FourthConverterIQ` processes.
4. **Low-IF server:** unchanged. The IQ center is `freq` and there is no
   shift. Server D at 384000 Hz and all Airspy R2/Mini servers fall here,
   so current use is not affected.

## 4. Design

### 4.1 Choosing the IQ rate (`choose_decimation()`)

- Automatic choice on a zero-IF server: the largest stage whose rate is at
  or above `2 * target`. If no stage reaches it, use the highest allowed
  rate, turn the shift off, and print a warning (see 4.6).
- Explicit `srate=` or `decimation=`: accepted as now. If the server is
  zero IF and the rate is below `2 * target`, turn the shift off and print
  a warning that the DC spike is at the station frequency.
- The existing "below the demodulator rate" warning stays.

Without rule 2, a 384000 Hz IQ stream would put an FM station at +96000 Hz.
The station's signal reaches about +224000 Hz, beyond the 192000 Hz Nyquist
frequency, and folds over.

### 4.2 IQ center frequency

- New member `std::uint32_t m_iq_request`: the IQ center sent in
  `IQ_FREQUENCY`. It is `freq - Fs_iq / 4` with the shift, and `freq`
  without it.
- `m_confFreq` stays the station frequency. `main.cpp` prints it as "tuned
  for", and prints `get_frequency()` (the IQ center) as "device tuned for"
  when the two differ, as it does for RTL-SDR.
- `check_frequency()` checks `m_iq_request` against the handshake window
  and the device range. It runs after `choose_decimation()` already
  (`SpyServerSource.cpp:281`). Compute the shift in integer arithmetic, as
  `RtlSdrSource` does, and fail with a clear message if `freq < Fs_iq / 4`.
- Every use of `m_confFreq` as "the requested IQ center" changes to
  `m_iq_request`:
  - `configure_session()` (the `IQ_FREQUENCY` setting and
    `m_iq_frequency`);
  - `handle_client_sync()` (the comparison and the resend);
  - `settle()` (the window check, and `prev.iq_center_frequency` and
    `prev.device_center_frequency` with control).
- Messages that print the request say both values when they differ, for
  example "IQ center 99808000 Hz (freq 100000000 Hz - Fs/4)".

### 4.3 Interface to `main.cpp`

- New member `bool m_fs4_shift`, set in `configure()`.
- `is_low_if()` returns `!m_fs4_shift`. Its comment in `SpyServerSource.h`
  changes to match.
- `main.cpp` needs no change: it reads `is_low_if()` after `configure()`,
  and `get_frequency()` returns the IQ center, which is used as the
  `tuner_freq` for the ppm estimate, as for RTL-SDR.

### 4.4 Control and other clients

- With control, the device center follows `m_iq_request`, so the spike
  ends up at `-Fs_iq / 4` after the shift and the resampler removes it.
- Without control, the shift is still applied. The spike is at the device
  center chosen by the other client, and the shift does not change its
  distance from the station. Applying the shift in both cases keeps one
  decision at `configure()`. Control can change during the stream, but
  `main.cpp` reads `is_low_if()` only once.
- The window check uses `m_iq_request`, so a station near the edge of
  the window can now fail where it passed before. The error message
  should name both frequencies.

### 4.5 DC spike warning (`warn_dc_spike()`)

This replaces the device-type rule of `ab86d0b`.

- Skip on a low-IF server (rule 1, whatever `ifshift=` says), or when a
  center is 0. Airspy R2/Mini servers are skipped, as they have been since `ab86d0b`.
- Otherwise, warn when `|device_center - m_confFreq| < 5000`, that is,
  when the spike is near the station rather than near the IQ center.
- With control and the shift, the distance is `Fs_iq / 4` (at least
  24000 Hz), so there is no warning.
- With the shift off (rate too low), the distance is 0 with control, and
  the warning is printed. That case is also covered by the warning in 4.1,
  so print only one of them.

### 4.6 Messages

- `print_specific_parms()` adds one line, for example:
  `SpyServer: zero-IF server (base rate 768000 Hz); Fs/4 shift on, IQ
  center 99808000 Hz`.
- Configure-time warnings, all printed before streaming:
  - "zero-IF server, but IQ rate {} Hz is below {} Hz; the Fs/4 shift is
    off and the DC spike is at the station frequency";
  - "freq={} is too low for the Fs/4 shift at IQ rate {} Hz" (an error).

### 4.7 Configuration key `ifshift=`

`ifshift=auto|on|off`, default `auto` (the rules of section 3). Decided
by the user (section 8.1, item 3).

- `on` forces the shift, also on a low-IF server, and fails at
  `configure()` if the IQ rate is below `2 * target`. In the automatic
  rate choice, `on` applies the `2 * target` rule of 4.1.
- `off` disables the shift: the IQ center is `freq`, and the rate choice
  uses `target` as now.
- Any other value is a `configure()` error.

The key allows A/B tests (`on` on R2 and Mini servers, `off` on RTL-SDR
and zero-IF HF+ servers), and a fallback to the current behavior on a
slow link (section 5).

## 5. Cost

Auto-chosen IQ rates for the FM target (384000 Hz). Network rates exclude
the protocol overhead. Sample sizes: float 8 bytes, int16 4 bytes, uint8 2
bytes.

| Server (base rate)  | Format | IQ rate now | Rate now   | IQ rate with shift | Rate with shift | Fs/4      |
|---------------------|--------|-------------|------------|--------------------|-----------------|-----------|
| HF+ (384000)        | int16  | 384000      | 12.3 Mb/s  | 384000 (no shift)  | 12.3 Mb/s       | -         |
| HF+ (768000)        | int16  | 384000      | 12.3 Mb/s  | 768000             | 24.6 Mb/s       | 192000    |
| HF+ (912000)        | int16  | 456000      | 14.6 Mb/s  | 912000             | 29.2 Mb/s       | 228000    |
| RTL-SDR (2400000)   | uint8  | 600000      | 9.6 Mb/s   | 1200000            | 19.2 Mb/s       | 300000    |
| R2 (10000000)       | int16  | 625000      | 20.0 Mb/s  | 625000 (no shift)  | 20.0 Mb/s       | -         |
| Mini (6000000)      | int16  | 750000      | 24.0 Mb/s  | 750000 (no shift)  | 24.0 Mb/s       | -         |

With `ifshift=on`, the R2 at 10000000 Hz would use 1250000 Hz (40.0 Mb/s,
Fs/4 312500 Hz) and the Mini at 6000000 Hz 1500000 Hz (48.0 Mb/s, Fs/4
375000 Hz).

For AM-type modes (target 48000 Hz) the minimum is 96000 Hz. For an
HF+ server at 768000 Hz, that is 96000 Hz with a 24000 Hz shift.

- The network rate doubles on zero-IF servers (HF+ at 768000 Hz and
  higher, RTL-SDR). This matters for item 11 (Wi-Fi or a slow link).
- CPU: `FourthConverterIQ` only swaps and negates samples. The IF
  resampler's cost scales with its input rate, so it also roughly
  doubles.
- With `ifshift=on`, the Mini's 750000 Hz stage is just below the
  768000 Hz limit. At 750000 Hz the spike would end up at -187500 Hz,
  inside the 384000 Hz output band (±192000 Hz). Rule 2 rejects that rate
  on purpose.

## 6. Changes by file

- `include/SpyServerSource.h`:
  - add `m_iq_request` and `m_fs4_shift`;
  - change `is_low_if()` and its comment;
  - update the comments of `settle()` and `warn_dc_spike()`.
- `sfmbase/SpyServerSource.cpp`:
  - add `constexpr std::uint32_t zero_if_min_base_rate = 768000;` with a
    comment that gives the reason, and a function for rule 1 (base rate
    and device type);
  - `Settings`: the `ifshift=` value; `parse_configuration()` parses it;
  - `choose_decimation()`: rules 1 and 2, `ifshift=`, and the warning;
  - new step after `choose_decimation()`: compute `m_iq_request`;
  - `check_frequency()`, `configure_session()`, `handle_client_sync()`,
    `settle()`: use `m_iq_request`;
  - `warn_dc_spike()`: the rule of 4.5; its comment on R2/Mini cites
    the real-IF conversion of section 2.4;
  - `print_specific_parms()`: the line of 4.6.
- `main.cpp`: no change to the signal path. Add `ifshift=` to the
  `-t spyserver` help text.
- `README.md`: the SpyServer section (DC spike, rate choice, network
  rates, `ifshift=`).
- `CHANGES.md`: a new entry.
- `doc/spyserver-source-design.md`: sections 3.4, 4, 8 and 10, plus a new
  decided item for the shift.
- `doc/spyserver-protocol.md`: the observed device-center behavior, if it
  is confirmed at decimation > 0 (section 7.2).

C++ review by cpp-expert before the commit, as with the earlier changes.

## 7. Tests

### 7.1 Harness (`work/spyserver-harness`, fake server)

Add cases to `streamtest.cpp` and `srctest.cpp`:

1. HF+ at a base rate of 384000, FM: `IQ_FREQUENCY == freq`,
   `is_low_if()` true, no warning (current behavior).
2. HF+ at a base rate of 768000, FM: decimation 0,
   `IQ_FREQUENCY == freq - 192000`, `is_low_if()` false,
   `get_frequency() == freq - 192000`.
3. R2 at a base rate of 10000000, FM: IQ rate 625000,
   `IQ_FREQUENCY == freq`, `is_low_if()` true (low IF). With
   `ifshift=on`: IQ rate 1250000, `IQ_FREQUENCY == freq - 312500`.
4. RTL-SDR at a base rate of 2400000, AM: IQ rate 150000,
   `IQ_FREQUENCY == freq - 37500`.
5. Zero IF with explicit `srate=384000` (FM): shift off, one warning.
6. `freq` below `Fs_iq / 4`: configure fails with the message of 4.6.
7. Shift on, `freq - Fs/4` outside the handshake window while `freq`
   is inside: configure fails, and the message names both frequencies.
8. Mid-stream: a CLIENT_SYNC with a different IQ center causes a resend
   of `freq - Fs/4`, not `freq`.
9. Warning with control and the shift on: none. Without control, with a
   device center within 5000 Hz of `freq`: one warning. With a device
   center within 5000 Hz of `freq - Fs/4` but not of `freq`: none.
10. `ifshift=`: `off` on a zero-IF server (IQ center `freq`, rate chosen
    for `target`); `on` on a low-IF server with a stage at or above
    `2 * target` (shift on); `on` with an explicit rate below
    `2 * target` (configure fails); an invalid value (configure fails).
11. R2 at a base rate of 10000000 Hz, without control, device center
    within 5000 Hz of `freq`: no warning (low IF), also with
    `ifshift=on`.
12. A server of unknown device type at a base rate of 768000 Hz, FM:
    shift on (rule 1).

### 7.2 Real servers

1. **Server D, unchanged (384000 Hz):** a short FM run. The output must
   be the same as at `0ce5985`: no shift, same IQ center, same level.
2. **An HF+ server at a base rate of 768000 Hz** (server D reconfigured,
   if the user agrees): an FM run with the shift, compared with a local
   `-t airspyhf srate=768000` run at the same frequency (level, stereo
   lock, ppm), as in item 4.
3. **Device center at decimation > 0:** with control, connect a second
   client so that a CLIENT_SYNC reports the device center. Confirm that
   it equals the IQ center at decimation 1 and 2 as well. Rule 3 depends
   on this.
4. **Item 2 (RTL-SDR server):** FM and AM with the shift. Record the
   device center against the IQ center, to see whether the server applies
   its own offset (see section 8.2, item 2).
5. **Item 1 (R2/Mini server):** an A/B test with `ifshift=auto` (no
   shift) and `ifshift=on`, comparing the spectrum near the station
   frequency and the audio. It confirms that the server's IQ stream has
   no spike at the center (section 2.4), that is, that SpyServer keeps
   libairspy's conversion. If a spike shows up, revisit rule 1.
6. **Item 11 (slow link):** repeat with the doubled rate.

## 8. Decisions and risks

### 8.1 Decided by the user (2026-12-09)

1. **R2/Mini servers are low IF; no shift by default** (revised).
   First decided as zero IF, following the memo. Reversed by the user
   after the survey in section 2.4: libairspy converts a real IF and
   removes the DC before the translation, so the tuned frequency at the
   IQ center has no DC spike. This agrees with
   `AirspySource::is_low_if()` ("always using Low-IF by definition") and
   the `warn_dc_spike()` comment ("Airspy R2 and Mini sample a real
   IF"). `ifshift=on` remains available, and test 7.2 item 5 confirms
   the result on a real server.
2. **RTL-SDR servers are zero IF at any base rate** (rule 1). An
   RTL-SDR can run at 225001 to 300000 Hz, but base rates below 900 kHz
   are not practical for a SpyServer and are ignored: no special
   handling, no test. If such a server appears, rule 2 turns the shift
   off and warns.
3. **Add `ifshift=auto|on|off`** (section 4.7).

### 8.2 Risks

1. **HF+ at zero IF.** The `warn_dc_spike()` comment says libairspyhf
   removes the DC offset at rates above 650000 Hz and shifts the IF by
   5 kHz. The local `AirspyHFSource` applies the Fs/4 shift at these
   rates anyway, so the plan follows it. Test 7.2 item 2 confirms it.
2. **Server-side offset.** If a server already offsets the device center
   from the IQ center for zero-IF devices, by some X, the spike would be
   `|X - Fs_iq / 4|` from the station after the shift. Server D (HF+)
   showed no offset; RTL-SDR is untested (7.2 item 4). With control, no
   CLIENT_SYNC shows the device center, so the warning cannot catch this
   case.
3. **Decimation > 0.** "The device center equals the IQ center with
   control" was seen on server D only. If the server places the device
   center elsewhere at higher decimations, rule 3 still works as long as
   the spike is not near the station. Test 7.2 item 3.
4. **Sequence gaps.** `FourthConverterIQ` keeps its phase across blocks
   but not across lost IQ messages. A gap whose length is not a multiple
   of 4 samples adds a phase step to the converted stream. The gap itself
   already interrupts the signal, so this adds nothing audible. No change
   is planned.

## 9. Order of work

1. Done 2026-12-09: the user decided the open questions (section 8.1).
2. Done 2026-12-09: implement 4.1 to 4.7, with harness cases 7.1
   (srctest 116 checks, streamtest 66; ASan/UBSan and TSan). Deviation:
   the DC spike warning compares the device center with the IQ center
   plus the shift (the station actually received), which equals `freq`
   unless another client moved the IQ center. The shift-off warning of
   4.1 is printed at the end of `configure_session()`, and only with
   control; without control the warning of 4.5 covers the case.
3. Done 2026-12-09: cpp-expert review (no bugs; three notes applied);
   clang-format.
4. Server D was at a base rate of 768000 Hz, so item 1 was replaced by
   an A/B run at 768000 Hz (old build, `ifshift=auto`, `ifshift=off`);
   see the design memo, section 11. After the user set server D back to
   384000 Hz, item 1 was run: unchanged apart from the new startup line;
   `ifshift=on` in FM fails as designed; AM with `ifshift=on` (96000 Hz,
   IQ center 786000 Hz) decodes as without it.
5. Done 2026-12-09: README, CHANGES and the design memo updated; this
   plan moved from `work/` to `doc/`; committed to `dev` at the user's
   request.
6. Run the other real-server tests in 7.2 as servers become available.
