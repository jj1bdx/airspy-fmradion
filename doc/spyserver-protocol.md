# SpyServer Protocol and Third-Party Client Integration

Dec 8, 2026 · @Kenji Rikitake

## Overview

SpyServer is Airspy's closed-source IQ streaming server. It serves Airspy R2/Mini, Airspy HF+ and RTL-SDR hardware to SDR# and compatible clients over one TCP connection, port 5555 by default.

Airspy publishes no formal specification. The de facto definition is a C header, `spyserver_protocol.h`, copied into several open-source clients (see References). This document follows that header and the behavior of the SDR++ client. Check exact constant values against the header rather than treating this text as authoritative.

The protocol is binary and little-endian, and every field is a `uint32`. The client sends small commands; the server sends tagged messages, mostly sample data.

## Wire format

Every client command is an 8-byte header plus a body. Every server message is a 20-byte header plus a body.

### Client to server commands

Header: `{CommandType, BodySize}`, then `BodySize` bytes of body.

| Command | Value | Body |
| --- | --- | --- |
| `SPYSERVER_CMD_HELLO` | 0 | Client protocol version (`uint32`), then a free-form client name string |
| `SPYSERVER_CMD_SET_SETTING` | 2 | `{SettingType, value...}` |
| `SPYSERVER_CMD_PING` | 3 | None; the server answers with a `PONG` message |

The header's protocol version constant is 2.0.1700, packed as `(major << 24) | (minor << 16) | build`.

### Settings

| Group | Setting | Value |
| --- | --- | --- |
| General | `STREAMING_MODE` | 0 |
| General | `STREAMING_ENABLED` | 1 |
| General | `GAIN` | 2 |
| IQ | `IQ_FORMAT` | 100 |
| IQ | `IQ_FREQUENCY` | 101 |
| IQ | `IQ_DECIMATION` | 102 |
| IQ | `IQ_DIGITAL_GAIN` | 103 |
| FFT | `FFT_FORMAT` | 200 |
| FFT | `FFT_FREQUENCY` | 201 |
| FFT | `FFT_DECIMATION` | 202 |
| FFT | `FFT_DB_OFFSET` | 203 |
| FFT | `FFT_DB_RANGE` | 204 |
| FFT | `FFT_DISPLAY_PIXELS` | 205 |

### Server to client messages

Header: `{ProtocolID, MessageType, StreamType, SequenceNumber, BodySize}`.

- `ProtocolID` carries the server's protocol version. Clients usually check only that major and minor match.
- `MessageType`: the low 16 bits are the type; SDR++ masks off the upper 16 bits as flags. In IQ messages of SpyServer 2.0.1922 the upper 16 bits carry the digital gain applied to that message, in dB (see "Gain values").
- `SequenceNumber` counts per stream. The server drops data for a slow client rather than blocking the device, so a gap means lost data.

| Message type | Value |
| --- | --- |
| `DEVICE_INFO` | 0 |
| `CLIENT_SYNC` | 1 |
| `PONG` | 2 |
| `READ_SETTING` | 3 |
| IQ data: uint8 / int16 / int24 / float | 100 / 101 / 102 / 103 |
| AF data: uint8 / int16 / int24 / float | 200 / 201 / 202 / 203 |
| FFT data: DINT4 / uint8 | 300 / 301 |

### Stream types and formats

Stream types are bit values: status 0, IQ 1, AF 2, FFT 4. Streaming modes combine them: IQ only 1, AF only 2, FFT only 4, FFT+IQ 5, FFT+AF 6.

Stream formats: invalid 0, uint8 1, int16 2, int24 3, float 4, DINT4 5. DINT4 packs two 4-bit FFT bins per byte.

An RTL-SDR server with `force_8bit = 1` in `spyserver.config` reported uint8 as `ForcedIQFormat` and streamed uint8 whatever `IQ_FORMAT` the client sent (2026-12-11). At low IQ rates its uint8 noise floor was not flat: at 96000 Hz the density rose by about 9 dB from the center to the band edges, at 768000 Hz by about 4 dB. This matches the error feedback of the integer formats (see "Gain values"): the shaped quantization noise of uint8 rises toward the band edges and matters more at lower IQ rates, where the receiver noise in the band is lower.

AF streaming is defined in the header, but as far as I know SpyServer serves only IQ and FFT in practice. Demodulation happens on the client.

## Session sequence

A session is a handshake, two server status messages, a series of settings, and then continuous data.

1. The client connects to TCP port 5555 and sends `HELLO`. Its body is the client's protocol version (uint32) followed by the client name. A 2.0.1922 server accepted a name without a NUL terminator.
2. The server replies with `DEVICE_INFO`:
   - device type (Airspy One, Airspy HF+, RTL-SDR) and serial number
   - `MaximumSampleRate` and `MaximumBandwidth`
   - `DecimationStageCount` and `MinimumIQDecimation`, the server operator's bandwidth limit
   - `GainStageCount` and `MaximumGainIndex`
   - minimum and maximum frequency, ADC resolution, and `ForcedIQFormat`
3. The server sends `CLIENT_SYNC`:
   - `CanControl`
   - current gain
   - device, IQ and FFT center frequencies
   - min/max allowed IQ and FFT center frequencies

   A 2.0.1922 server sent a 40-byte body: these nine fields and a tenth field (value 1, meaning unknown). Reading the first 36 bytes is enough.
4. The client sends `SET_SETTING` commands: streaming mode, IQ format, IQ decimation and IQ frequency, plus FFT parameters if it wants a server-side spectrum. It sends `STREAMING_ENABLED = 1` last.

   The server answers some of these settings with a `CLIENT_SYNC`. Seen on an Airspy HF+ server (protocol 2.0.1922, control not allowed) with the settings sent in the order above:
   - one `CLIENT_SYNC` after streaming mode or IQ format, with the window of decimation 0 (the device center alone);
   - one after IQ decimation, with the window of the new decimation;
   - none after IQ frequency, so no message confirms the IQ center.

   All of them arrive before the first IQ message. With control allowed, the first reply had the same window as the handshake `CLIENT_SYNC`, and again none followed IQ frequency, although the server retuned the device from 100 MHz to 810 kHz. After such a retune, the device center in the last `CLIENT_SYNC` is out of date.

   With control, the server tunes the device center to the requested IQ frequency exactly. On an Airspy HF+ server at 384000 Hz (decimation 0), the next `CLIENT_SYNC`, which came only when another client connected, reported device center = IQ center = the requested frequency. When the controlling client disconnected, the device center went back to the server's own center frequency (100 MHz on that server). On the same server at 768000 Hz, the device center also equaled the requested IQ frequency at decimations 1 and 2. Near the ends of the frequency range it does not; see "Multiple clients".
5. Data messages arrive continuously. A new `CLIENT_SYNC` arrives when another client connects or disconnects, since control and the window change then (see "Multiple clients"), and when another client retunes the hardware.

### TCP level (kernel capture, 2026-12-11)

A `tcpdump` capture of one airspy-fmradion session with an Airspy HF+ server (protocol 2.0.1922, 384000 Hz, control allowed, wired LAN; AM at 300 MHz, int16, decimation 3) showed:

- Handshake: both sides offered MSS 1460, SACK, timestamps and ECN; window scale 6 on the client (macOS) and 10 on the server. Round trip about 0.5 ms.
- The server sent `DEVICE_INFO` and `CLIENT_SYNC` 21 ms after `HELLO`, each in its own segment. The two `CLIENT_SYNC` replies to the settings followed within 0.3 ms, and the first IQ message 75 ms after `STREAMING_ENABLED` (97 ms after the SYN).
- Each 16-byte `SET_SETTING` went out in its own segment (airspy-fmradion sets `TCP_NODELAY`).
- The server sent every IQ message as soon as it was ready: a 1940-byte message (480 samples, 10 ms) as two segments of 1448 and 492 bytes, every 10.00 ms on average (at most 10.74 ms). The server advertised a fixed 64 KiB window.
- At the end the client sent `STREAMING_ENABLED = 0` and then FIN; the server acknowledged and sent its own FIN 1.5 ms later. No RST.

### Idle connection

The server does not wait forever for `STREAMING_ENABLED`. An Airspy HF+ server (protocol 2.0.1922, 384000 Hz) kept a connection that had sent its settings but not `STREAMING_ENABLED` for at least 300 s, and had closed it by 600 s; the exact time was not measured. The close was silent: `STREAMING_ENABLED` sent after it did not fail, and the next read found the connection closed. A client should enable streaming soon after the settings.

### Sample rate

Decimation is by powers of two, so the IQ sample rate is `MaximumSampleRate >> decimation`. A client picks a decimation stage at or above `MinimumIQDecimation`; it cannot request an arbitrary rate.

The decimation can be 0 to `DecimationStageCount` inclusive. On an Airspy HF+ server at 384000 Hz (`DecimationStageCount` 7), decimation 7 was accepted: the server sent a `CLIENT_SYNC` with the window of that decimation and streamed at 3000 Hz. Decimation 8 was ignored without notice: no `CLIENT_SYNC` for it, and the server streamed at the full 384000 Hz (decimation 0). A client cannot see a rejected decimation except by measuring the received rate.

### Multiple clients

One device is shared by several clients. A client may control the hardware center frequency and gain only if `allow_control` is enabled in `spyserver.config`, and only one client at a time has control. A client beyond the server's maximum number of clients is closed before `DEVICE_INFO`.

Observed on an Airspy HF+ server (protocol 2.0.1922, 384000 Hz, control allowed), with client 1 connected first and controlling the device at 82.5 MHz:

- When client 2 connected, its handshake `CLIENT_SYNC` had `CanControl` 0 and the window around the device center set by client 1 (82335000 to 82665000 Hz: plus or minus B, with B = 165000 as defined below).
- At the same moment client 1 received a `CLIENT_SYNC` with `CanControl` 0 and the window of its decimation 0 (its device center alone). While both were connected, neither client had control. Client 1 kept streaming at its frequency.
- When client 2 left, client 1 received a `CLIENT_SYNC` with `CanControl` 1 again. When client 1 left first, client 2 received `CanControl` 1 and the full window; the device center stayed where client 1 had put it until client 2 retuned it.

A client therefore cannot assume that control lasts: it can lose `CanControl` at any time and get it back later. Because control goes to one client only, two clients never retune the device against each other on this server version.

Each client gets its own DDC slice. A client without control can still set its own `IQ_FREQUENCY`, but only within the `Min/MaxIQCenterFrequency` window from `CLIENT_SYNC`. The server does the tuning and decimation separately for each client.

The window depends on the client's decimation. On an Airspy HF+ server (`MaximumSampleRate` 1475000 Hz, device center 100 MHz, control not allowed), the window was the device center plus or minus H, with H = 635000 x (1 - 2^-decimation) Hz:

| Decimation | IQ rate (Hz) | H (Hz) |
|---|---|---|
| 0 | 1475000 | 0 |
| 1 | 737500 | 317500 |
| 2 | 368750 | 476250 |
| 3 | 184375 | 555625 |

The same rule held on an RTL-SDR server at 1536000 Hz with B = 650000 Hz (plus or minus 650000 Hz at the handshake, 568750 Hz at decimation 3, 325000 Hz at decimation 1; 2026-12-11). The constant 635000 is `MaximumBandwidth` / 2: that server's `DEVICE_INFO` reported `MaximumBandwidth` 1270000. On the same kind of server at 384000 Hz, `MaximumBandwidth` was 330000 (B = 165000), and the windows followed the same rule (82376250 to 82623750 Hz at decimation 2 around 82.5 MHz: H = 165000 - 41250). With B = `MaximumBandwidth` / 2, the IQ band of a client has the half-width B x 2^-decimation, and the window keeps it inside the device band: H = B - B x 2^-decimation. The handshake `CLIENT_SYNC`, sent before the client sets a decimation, gave plus or minus B. The window narrows as the IQ rate rises; at decimation 0 the IQ center is the device center.

With control allowed, the window is instead the whole device range, shortened at each end by the IQ half-width: at decimation 8 it was 2480 to 1699997520 Hz for a device range of 0 to 1700000000 Hz (B x 2^-8 = 2480.5 Hz). The handshake `CLIENT_SYNC` gave 635000 to 1699365000 Hz.

On an Airspy HF+ server at 768000 Hz (`MaximumBandwidth` 660000, B = 330000), the window with control at decimation 0 was 330000 to 1699670000 Hz. Requests near and beyond its ends, with control:

- An `IQ_FREQUENCY` outside the window (329999, 200000 or 1699700000 Hz at decimation 0) was ignored without notice: no `CLIENT_SYNC`, no close, and the stream continued at the previous center. The minimum itself (330000 Hz) was accepted.
- At decimation 3 (window 41250 to 1699958750 Hz), an `IQ_FREQUENCY` of 50000 Hz was accepted, but the device center stayed at 330000 Hz, the lowest device center the server uses. The IQ center was then 280000 Hz below the device center, inside the device band. So the device center equals the IQ center with control only away from the ends of the range.

### Gain values

Measured on an Airspy HF+ server (FM at 82.5 MHz, decimation 1):

- `GAIN` is an index from 0 to `MaximumGainIndex` (8; `GainStageCount` was 0). Each step changes the IQ level by 6.0 dB; index 8 gives the highest level. This matches the HF+ attenuator, with index n giving (8 - n) x 6 dB of attenuation. The server reported gain 10 in `CLIENT_SYNC`, above `MaximumGainIndex`, with the same level as index 8; whether 10 means AGC is not known. The server set gain 10 again for the next client.
- `IQ_DIGITAL_GAIN` is per client and is about 1.0 dB per unit: 0 is the same as not sending it, 10 gives +10.1 dB, and 16 gives +16.0 dB. It applies to every IQ format (float, int24, int16 and uint8 each rose by 9.6 to 10.4 dB at 10). At 20 the int16 samples reached full scale (but see below: int16 wraps around rather than clipping).
- Details of `IQ_DIGITAL_GAIN` in SpyServer 2.0.1922:
  - The value is a signed 32-bit gain in whole dB; the amplitude factor is `10^(g/20)`. Negative values attenuate. The server does not check the range, and a very large value overflows the factor.
  - The default is 0 until the client sends the setting. It applies only to that client's IQ stream (not to the device, its gain, or the FFT stream), needs no control, and takes effect with the next IQ message.
  - `-1` selects an automatic mode: for each IQ message the server applies the largest whole-dB gain (0 to 150 dB) that keeps the message's peak at or below full scale. It never attenuates.
  - The gain applied to a message is in the upper 16 bits of its `MessageType`. In automatic mode it changes from message to message, so a client that needs a steady level must divide each message by `10^(g/20)`.
  - Out-of-range samples: uint8 (and the 1-, 2- and 4-bit formats, which the public header does not list) clip at full scale; int16 and int24 wrap around (a sample past full scale changes sign); float is not limited. A manual gain with int16 or int24 therefore needs headroom.
  - The integer formats are rounded with first-order error feedback, which shapes the quantization noise: it is lowest near 0 Hz and rises toward the band edges. The uint8 scale is 127 per unit of full scale, not 128 (0.07 dB).
- The digital gain is applied before the samples are converted to the stream format, so it matters for the narrow formats. On an Airspy HF+ server at 384000 Hz (AM rate 48000 Hz, IF about -50 dB; 2026-12-11), uint8 without digital gain lost up to 10 dB of signal-to-noise ratio against float, and 30 to 40 units recovered it; int16 lost nothing with or without the gain, because the receiver noise was above its quantization noise.

## FFT stream and security

The server computes the FFT and sends bins already scaled to the client's dB offset, dB range and display pixel count. This lets SDR# show a wide waterfall over a slow link while receiving only a narrow IQ stream. The DINT4 format halves FFT bandwidth again.

The protocol has no authentication and no encryption. Access control is limited to network reachability and the server's control and bandwidth settings. For a server exposed beyond a trusted network, use an SSH tunnel or a VPN.

## Third-party client integration

Third-party software can implement the client directly, reuse an existing implementation, or read IQ from a command-line client through a pipe.

1. **Implement the client.** The protocol is small: a handshake, about a dozen settings and a fixed-header message loop. The SDR++ `spyserver_source` module is the cleanest reference and uses the same constants as SDR#.
2. **Reuse an existing implementation.** The gr-osmosdr SpyServer source makes SpyServer available to GNU Radio and gqrx. Copy or link the SDR++ client class for C++ applications.
3. **Pipe IQ through stdout.** `ss_client` from spyserver_client writes IQ in the style of `rtl_sdr`, so any program that reads raw IQ on stdin can use SpyServer without protocol code.

### Implementation pitfalls

- Read the 20-byte header, then exactly `BodySize` bytes. TCP is a byte stream, so one `recv()` may return a partial message or several messages.
- Check only the major and minor protocol version.
- Send every setting before `STREAMING_ENABLED = 1`.
- Handle `CLIENT_SYNC` at any time, not only after the handshake.
- Treat each `CLIENT_SYNC` that arrives before the first IQ message as a reply to a setting. It describes an intermediate state: the window of decimation 0, or the IQ center before `IQ_FREQUENCY`. Check the requested frequency against the last one when the first IQ message arrives.
- Respect `MinimumIQDecimation` and `ForcedIQFormat` from `DEVICE_INFO`.
- Do not send a decimation above `DecimationStageCount`: the server ignores it and streams at the full rate.
- Send `GAIN` or retune the device only when `CanControl` is set, and read `CanControl` again in every `CLIENT_SYNC`: control is lost while another client is connected.
- With control, assume the device center equals the requested IQ frequency: the server retunes the device without a `CLIENT_SYNC`. For a zero-IF device this puts the DC spike at the IQ center; request an offset IQ frequency and shift back in the client (as airspy-fmradion does with Fs/4). Exception: near the ends of the frequency range, the device center stays inside the device limits. The IQ stream of an Airspy HF+ server at 768000 Hz (zero IF) had no DC spike: the server delivers it after the DC removal of libairspyhf, which leaves only a small residue at +5 kHz. After a retune, and at the start of streaming, that DC removal needs 0.1 to 0.2 s to settle; until then the hardware DC shows at +5 kHz, stronger than a typical carrier and audible as a short 5 kHz tone in AM. Keep the station far enough from the IQ center that the IQ center plus 5 kHz falls outside the channel filter (airspy-fmradion offsets the station by Fs/4). An RTL-SDR server (1536000 Hz, uint8 forced; 2026-12-11) also delivered IQ with no DC spike: the 0 Hz bin was 3 to 4.5 dB below its neighbors, so the server removes DC, and the device center still equaled the requested IQ frequency at decimations 1, 2 and 4. Whether every RTL-SDR server configuration removes DC is not known.
- Check `IQ_FREQUENCY` against the window before sending it: a value outside the window is ignored without notice.
- Send `STREAMING_ENABLED` soon after the settings; an idle connection is closed after some minutes.
- Accept power-of-two fractions of `MaximumSampleRate` as the IQ rate, or resample downstream.

### Licensing

SpyServer itself is closed-source freeware. The protocol header circulates in GPL-licensed client code (spyserver_client and gr-osmosdr are GPL-3.0). If you distribute a client, check the license of the header copy you start from.

## References

The SDR++ module is the main reference for the protocol constants and client logic. The other repositories show alternative integrations.

| Project | Language, license | Key files | Role |
| --- | --- | --- | --- |
| [SDR++ (AlexandreRouma/SDRPlusPlus)](https://github.com/AlexandreRouma/SDRPlusPlus) | C++, GPL-3.0 | [spyserver_protocol.h](https://github.com/AlexandreRouma/SDRPlusPlus/blob/master/source_modules/spyserver_source/src/spyserver_protocol.h), [spyserver_client.h](https://github.com/AlexandreRouma/SDRPlusPlus/blob/master/source_modules/spyserver_source/src/spyserver_client.h), [spyserver_client.cpp](https://github.com/AlexandreRouma/SDRPlusPlus/blob/master/source_modules/spyserver_source/src/spyserver_client.cpp) in `source_modules/spyserver_source/src/` | Protocol constants and structs (.h); the .cpp defines the free function connect() and the methods of client class `SpyServerClientClass` with `sendHandshake`, `setSetting`, `startStream`, `dataHandler` |
| [spyserver_client (miweber67)](https://github.com/miweber67/spyserver_client) | C++, GPL-3.0 | `ss_client.cc`, `ss_client_if.cc/.h`, `tcp_client.cc/.h`, `spyserver_protocol.h` | Linux command-line client with rtl_sdr-like IQ and rtl_power-like spectrum output (alpha) |
| [gr-osmosdr SpyServer fork (racerxdl)](https://github.com/racerxdl/gr-osmosdr) | C++, GPL-3.0 | [lib/spyserver/spyserver_source_c.h](https://github.com/racerxdl/gr-osmosdr/blob/master/lib/spyserver/spyserver_source_c.h) and the other files in `lib/spyserver/` | GNU Radio source block `spyserver_source_c` by Lucas Teske; used by gqrx |
| [spy2go (racerxdl)](https://github.com/racerxdl/spy2go) | Go; license not stated in the README | `_examples/` folder; API documented on godoc under github.com/racerxdl/spy2go | Go client library by Lucas Teske; work in progress, supports int16 IQ and FFT streams |
| [gr-osmosdr upstream (Osmocom)](https://gitea.osmocom.org/sdr/gr-osmosdr) | C++, GPL-3.0 | | Upstream generic SDR source block; the SpyServer patch was proposed there in 2018 |

Further reading:

- [SpyServer support on gr-osmosdr](https://lists.osmocom.org/pipermail/osmocom-sdr/2018-June/001790.html), Lucas Teske's 2018 osmocom-sdr post
- [GQRX and gr-osmosdr now with support for SpyServer](https://www.rtl-sdr.com/gqrx-and-gr-osmosdr-now-with-support-for-spyserver/), rtl-sdr.com
- [Setting up and using the SpyServer remote streaming server with an RTL-SDR](https://www.rtl-sdr.com/rtl-sdr-tutorial-setting-up-and-using-the-spyserver-remote-streaming-server-with-an-rtl-sdr/), rtl-sdr.com
