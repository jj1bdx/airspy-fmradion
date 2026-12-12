# SpyServer source: Fs/4 shift for zero-IF servers (plan)

Status: implemented on 2026-12-09 (section 9, steps 2 to 4) and
committed to `dev` with the code (section 9, step 5). This plan was kept
in `work/` (untracked) until then and moved to `doc/` for the commit.
Written 2026-12-09 against `dev` at
`0ce5985`. Revised the same day with the user's answers to the three open
questions (section 8.1): all yes. Decision 1 (R2/Mini) was then reversed
by the user after a survey of libairspy and the Airspy firmware (section
2.4): R2/Mini servers are low IF and get no shift by default.
Real-server tests of section 7.2, items 2 and 3, an IQ spectrum check and
local comparisons in FM and AM were done on 2026-12-10. They found no DC spike on an
HF+ at 768000 Hz and no benefit of the shift there (section 10); whether
to treat HF+ servers as low IF is open. Decided on 2026-12-10: HF+
servers get no shift by default; plan in section 11. Implemented
and tested on 2026-12-10 (section 11.6). Section 7.2, item 5 (an Airspy R2
server) was done on 2026-12-11: no spike at the IQ center (section 12).
Section 7.2, item 4 (an RTL-SDR server) was done on 2026-12-11 as well:
no DC spike either, as the server removes DC; the user kept the shift
on by default for RTL-SDR servers (section 13). An Airspy Mini server
was tested on 2026-12-11 as well: no spike at the IQ center, an 8 kHz
comb at other offsets than on the R2 (section 14).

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
  Result (2026-12-11, section 12): no line at the IQ center of an R2
  server at 83.25, 300 and 600 MHz, consistent with libairspy's
  conversion.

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

Changed on 2026-12-10: with `ifshift=auto`, rule 2 no longer applies to
HF+ servers (`DeviceType::AirspyHF`); they get no shift by default at any
base rate, and no DC spike warning (section 11.2).

## 4. Design

### 4.1 Choosing the IQ rate (`choose_decimation()`)

- Automatic choice on a zero-IF server: the largest stage whose rate is at
  or above `2 * target`. If no stage reaches it, use the highest allowed
  rate, turn the shift off, and print a warning (see 4.6).
  Since 2026-12-12 the automatic choice prefers a stage whose rate is an
  integer (`doc/spyserver-source-design.md`, section 5.5, rule 1); this
  plan's cases are all exact.
- Explicit `srate=` or `decimation=`: accepted as now. If the server is
  zero IF and the rate is below `2 * target`, turn the shift off and print
  a warning that the DC spike is at the station frequency (worded "may
  remain at" since `ef9f311`, 2026-12-11; section 13.8).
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
    off and the DC spike is at the station frequency" (since `ef9f311`,
    2026-12-11: "... the DC spike may remain at the station frequency";
    section 13.8);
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
375000 Hz). Both were confirmed on real servers on 2026-12-11
(sections 12 and 14).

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
   Done 2026-12-10 (server D at 768000 Hz): the audio agrees within
   0.03 dB, both stereo; see the design memo, section 11.
3. **Device center at decimation > 0:** with control, connect a second
   client so that a CLIENT_SYNC reports the device center. Confirm that
   it equals the IQ center at decimation 1 and 2 as well. Rule 3 depends
   on this.
   Done 2026-12-10: device center = IQ center at decimations 0, 1 and
   2, except near the ends of the frequency range (section 10).
4. **Item 2 (RTL-SDR server):** FM and AM with the shift. Record the
   device center against the IQ center, to see whether the server applies
   its own offset (see section 8.2, item 2).
   Done 2026-12-11 (server D as an RTL-SDR at 1536000 Hz, uint8 forced):
   device center = IQ center, no server offset; the IQ stream has no DC
   spike. See section 13.
5. **Item 1 (R2/Mini server):** an A/B test with `ifshift=auto` (no
   shift) and `ifshift=on`, comparing the spectrum near the station
   frequency and the audio. It confirms that the server's IQ stream has
   no spike at the center (section 2.4), that is, that SpyServer keeps
   libairspy's conversion. If a spike shows up, revisit rule 1.
   Done 2026-12-11 (server D as an Airspy R2 at 10000000 Hz): no spike;
   rule 1 stands. An 8 kHz comb around the IQ center was found instead;
   see section 12. Done for an Airspy Mini the same day (server D at
   6000000 Hz): no spike; a comb at other offsets; see section 14.
6. **Item 11 (slow link):** repeat with the doubled rate.
   Partly done 2026-12-11: on the RTL-SDR server the doubled rate is
   12.3 Mb/s (uint8, 768000 Hz) with no loss (section 13.7); a real
   slow link is still untested.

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
. **HF+ servers: no shift by default** (2026-12-10, section 11).
   `ifshift=auto` means off for `DeviceType::AirspyHF`; the local
   `AirspyHFSource` is unchanged; no DC spike warning for HF+ servers.

### 8.2 Risks

1. **HF+ at zero IF.** The `warn_dc_spike()` comment says libairspyhf
   removes the DC offset at rates above 650000 Hz and shifts the IF by
   5 kHz. The local `AirspyHFSource` applies the Fs/4 shift at these
   rates anyway, so the plan follows it. Test 7.2 item 2 confirms it.
   Result (2026-12-10, section 10): no DC spike at 768000 Hz on server D
   or on a local HF+, so the shift avoids nothing on HF+.
2. **Server-side offset.** If a server already offsets the device center
   from the IQ center for zero-IF devices, by some X, the spike would be
   `|X - Fs_iq / 4|` from the station after the shift. Server D (HF+)
   showed no offset; RTL-SDR is untested (7.2 item 4). With control, no
   CLIENT_SYNC shows the device center, so the warning cannot catch this
   case.
   Result (2026-12-11, section 13.2): an RTL-SDR server showed no offset
   either (device center = IQ center at decimations 1, 2 and 4).
3. **Decimation > 0.** "The device center equals the IQ center with
   control" was seen on server D only. If the server places the device
   center elsewhere at higher decimations, rule 3 still works as long as
   the spike is not near the station. Test 7.2 item 3.
   Result (2026-12-10): equal at decimations 0 to 2 on server D, except
   near the ends of the range, where the device center stays inside the
   device limits (section 10).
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
   Items 2 and 3 done 2026-12-10 (section 10); items 4, 5 and 6 need an
   RTL-SDR server, an R2/Mini server and a slow link.
7. Decided 2026-12-10: HF+ servers get no shift by default; plan and
   order of work in section 11. Implemented and tested the same day
   (11.6).

## 10. Results (2026-12-10)

### 10.1 Tests

Details and tables are in the design memo
(`doc/spyserver-source-design.md`), section 11, entries of 2026-12-10.
Server D was an HF+ at a base rate of 768000 Hz; the local HF+ has
firmware R6.0.1-CD.

1. **7.2 item 2:** server D with the shift (IQ center 82308000 Hz for
   82.5 MHz) against a local `-t airspyhf srate=768000` run at the same
   time: audio RMS and peak within 0.03 dB, both stereo. The SpyServer
   run lost 3 IQ messages at the start, probably because both decoders
   started at the same moment; two runs alone had no loss.
2. **7.2 item 3:** with control, the device center equaled the requested
   IQ center at decimations 0, 1 and 2 (82308000, 82404000 and 82452000
   Hz), read through a second client. Near the ends of the frequency
   range this does not hold: at decimation 3 an IQ center of 50000 Hz
   was accepted while the device center stayed at its minimum, 330000 Hz
   (`MaximumBandwidth` / 2). An IQ center outside the window is ignored
   without notice. Rule 3 holds wherever the client can tune.
3. **DC spike at 768000 Hz (risk 8.2, item 1):** IQ captures from server
   D and from the local HF+ (3 s at 81.0, 82.308, 83.7, 105, 106 and 107
   MHz) show no spike at DC: at the quiet frequencies (105 to 107 MHz)
   the DC bins are within about 1 dB of the noise floor. Both sources
   show a residue 2 to 3 dB over the floor at +5 kHz, where libairspyhf's
   5 kHz offset puts the hardware DC after its DC removal. SpyServer
   therefore delivers the HF+ stream after libairspyhf's DC removal.
4. **Local A/B, shift against no shift:** the local HF+ at 768000 Hz
   (zero IF, Fs/4 shift) and at 384000 Hz (low IF), alternated twice per
   station on 82.5, 89.7 and 90.5 MHz, 20 s each. No difference in the
   audio beyond the variation of the program material; the noise
   estimate in quiet passages agreed (-86.2 against -86.3 dBFS in the
   10 to 15 kHz band of L-R at 82.5 MHz). The IF level was 0.3 to 0.4 dB
   higher at 768000 Hz. Decoding took about 9 percent of real time at
. **Local A/B in AM:** the same comparison with `-m am -f wide` on 594,
   810, 954 and 1134 kHz and 6055 kHz, alternated twice, 20 s each. No
   difference beyond the program material and the propagation; the noise
   estimate in quiet passages agreed (-57.9 and -57.4 against -58.0 and
   -58.0 dBFS in 5 to 10 kHz at 594 kHz). The IF level was 0.3 to 0.7
   dB lower at 768000 Hz on medium wave. 6055 kHz was fading, so its
. **AM through server D, `ifshift=on` against `ifshift=off`:** server D
   at 768000 Hz, `-m am -f wide`, the same five stations, alternated
   twice, 20 s each (`on`: 96000 Hz, IQ center 24 kHz below the station;
   `off`: 48000 Hz, IQ center at the station). No difference beyond the
   program material and the propagation. No line from the +5 kHz
   residue appeared in the `off` runs (a percentile check per 11.7 Hz
   bin near 5 kHz); on medium wave the audio floor is far above the
   receiver noise. With `off` the startup DC spike warning was printed
. **FM through server D, `ifshift=on` against `ifshift=off`:** server D
   at 768000 Hz, 80.0, 81.3, 82.5, 89.7 and 90.5 MHz, alternated twice,
   20 s each (`on`: 768000 Hz, IQ center 192 kHz below the station;
   `off`: 384000 Hz, IQ center at the station). All runs stereo. No
   difference beyond the program material: in quiet passages caught by
   both settings the noise estimates agree within about 1 dB (S 5 to
   10 kHz at 82.5 MHz: -84.7 against -84.5 dBFS). No line from the
   +5 kHz residue with `off`, also near the 16-bit floor. The IF level
   differs by 0.2 to 1.2 dB per station with no common sign. `off`
   halves the network rate (about 12.3 against 24.6 Mbit/s in int16) and
. **Startup transient (found by the user by ear):** AM through server D
   with `ifshift=off` starts with a 5 kHz tone of 0.13 to 0.15 s, in all
   13 `off` runs checked (33 to 44 dB over the neighboring bins), and in
   no `on` run. IQ captures of the local HF+ at 6055 kHz show the cause
   at every zero-IF rate (768000, 1024000 and 1475000 Hz): when
   streaming starts, a component at +5 kHz, 15 to 35 dB stronger than
   the carrier, decays with the time constant of libairspyhf's DC
   removal (13.0, 9.8 and 6.8 ms, a rate of 1e-4 per sample), with a
   second step about 0.09 to 0.1 s after the start; gone after 0.13 to
   0.2 s. Through the server the same is expected after each retune
   (inferred). With the shift the component is 19 kHz from the carrier
   in AM, outside the filter. FM shows no such line.

### 10.2 Open decision (decided 2026-12-10: no shift by default for HF+ servers; section 11)

On an HF+ at 768000 Hz the Fs/4 shift avoids no steady DC spike and
makes no measurable difference in the steady-state audio, but it doubles
the IQ rate (and the network rate) and costs more CPU. It does keep the
startup (and retune) transient of 10.1, item 8 out of the AM audio:
without the shift, every AM session through a zero-IF HF+ server starts
with a 5 kHz tone of 0.13 to 0.2 s. A possible change, for the user to
decide:

- Treat HF+ servers (`DeviceType::AirspyHF`) as low IF at every base
  rate, like R2/Mini: no automatic shift, and no DC spike warning. The
  zero-IF rule (rule 1) then covers RTL-SDR and unknown device types
  only. `ifshift=on` stays available.
- The evidence covers one HF+ server and one local unit. The IQ
  captures are VHF only (81 to 107 MHz, 3 s each); the audio
  comparisons cover FM (82.5 to 90.5 MHz) and AM on medium wave and at
  6055 kHz on the local unit, and AM and FM through server D with
  `ifshift=on` and `off` (10.1, items 6 and 7).
- Without the shift, the +5 kHz residue of 10.1, item 3 lands 5 kHz
  from the carrier. Its estimated effect on the audio is below.
- Against the change: the startup transient (10.1, item 8). Keeping
  the shift for HF+ servers at zero-IF rates, as the code does now,
  avoids it at every such rate.

#### Effect of the +5 kHz residue (estimate)

An estimate, not a measurement, of what the +5 kHz residue of 10.1,
item 3 does to the received audio. It matters for the change above:
without the shift, the station sits at the IQ center and the residue is
5 kHz from the carrier.

**Definition.** "re receiver noise" means relative to the receiver
noise in the same audio band. The receiver noise is the noise floor of
the IQ stream away from any signal: about -141 dBFS per Hz on the local
unit at 105 to 107 MHz, from the HF+ front end and ADC and the noise the
antenna picks up. After demodulation it is the hiss in the audio. "-9 dB
re receiver noise in the band" means that the residue's audio power in
that band is 9 dB below the hiss power in the same band. The residue and
the receiver noise are both small disturbances on the same carrier and
scale alike with the carrier level, so the ratio does not depend on the
station's strength (above the FM threshold). On medium wave and HF the
noise actually heard is mostly atmospheric and man-made noise, well
above this floor, so the figures are the worst case there.

**Size of the residue.** The residue's total power is the sum of the
excess over the floor in the 7 bins around +5 kHz. Relative to the noise
density N0 (a²/N0):

| | 105 MHz | 106 MHz | 107 MHz |
|---|---|---|---|
| Local HF+ | 24.5 dB·Hz | 24.1 dB·Hz | 23.9 dB·Hz |
| Server D | 21.8 dB·Hz | 23.4 dB·Hz | 23.7 dB·Hz |

The residue has the power of the receiver noise in a band of 150 to 280
Hz; on the local unit about -117 dBFS. It is spread over about plus or
minus 250 Hz around 4969 Hz, not a pure tone. The estimates below use
a²/N0 = 24 dB·Hz. In a 100 Hz band at 5 kHz the residue's audio line
is then at a²/(2 N0 x 100 Hz), about +1 dB re receiver noise, in every
mode.

**With the shift (current code).** The residue is Fs/4 - 5 kHz from the
station: -187 kHz in FM at 768000 Hz, -19 kHz in AM and NBFM at an IQ
rate of 96000 Hz. That is outside the channel filters (the AM wide and
NBFM default IF filters attenuate by more than 99 dB at 9 to 10 kHz). No
effect in any mode.

**Without the shift (station at the IQ center).** C is the carrier
level in dBFS.

FM broadcast (50 µs deemphasis, audio to 15 kHz):

| Audio band | Quiet passage, mono | Quiet passage, stereo | Modulated program |
|---|---|---|---|
| 0 to 4.5 kHz | nothing | nothing | noise rises < 0.01 dB |
| 4.5 to 5.5 kHz | line, -9 dB re receiver noise | about -29 dB (L-R noise dominates) | < 0.01 dB |
| 5.5 to 15 kHz | nothing | pilot products at 14 kHz, about 12 dB below the 5 kHz line | < 0.01 dB |
| 0 to 15 kHz | -21 dB re receiver noise | about -40 dB | < 0.01 dB |

- Relative to 100 percent modulation (75 kHz), the line is at
  a² - C - 28.9 dB: -132 dB at C = -14 dBFS (82.5 MHz), -115 dB at
  C = -31 dBFS (89.7 MHz), -68 dB at the FM threshold (about -78 dBFS,
  10 dB CNR in 200 kHz).
- During modulation the station's deviation spreads the residue over
  about 200 kHz, where it adds noise 29 dB below the receiver noise.

NBFM (default IF filter; audio filter -0.4 dB at 5 kHz and -4.7 dB at
6 kHz; no deemphasis):

| Audio band | Unmodulated carrier | Voice |
|---|---|---|
| 0.3 to 4.5 kHz | nothing | noise rises about 0.05 dB |
| 4.5 to 5.5 kHz | line, -9 dB re receiver noise | about 0.05 dB |
| Whole audio band (to about 5.5 kHz) | -11 dB re receiver noise | about 0.05 dB |

- In its critical band (about 700 Hz around 5 kHz), the line is about
  7.5 dB below the hiss, so it is probably masked. This is the mode
  closest to audibility.
- Relative to plus or minus 5 kHz deviation, the line is at a² - C:
  -28 dB for a carrier at the threshold (about -89 dBFS; the hiss there
  is 11 dB stronger than the line), -57 dB at C = -60 dBFS.

AM (envelope detection, 100 µs deemphasis, wide filter flat to about
6 kHz; the line does not spread with modulation):

| Audio band | At any time |
|---|---|
| 0 to 4.5 kHz | nothing |
| 4.5 to 5.5 kHz | line, -9 dB re receiver noise |
| 5.5 to 8 kHz | nothing |
| 0 to 8 kHz | about -23 dB re receiver noise |

- Relative to 100 percent modulation at 1 kHz, the line is at
  a² - C - 9 dB. With the carrier levels of the AM A/B: -92 dB at
  954 kHz (C about -34 dBFS), -67 dB at 594 and 1134 kHz (about
  -59 dBFS), -64 to -55 dB at 6055 kHz (-50 to -62 dBFS), and about
  -50 dB in the deepest fades seen (-76 dBFS).

**Limits.** a²/N0 comes from 3 s captures at 105 to 107 MHz only, on
one local unit and server D, at the gain that `airspyhf_rx` and the
server used. The HF+ has a separate HF front end, and the residue at
medium wave and HF was not measured. The estimate uses a linear
small-interferer approximation and treats the residue as a narrow line.
The FM and NBFM spreading figures assume an even spread over the
occupied bandwidth. The audibility remark is a rule of thumb; nothing
was listened to.
The estimate covers the steady state only. The startup transient of
10.1, item 8 is much stronger (15 to 35 dB over the carrier at its
start) and audible in AM; see above.

**Check (10.1, item 6).** In AM through server D with `ifshift=off`, the
residue lands 5 kHz from the carrier. No line showed in a percentile
spectrum with 11.7 Hz bins, where the estimate predicts about +2 dB per
bin over the receiver noise: on medium wave the audio floor is far
higher, so the line is buried, as expected.
In FM through server D with `ifshift=off` (10.1, item 7) no line showed
either, also in passages near the 16-bit floor: on strong stations the
hiss from the receiver noise, and with it the residue, is at or below
that floor.

**Result.** Without the shift, the residue's worst case is a faint 5 kHz
line under the hiss of an unmodulated NBFM carrier. In FM and AM it is
21 dB or more below the receiver noise over the audio band. It affects
no audio band other than 4.5 to 5.5 kHz, and modulation masks or
spreads it.

#### Is the steady residue at the 16-bit noise limit? (2026-12-10)

A claim checked at the user's request: "after the startup transient,
the residue at +5 kHz is at about -96 dB, the 16-bit noise limit, so it
can stay in the passband". The conclusion holds; the reason does not.

- **The level.** The values of -99 to -103 dB after 0.3 s in the
  `iqtone` output of 10.1, item 8 are not the residue: they are the
  strongest of about 7 bins near +5 kHz in single 10 ms frames,
  dominated by noise and program. Averaged from 0.3 s to the end of the
  6055 kHz captures (`iqspec`, 90 to 125 Hz bins), the +5 kHz and -5 kHz
  bins are 1 to 6 dB over the local floor and agree within about 2 dB,
  with no consistent sign. The AM program is symmetric about the
  carrier, so at 6055 kHz the residue cannot be told from the program,
  and its level there is unmeasured. The only clean measurement is at
  105 to 107 MHz (10.1, item 3): a total of about -117 dB relative to
  full scale on the local unit and about -110 dB on server D (relative
  to its own full scale).
- **The comparison with 16 bits.** About -98 dB is the 16-bit
  quantization noise of a full-scale signal summed over the whole
  Nyquist band. A narrow line must be compared with the noise in the
  same bandwidth. In int16 IQ at 768000 Hz the quantization noise is
  about -137 dB per 93.75 Hz bin, and about -130 dB in the residue's
  width of about 500 Hz. The residue is about 13 dB (local) to 20 dB
  (server D) above that. The local captures were float32
  (`airspyhf_rx`), so no 16-bit limit applied to them; in server D's
  int16 stream the quantization noise is about 23 dB below the
  receiver noise floor. 16 bits is not the limiting factor in this
  chain.
- **Why the residue is harmless in steady state.** It equals the
  receiver noise in a band of 150 to 280 Hz (a²/N0 about 24 dB·Hz, the
  estimate above). In the audio it is about +1 dB re receiver noise in
  100 Hz at 5 kHz, -9 dB in 4.5 to 5.5 kHz, and 11 to 23 dB below the
  receiver noise over the audio band, depending on the mode. No
  recording through server D with `ifshift=off` showed a steady line,
  in AM or FM. On medium wave and HF the atmospheric noise is far above
  the receiver noise.
- **Corrections.** The transient is gone after 0.13 to 0.2 s, not
  0.3 s, but it is not a one-time event: it comes back at every start
  and, inferred for a server, at every retune, including one by another
  client with control; without the shift it is audible in AM. The
  residue is a remnant of the hardware DC offset, so its level relative
  to full scale depends on the gain settings and AGC state, not on the
  signal; it was measured at one gain state and at VHF only.

Restated: after the startup transient (0.13 to 0.2 s), the steady
residue at +5 kHz is about -117 dB relative to full scale (VHF, local
unit), comparable to the receiver noise in 150 to 280 Hz and 13 to
20 dB above int16 quantization noise in its own bandwidth. It stays
below the receiver noise in the audio and was not seen in any
recording, so it is harmless in steady state. The transient returns at
every start or retune, and without the shift it is audible in AM.

## 11. HF+ servers: no shift by default (plan, 2026-12-10)

Decided by the user on 2026-12-10, after the results of section 10.

### 11.1 Design

1. **Local HF+ (`-t airspyhf`):** unchanged. `AirspyHFSource` applies
   the Fs/4 shift at zero-IF rates (768000 Hz and higher); the user can
   choose a low-IF rate instead.
2. **HF+ through SpyServer:** no Fs/4 shift by default, at every base
   rate. `ifshift=on` and `ifshift=off` stay available.
3. **Other SpyServer devices:** unchanged. R2/Mini servers get no shift
   by default; RTL-SDR servers, and servers of unknown device types at
   768000 Hz and higher, get the shift by default.

The user also decided three details (the recommendations of the plan):

- The DC spike warning is dropped for HF+ servers. The measurements
  showed no steady spike (section 10.1, items 3 and 5), and the startup
  transient ends before the warning could catch it, so with the new
  default the warning would always be a false alarm.
- The startup tone (section 10.1, item 8) is mentioned in the README
  only; no runtime message.
- `ifshift=auto` stays the default; `auto` now means off for HF+
  servers. This behaves as a per-device default of `off`; only the
  description in the help text and the README changes.

### 11.2 Rules (replacing rule 2 of section 3 for `auto`)

- **Zero-IF server:** rule 1 of section 3, unchanged. An HF+ at
  768000 Hz and higher is still a zero-IF server; the term describes the
  hardware.
- **Shift by default (`ifshift=auto`):** a zero-IF server whose device
  type is not HF+ (`DeviceType::AirspyHF`), with the IQ rate rule of
  rule 2 (at least twice the demodulator rate).
- **`ifshift=on`:** unchanged; the shift on any server, and an error if
  the IQ rate is too low.
- **`ifshift=off`:** unchanged.

Effect on HF+ servers with `auto`:

| Server | Mode | Now | After the change |
|---|---|---|---|
| HF+ at 768000 Hz | FM | 768000 Hz (decimation 0), IQ center `freq` - 192000 | 384000 Hz (decimation 1), IQ center `freq` |
| HF+ at 768000 Hz | AM, NBFM and others | 96000 Hz (decimation 3), IQ center `freq` - 24000 | 48000 Hz (decimation 4), IQ center `freq` |
| HF+ at 1475000 Hz | FM | 1475000 Hz (decimation 0), shift | 737500 Hz (decimation 1), no shift |
| HF+ at 768000 Hz | FM, `srate=384000` | shift off, with the shift-off warning | shift off, no warning |
| HF+ at 384000 Hz | all | no shift (low IF) | unchanged |

### 11.3 Code changes

`sfmbase/SpyServerSource.cpp`:

- New helper `auto_shift_server()`: true for a zero-IF server whose
  device type is not `DeviceType::AirspyHF`.
- `choose_decimation()`: the shift is wanted with `ifshift=on`, or with
  `ifshift=auto` and `auto_shift_server()`. The rest of the function is
  unchanged. The shift-off warning (IQ rate too low) then no longer
  applies to HF+ servers.
- `warn_dc_spike()`: skip HF+ servers as well as low-IF servers. The
  warning then covers RTL-SDR servers and unknown zero-IF device types.
- `print_specific_parms()`: for an HF+ at a zero-IF rate without the
  shift, print "SpyServer: zero-IF server (base rate 768000 Hz); Fs/4
  shift off (default for Airspy HF+; ifshift=on enables it)". The other
  lines are unchanged.
- `settle()`: no change; `m_shift_off_warned` stays false for HF+.

`include/SpyServerSource.h`: declare the helper; update the comments on
`is_low_if()`, `IfShift`, `zero_if_server()`, `warn_dc_spike()` and the
shift members.

`main.cpp` (apart from the help text) and `AirspyHFSource`: unchanged.

User-facing text:

- `main.cpp` help: "ifshift ... (default auto: on for RTL-SDR; off for
  Airspy HF+, R2 and Mini)".
- `README.md`: the `ifshift` and `srate` text; the Bandwidth note (an
  HF+ server at 768000 Hz streams 384 kHz by default); the DC spike note
  (no warning for HF+); a new note on the startup tone: on a zero-IF HF+
  server without the shift, AM can start with a 5 kHz tone of 0.13 to
  0.2 s, at startup and after a retune; `ifshift=on` avoids it at twice
  the network rate.
- `CHANGES.md`: a new entry.

### 11.4 Tests

Harness (`work/spyserver-harness`, fake server), under ASan/UBSan and
TSan:

- `srctest`: change the HF+ 768000 Hz cases. Defaults in FM: 384000 Hz,
  IQ_FREQUENCY `freq`, `is_low_if()` true, the new startup line. The
  case without a target rate, `AM srate=768k` and `srate=384000`: shift
  off, no warning. The low-`freq` cases (`freq=150000`, `freq=192000`)
  move to `ifshift=on`, where they keep their results. New cases: an
  HF+ at 1475000 Hz in FM (737500 Hz); HF+ with `ifshift=on` (as now:
  768000 Hz, IQ center `freq` - 192000). RTL-SDR, R2/Mini and unknown
  device cases unchanged.
- `streamtest`: the HF+ cases of "Fs/4 shift (zero IF) during
  streaming" get `ifshift=on`. New: HF+ defaults with no shift and no DC
  spike warning, with control and without control (device center near
  `freq`).

Real server (server D at 768000 Hz): FM and AM defaults (384000 Hz and
48000 Hz, IQ center `freq`, no warning) and `ifshift=on` (as now). The
results should match the `ifshift=off` runs of section 10.1, items 6
and 7, without the warning. Server D at 384000 Hz, if available:
unchanged.

### 11.5 Order of work

1. Implement 11.3 (code) and the harness cases of 11.4.
2. cpp-expert review; clang-format.
3. Build in the scratch build directory (`build-dc`); `build/` is
   rebuilt only when the user agrees.
4. Real-server tests of 11.4 on server D.
5. README, CHANGES, help text; this plan and the design memo updated
   with the results.
6. Commit when the user asks.

### 11.6 Results (2026-12-10)

Implemented as in 11.3, with these changes from the cpp-expert review
(no bugs found):

- `warn_dc_spike()` skips every server for which `auto_shift_server()`
  is false, which is the same set as "low IF or HF+".
- The startup line reads "Fs/4 shift off (Airspy HF+: no shift by
  default; ifshift=on enables it)", so that it also reads correctly
  after an explicit `ifshift=off`.
- The help text names all three groups: "default auto: on for RTL-SDR
  and other zero-IF servers at 768k and higher; off for Airspy HF+, R2
  and Mini".
- The comment in `settle()` says the configure-time warning is printed
  only when the shift was wanted but the IQ rate is too low.

Harness: `srctest` 130 checks, `streamtest` 69, all passing under
ASan/UBSan and TSan (no races). The cases that test the shift itself
moved to a new profile, a server of an unknown device type at
768000 Hz (`zif768()` in `srctest`), or to `ifshift=on`.

Server D (HF+, base rate 768000 Hz), scratch build:

| Run | IQ rate | IQ center | Warnings | Result |
|---|---|---|---|---|
| FM 82.5 MHz, default, 20 s | 384000 Hz (decimation 1) | `freq` | none | stereo, `SDRdrop=0` |
| FM 82.5 MHz, `ifshift=on`, 20 s | 768000 Hz (decimation 0) | 82308000 Hz | none | stereo, `SDRdrop=0` |
| AM 6055 kHz `-f wide`, default, 7 s | 48000 Hz (decimation 4) | `freq` | none | decodes; 5 kHz line +28 to +30 dB in the first 0.17 s |
| AM 954 kHz `-f wide`, default, 20 s | 48000 Hz | `freq` | none | decodes; 5 kHz line +31 dB in the first 0.17 s |
| AM 954 kHz `-f wide`, `ifshift=on`, 20 s | 96000 Hz (decimation 3) | 930000 Hz | none | decodes; no line at the start |
| FM 82.5 MHz, default and `ifshift=off`, 6 s each (after the review) | 384000 Hz | `freq` | none | the new startup line in both |

The default now behaves as `ifshift=off` did in section 10.1, items 6
and 7, without the DC spike warning; the startup tone of item 8 remains
in AM, as documented in the README. Server D at 384000 Hz was not
retested: the change does not affect a low-IF server (rule 1), and the
harness covers it (`hfplus384()`).

## 12. Airspy R2 server results (2026-12-11)

Server D was reconfigured as an Airspy R2 (device type "Airspy One",
base rate 10000000 Hz, int16, gain index 7 set by the server, control
allowed, protocol 2.0.1922). The server's `initial_gain` setting was 7
(reported by the user), so all runs here used gain index 7; the client
does not change the gain. All runs used a scratch build of `e9e2178`.
The R2 code path is unchanged since `4182412`.

### 12.1 Startup and rates

| Mode | `ifshift` | IQ rate | IQ center | Startup line |
|---|---|---|---|---|
| FM | `auto` | 625000 Hz (10000000 / 2^4) | `freq` | low-IF server; Fs/4 shift off |
| FM | `on` | 1250000 Hz (10000000 / 2^3) | `freq` - 312500 | Fs/4 shift on, IQ center 82187500 Hz |
| AM | `auto` | 78125 Hz (10000000 / 2^7) | `freq` | low-IF server; Fs/4 shift off |
| AM | `on` | 156250 Hz (10000000 / 2^6) | `freq` - 39062 | Fs/4 shift on, IQ center 299960938 Hz |

The FM rates are those of the cost table in section 5. At 156250 Hz, Fs/4
is 39062.5 Hz and the IQ center is 0.5 Hz off, as allowed in
`choose_decimation()`; this is the first real-server run of that case.
No run printed a warning, and no run dropped samples, including FM at
1250000 Hz (40 Mb/s).

### 12.2 FM at 82.5 MHz (7.2 item 5, A/B)

30 s runs in the order `auto`, `on`, `auto`, `on`, then `srate=1250000`
without the shift, `auto`, `on`, `srate=1250000`. M = (L+R)/2,
S = (L-R)/2; levels from the WAV files after the first 3 s.

| Run | IQ rate | Shift | IF median | ppm median | S - M (RMS) | S/M 50-200 Hz | S/M 200-1000 Hz | S/M 1-5 kHz |
|---|---|---|---|---|---|---|---|---|
| `auto` 1 | 625000 | no | -35.3 dB | -0.36 | -34.0 dB | -36.6 dB | -39.0 dB | -27.5 dB |
| `on` 1 | 1250000 | yes | -35.2 dB | -0.32 | -36.0 dB | -43.0 dB | -41.2 dB | -30.1 dB |
| `auto` 2 | 625000 | no | -35.5 dB | -0.37 | -33.3 dB | -35.3 dB | -39.1 dB | -27.1 dB |
| `on` 2 | 1250000 | yes | -35.2 dB | -0.32 | -36.7 dB | -43.7 dB | -42.1 dB | -30.6 dB |
| `srate=1250000` 1 | 1250000 | no | -35.5 dB | -0.37 | -33.8 dB | -36.7 dB | -39.3 dB | -28.9 dB |
| `auto` 3 | 625000 | no | -35.3 dB | -0.38 | -34.7 dB | -37.7 dB | -39.7 dB | -29.3 dB |
| `on` 3 | 1250000 | yes | -35.2 dB | -0.32 | -37.7 dB | -42.1 dB | -42.5 dB | -31.5 dB |

- All runs locked stereo, with `SDRdrop=0`. The IF level and ppm agree
  within 0.3 dB and 0.06 ppm. The M levels differ only with the program.
- The second `srate=1250000` run caught a stereo program (S at -33.7
  dBFS) and is left out.
- With the shift, S is 2 to 3 dB lower in RMS, 5 to 8 dB lower at 50-200
  Hz and 2 to 3 dB lower at 200-5000 Hz. The run at 1250000 Hz without
  the shift matches `auto`, so the difference follows the shift, not
  the IQ rate.
- The coherent M-to-S transfer (`wavxt`: |H|^2 of S against M) is -46 to
  -55 dB at 200-1000 Hz in all runs and does not depend on the shift.
  The extra S without the shift is therefore noise, not crosstalk from
  the program.
- The S noise is about 60 dB below the program and probably inaudible.

### 12.3 IQ center (7.2 item 5, spectrum)

IQ captures with `iqcap` (control taken, float format), 4 to 8 s each,
analyzed with `iqspec`, `iqband` (power within +-200 Hz of DC over a
floor estimate) and `iqlines` (lines over the floor):

| Frequency | Decimation | DC bins over floor | Excess power within +-200 Hz |
|---|---|---|---|
| 83.25 MHz | 4 (625000 Hz) | -3 to +0 dB | -110.8 dBFS (floor -131.6 dBFS/Hz) |
| 83.25 MHz | 3 (1250000 Hz) | -2 to +1 dB | -110.3 dBFS (floor -131.0 dBFS/Hz) |
| 300 MHz | 4 | -4 to +0 dB | -112.6 dBFS (floor -133.3 dBFS/Hz) |
| 600 MHz | 4 | -3 to +1 dB | -111.2 dBFS (floor -133.4 dBFS/Hz) |

`iqband` estimates the floor per frame as the median of single-frame
bins, which is ln 2 of their mean (-1.6 dB). For pure noise it therefore
reports an excess of about 0.31 of the noise in the band, 5 dB below it:
here about -110 dBFS against about -105 dBFS of noise in 400 Hz. The
values in the table are this bias, not a line. (Corrected on 2026-12-11;
the first version said the excess equals the noise in 400 Hz.) A profile
without that bias (`iqprof`, the mean density in bands of |f|) shows the
floor flat within about 1.5 dB from 1 Hz to 1 kHz at 300 and 600 MHz; the
0 Hz bin alone is 3 to 4 dB low. There is no line at the IQ center.
SpyServer's R2 stream behaves as libairspy's conversion predicts
(section 2.4), and rule 1 (R2/Mini are low IF, no shift by default)
stands.

83.2 MHz, the first choice of an empty channel, carries a weak FM
station: a carrier within +-100 Hz of DC at -69.5 dBFS in quiet frames.
Retuning to 83.25 MHz moved it to -50 kHz, which separated it from a
device line.

**8 kHz comb.** At 300 and 600 MHz the same lines appear, symmetric
about the IQ center, at about +-8.0, 16.0, 24.0, 32.0, 40.0, 88.0, 96.0,
176.0, 184.0 and 272.0 kHz (the 9.5 Hz bins read 8001.3, 16002.7 Hz and
so on), each -101 to -109 dBFS with the same level at both frequencies.
The device or the server makes them. 8000 Hz is the USB 2.0 microframe
rate, which may be the source; this is not confirmed. 300 MHz also had a
line at -839 Hz (-98 dBFS) and 600 MHz one at -1669 Hz (-99 dBFS);
these differ by frequency and were not studied.

Without the shift, the comb lines out to +-40 kHz fall inside an FM
station's channel; with the shift the comb centers 312.5 kHz from the
station, outside the 384000 Hz demodulator band. This is the likely
cause of the S noise difference in 12.2, but it is not proven: the shift
also moves the station within the tuner's IF.

### 12.4 AM at 300 MHz (empty channel)

12 s each. `auto`: 78125 Hz, IQ center `freq`. `on`: 156250 Hz, IQ
center 299960938 Hz. Both decode noise without errors; the audio noise
spectra agree within 0.4 dB in every band (the AGC normalizes the
level). The IF median is -90.3 dB with `auto` and -91.9 dB with `on`;
the -839 Hz line is inside the channel without the shift.

### 12.5 Device center from a second client (7.2 item 3, R2)

With airspy-fmradion holding control at 82.5 MHz, `probe` connected as a
second client (control 0, decimation 5) and received CLIENT_SYNC with
device center = IQ center = 82500000 Hz (`auto`, decimation 4) and
82187500 Hz (`on`, decimation 3). The first client printed no warning.
The frequency range offered to the second client narrowed over three
syncs to a single point (82500000-82500000 Hz with `auto`), so it could
not tune elsewhere.

### 12.6 Other observations

- During one capture the server dropped the connection mid-stream, and
  the next handshake failed. It accepted connections again seconds later
  and the captures were repeated without trouble. The cause is unknown.
- The device frequency range in CLIENT_SYNC depends on the decimation
  (28000000-1796000000 Hz before the settings, 24250000-1799750000 Hz at
  decimation 4, 24500000-1799500000 Hz at decimation 3).

### 12.7 Conclusion

No change to the code. R2 servers keep no shift by default; the spike
the shift avoids does not exist on them. `ifshift=on` removes the 8 kHz
comb from an FM channel and lowers the S noise by a few dB at 40 Mb/s
instead of 20 Mb/s; the README already says that `on` forces the
shift on any server. The README does not mention the comb; whether to
add a note is the user's choice.
Items 4 (RTL-SDR server) and 6 (slow link) of 7.2 remain open, as does
an Airspy Mini server. (Later the same day: item 4 done in section 13,
the Mini in section 14.)

## 13. RTL-SDR server results (2026-12-11)

Server D was reconfigured as an RTL-SDR with `device_sample_rate =
1536000`, `force_8bit = 1` and `initial_gain = 7` (settings reported by
the user). The server reported device type RTL-SDR, base rate 1536000
Hz, control allowed, protocol 2.0.1922, and forced the uint8 format. All
runs used a scratch build of `e9e2178`. No RTL-SDR was attached to the
client machine, so there was no local comparison.

### 13.1 Startup, rates and format

| Mode | `ifshift` | IQ rate (decimation) | IQ center | Network (uint8) | DC spike warning |
|---|---|---|---|---|---|
| FM | `auto` (shift) | 768000 Hz (1) | `freq` - 192000 | 12.3 Mb/s | none |
| FM | `off` | 384000 Hz (2) | `freq` | 6.1 Mb/s | at startup |
| FM | `off`, `srate=768000` | 768000 Hz (1) | `freq` | 12.3 Mb/s | at startup |
| AM | `auto` (shift) | 96000 Hz (4) | `freq` - 24000 | 1.5 Mb/s | none |
| AM | `off` | 48000 Hz (5) | `freq` | 0.8 Mb/s | at startup |
| AM | `off`, `srate=96000` | 96000 Hz (4) | `freq` | 1.5 Mb/s | at startup |

- The startup line reads "format uint8 (forced by the server)", and
  `format=int16` gives "WARNING: SpyServer: server forces IQ format
  uint8; format=int16 ignored".
- `srate=list` lists decimations 0 to 8 (1536000 down to 6000 Hz). It
  prints the list as "ERROR: configuration: SpyServer: available sample
  rates (Hz): ..." and exits with status 1, which reads like a failure.
  This is the existing behavior, not changed here.

### 13.2 Device center against IQ center (7.2 item 4, risk 8.2 item 2)

With airspy-fmradion holding control at 82.5 MHz, `probe` connected as a
second client and received CLIENT_SYNC with device center = IQ center:
82308000 Hz (FM, shift, decimation 1), 82500000 Hz (FM, `off`,
decimation 2) and 82476000 Hz (AM, shift, decimation 4). The server adds
no offset of its own, so with the shift the hardware DC is at Fs/4 from
the station, as rule 3 assumes. The window of the second client followed
the rule of `doc/spyserver-protocol.md` with B = 650000 Hz (plus or
minus 650000 Hz at the handshake, 568750 Hz at decimation 3).

### 13.3 IQ spectrum: no DC spike, uneven floor

IQ captures with `iqcap` (6 s each) at 83.25 MHz and 300 MHz at
decimations 1, 2 and 4, and at 82.5 MHz at decimations 1 and 2, analyzed
with `iqprof` (mean density in bands of |f|), `iqspec` and `iqlines`:

- **No DC spike.** At 300 MHz the floor is flat within 0.4 dB from 20 Hz
  to 50 kHz at 768000 Hz. Only the 0 Hz bin is low, by 3 to 4.5 dB against the bins next to
  it at 768000, 384000 and 96000 Hz. The mean
  of I and Q is about -134 dBFS. The server evidently removes DC before
  streaming; the classic RTL-SDR spike does not reach the client.
- **Floor rising toward the band edges.** The density at the center is
  about -107 dBFS/Hz at every rate, but it rises away from the center:

  | IQ rate | Rise over the center |
  |---|---|
  | 768000 Hz | +0.7 dB at 50-100 kHz, +1.8 dB at 100-150 kHz, +3.6 dB at 150-250 kHz, +4.5 dB at 250-350 kHz |
  | 384000 Hz | +1.8 dB at 20-50 kHz, +4.3 dB at 50-100 kHz, +5.9 dB at 100-190 kHz (against 1-2 kHz) |
  | 96000 Hz | +2.7 dB at 2-5 kHz, +5 dB at 5-10 kHz, +7 dB at 10-20 kHz, +9 dB at 20-48 kHz (against 20-50 Hz) |

  The rise grows as the IQ rate falls. The server rounds its integer
  formats with first-order error feedback, which shapes the uint8
  quantization noise toward the band edges (`doc/spyserver-protocol.md`,
  "Gain values", 2026-12-11); at lower IQ rates the receiver noise in
  the band is lower, so the shaped noise shows more. (The first version
  of this section called the 8-bit requantization a guess, not
  confirmed.) A run with `force_8bit = 0` would still show the floor
  without it.
- With the shift the channel sits where the floor is higher: +3.6 dB for
  FM at +192 kHz, about +9 dB for AM at +24 kHz.
- Lines: none near the center; one at -11004 Hz (-75 dBFS) at 300 MHz,
  at every rate. No 8 kHz comb as on the R2 server (section 12.3).
- The 82.5 MHz station peaks at 0.68 of full scale (total -5 dBFS), so
  uint8 did not clip.

### 13.4 FM at 82.5 MHz

30 s runs: `auto`, `off`, `auto`, `off`, `off` with `srate=768000`, then
`auto`, `off`, `auto`, `off` with `srate=768000`. The first `auto` run
caught a stereo program (S at -50.8 dBFS, S/M about -25 dB in every
band) and is left out. M = (L+R)/2, S = (L-R)/2.

| Runs | IQ rate | Shift | IF median | ppm median | S/M 50-200 Hz | S/M 200-1000 Hz | S/M 1-5 kHz |
|---|---|---|---|---|---|---|---|
| `auto` (3) | 768000 | yes | -5.8 to -6.2 dB | -1.91 to -1.92 | -42.7 to -43.1 dB | -39.8 to -40.3 dB | -29.8 to -30.2 dB |
| `off` (3) | 384000 | no | -5.2 to -5.5 dB | -1.73 to -1.75 | -39.4 to -41.2 dB | -36.1 to -40.0 dB | -27.3 to -27.7 dB |
| `off`, `srate=768000` (2) | 768000 | no | -5.1 to -5.4 dB | -1.75 to -1.76 | -41.4, -42.2 dB | -40.0, -38.2 dB | -28.9, -29.5 dB |

- All runs locked stereo with `SDRdrop=0` and no lost messages.
- S is 1.5 to 3 dB lower with the shift. The no-shift runs at 768000 Hz
  fall between, so the IQ rate explains part of the difference. The
  coherent M-to-S transfer (`wavxt`) is -46 to -55 dB in all runs, so
  the differences are noise. For this strong station (IF about -6 dB)
  the higher floor at +192 kHz does not show.
- The ppm differs by about 0.16 (13 Hz at 82.5 MHz) between the shift
  and no shift, at either IQ rate. The tuner's frequency resolution at a
  different LO frequency may explain it; not confirmed. The no-shift
  runs at 384000 Hz also had single blocks reading up to -0.31 ppm.
- FM decoding took a mean of 0.4 to 0.5 ms per 5.3 ms block.

### 13.5 AM at 300 MHz (empty channel)

12 s each; no AM station was available.

| Run | IQ rate | IQ center | IF median |
|---|---|---|---|
| `auto` (shift) | 96000 Hz | 299976000 Hz | -58.2 dB |
| `off` | 48000 Hz | `freq` | -61.2 dB |
| `off`, `srate=96000` | 96000 Hz | `freq` | -64.6 dB |

At the same IQ rate the shift raises the IF noise by 6.4 dB, as the
floor profile of 13.3 predicts. The audio is AGC-normalized noise in all
three runs. Both `off` runs printed the DC spike warning; no errors.

### 13.6 DC spike warning without control

`iqcap` held control at 82.5 MHz (decimation 2) while airspy-fmradion
connected as a second client with `ifshift=auto` (768000 Hz). The client
printed "control not allowed: device center 82500000 Hz; the IQ center
can be 82175000 to 82825000 Hz at 768000 Hz", then:

| `freq` | IQ center | Warning |
|---|---|---|
| 82500000 Hz | 82308000 Hz | "the device center is 0 Hz from the station frequency 82500000 Hz" |
| 82504000 Hz | 82312000 Hz | "the device center is 4000 Hz from the station frequency 82504000 Hz" |
| 82550000 Hz | 82358000 Hz | none |

This is the first test of `warn_dc_spike()` through CLIENT_SYNC on a
real server (only the harness had covered it). All three runs decoded
stereo with no loss. On this server the spike the warning describes is
removed by the server (13.3), so the warning is stronger than needed
here. The wording was softened afterward (13.8).

### 13.7 Network

No run lost IQ messages or samples; the highest rate was 12.3 Mb/s
(uint8 at 768000 Hz). This covers the doubled rate of 7.2 item 6 for
this server, not a slow link.

### 13.8 Decisions (2026-12-11)

- **The shift stays on by default for RTL-SDR servers** (decided by the
  user). The user's reasons: an RTL-SDR needs a sampling rate of at
  least about 900 kHz for full performance, and the weak-signal noise
  floor issue remains. Measured on this server: the server removes the
  DC spike, and the shift places the channel where the floor is 3.6 dB
  (FM) to 9 dB (AM) higher; for a strong FM station the shift gave 1.5
  to 3 dB less S noise. The device itself samples at the server's
  `device_sample_rate` (1536000 Hz here) whatever the client's
  decimation.
- **The DC spike warning text is too harsh** (user's view). It stated
  that the spike "falls inside the audio passband", which this server
  does not show. Done the same day in `ef9f311` ("SpyServerSource:
  soften the DC spike warnings", pushed), with the user's wording:
  - "WARNING: SpyServer: the device center is {offset} Hz from the station frequency {station} Hz; the DC spike may fall inside the audio passband";
  - "WARNING: SpyServer: zero-IF server, but IQ rate {rate} Hz is below {needed} Hz; the Fs/4 shift is off and the DC spike may remain at the station frequency".

  The conditions for both warnings are unchanged. The comments next to
  them, the README DC spike note ("the device's DC spike, unless the
  server removes it, may then be inside the audio passband") and a
  CHANGES.md entry (dev 20261211) match. Harness: `srctest` 133 and
  `streamtest` 69 checks pass under ASan/UBSan and TSan (their checks
  match "DC spike" and "the Fs/4 shift is off"). Not yet seen on a real
  server: server D was an HF+ again, which prints neither warning.

## 14. Airspy Mini server results (2026-12-11)

Server D was reconfigured as an Airspy Mini (device type "Airspy One",
`MaximumSampleRate` 6000000 Hz, int16, gain index 7 set by the server,
control allowed, protocol 2.0.1922). This is the remaining-test item
"Airspy Mini server". All runs used a scratch build of `427ec6e` with
the warning text change that became `ef9f311` (the same code as
`ef9f311`). The Mini code path is unchanged since `4182412`.

### 14.1 Startup and rates

`srate=list` gave 11 stages: 6000000 Hz (decimation 0), 3000000,
1500000, 750000, 375000, 187500, 93750, 46875, 23437, 11718 and 5859 Hz
(decimation 10). The rate table of
`doc/spyserver-source-design.md`, section 5.6, assumed 6000000 Hz and
stages 0 to 7; the server has three more.

| Mode | `ifshift` | IQ rate | IQ center | Block | Startup line |
|---|---|---|---|---|---|
| FM | `auto` | 750000 Hz (6000000 / 2^3) | `freq` | 4096 | low-IF server (base rate 6000000 Hz); Fs/4 shift off |
| FM | `on` | 1500000 Hz (6000000 / 2^2) | `freq` - 375000 | 8192 | Fs/4 shift on, IQ center 82125000 Hz |
| FM | `auto`, `srate=1500000` | 1500000 Hz | `freq` | 8192 | low-IF server; Fs/4 shift off |

These are the rates of the cost table in section 5. No run printed a
warning, and no run dropped blocks or samples, including 1500000 Hz
int16 (48 Mb/s). FM decode time was 0.7 ms per 5.5 ms block at 750000
Hz and 0.8 ms at 1500000 Hz (mean).

### 14.2 FM at 82.5 MHz (A/B)

Nine runs of 30 s, in three rounds of `auto`, `on`, and 1500000 Hz
without the shift (the control). Every run was stereo, with IF levels
of -34.8 to -35.4 dB.

The station carried a programme with little stereo content in the first
two rounds (M-to-S transfer at 200-1000 Hz about -52 dB) and stereo
content in the third round (S -45 to -33 dBFS), so only the first two
rounds and the first control run are compared (S/M by band, dB):

| Run | IQ rate | 50-200 Hz | 200-1000 Hz | 1-5 kHz |
|---|---|---|---|---|
| `auto` 1 | 750000 Hz | -40.6 | -39.9 | -28.5 |
| `auto` 2 | 750000 Hz | -40.7 | -41.3 | -28.7 |
| `on` 1 | 1500000 Hz | -43.1 | -42.0 | -29.3 |
| `on` 2 | 1500000 Hz | -44.7 | -42.0 | -28.2 |
| control 1 | 1500000 Hz, no shift | -41.7 | -40.9 | -30.2 |

With the shift, S is 2.5 to 4 dB lower at 50-200 Hz and 1 to 2 dB lower
at 200-1000 Hz, with no difference at 1-5 kHz; this is close to the R2
(section 12.2). The control falls between the two, so part of the
difference may come from the higher rate itself; one control run does
not separate the two causes.

### 14.3 IQ spectrum (empty channels)

Captures with `iqcap` at 300 MHz (750000 Hz, twice, and 1500000 Hz) and
600 MHz (750000 Hz):

- **No spike at the IQ center.** The 0 Hz bin is 1.6 to 2.7 dB below the
  floor; the floor is flat within about 1.3 dB out to +-350 kHz, at
  about -128.5 dBFS/Hz.
- **8 kHz comb, at other offsets than on the R2.** Lines spaced 8000 Hz
  at -168 to -216 kHz (about 175 Hz above multiples of 8 kHz) and at
  +224 to +280 kHz (about 153 Hz above), some with sidebands at
  +-1465 Hz, and at 1500000 Hz another group at -624 to -648 kHz. They
  are -103 to -109 dBFS, 6 to 11 dB over the floor. None of the R2's
  lines at +-8 to +-40 kHz appear.
- **A line at +36.8 kHz**, -102 to -108 dBFS.
- The comb and the +36.8 kHz line have the same offsets at 300 and 600
  MHz and at both rates, so the device or the server makes them; they
  follow the IQ center.
- **A carrier near 600 MHz** at -755 Hz (-83.5 dBFS). Retuning by +50
  kHz moved it to -50743 Hz, so it is a signal at a fixed frequency,
  not a device line.
- 83.25 MHz is not empty: the weak FM station at 83.2 MHz (section
  12.3) shows again.

Without the shift, the +36.8 kHz line falls inside the FM station's
channel. With the shift the station is at +375 kHz from the IQ center:
the nearest comb line (+280 kHz) is 95 kHz below it and the +36.8 kHz
line 338 kHz below it.

### 14.4 Follow-up runs (2026-12-11)

These were not part of the first Mini test and were run afterward at the
user's request, with the same build.

**DC spike warnings.** Neither warning can appear on a Mini: both apply
only to servers that get the shift by default (RTL-SDR and zero-IF
devices other than the HF+), and Airspy servers are low IF. Negative
checks:

- FM with `ifshift=off`: 750000 Hz, "low-IF server ... Fs/4 shift off",
  no warning, no drops.
- AM with `ifshift=off` at 300 MHz: 93750 Hz, no warning.
- FM with `ifshift=on,srate=750000`: exit status 1 with "ERROR:
  configuration: SpyServer: ifshift=on needs an IQ rate of at least
  768000 Hz; the IQ rate is 750000 Hz; valid rates (Hz): ..." With `on`
  a rate too low for the shift is an error, not the second warning.

The new warning texts (section 13.8) still need an RTL-SDR server.

**`format=float`.** FM at 82.5 MHz, four runs of 30 s:

| Run | IQ rate | Network rate | Receive buffer | Dropped | Decode mean / max |
|---|---|---|---|---|---|
| `auto` 1 | 750000 Hz | 48 Mb/s | 1500000 bytes | 0 | 0.7 / 4.8 ms |
| `auto` 2 | 750000 Hz | 48 Mb/s | 1500000 bytes | 0 | 0.8 / 17.1 ms |
| `on` 1 | 1500000 Hz | 96 Mb/s | 3000000 bytes | 0 | 0.9 / 10.3 ms |
| `on` 2 | 1500000 Hz | 96 Mb/s | 3000000 bytes | 0 | 0.8 / 13.6 ms |

All runs were stereo with IF -35.2 to -35.5 dB and DataBuffer max 3.
Up to 4 decode blocks per run took longer than the 5.5 ms period, with
no dropped blocks.

**AM at 300 MHz (empty channel).** 12 s each. `auto`: 93750 Hz (stage
6), IQ center `freq`. `on`: 187500 Hz (stage 5), IQ center 299953125 Hz
(Fs/4 46875 Hz). Both decode noise without errors or drops; the audio
noise spectra agree within 0.6 dB in every band, and the IF median is
-87.8 dB with `auto` and -88.9 dB with `on`. This matches the R2
(section 12.4).

**Device center from a second client.** With airspy-fmradion holding
control at 82.5 MHz, `probe` connected as a second client (control 0,
decimation 5) and received CLIENT_SYNC with device center = IQ center =
82500000 Hz (`auto`, decimation 3) and 82125000 Hz (`on`, decimation 2).
The server applies no offset of its own. The first client printed no
warning. The frequency range offered to the second client was +-2400000
Hz around the device center (80100000-84900000 Hz with `auto`; the R2
gave +-4 MHz), then narrowed to 80175000-84825000 Hz.

### 14.5 Conclusion

No change to the code. Mini servers keep no shift by default, as R2
servers do; the spike the shift avoids does not exist on them.
`ifshift=on` moves the device lines away from an FM channel and lowers
the S noise by a few dB, at 48 Mb/s instead of 24 Mb/s (int16), or 96
Mb/s instead of 48 Mb/s (float).
