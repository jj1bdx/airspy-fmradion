# SpyServerSource design memo

Date: 2026-12-08 (revised after the user's answers to the open questions; see section 10). Branch: dev-spyserver-client (implementation). Status: merged into `dev` on 2026-12-09 (merge commit `f0dbcbe`) and pushed to `origin`. Steps 1 to 7 of section 9 are committed (`4f49069`, `d7be01b`, `dab3455`, `51b35aa`, `b6db60c`, `c285280`, `1b5821e`, `939fcb4`); `02a3224` (2026-12-09) later edited CHANGES.md, and `a40579f` (2026-12-09) changed the default IQ format to int16 (section 2.5). Doc commit `822ab42` (2026-12-09) moved this memo and `doc/spyserver-protocol.md` from `work/` to `doc/`; servers are named server A, B and C instead of by address. `43187e2` (2026-12-09) checks the IQ center window at the first IQ message (section 3.4); `ab86d0b` (2026-12-09) limits the DC spike warning to RTL-SDR servers, takes `freq` as the device center with control, and starts receive-thread messages on a new line (section 9). Real-server test results are in section 11. Section 3.2 records where the TcpClient implementation differs from the sketch; section 9, steps 3 to 6, record the names in `SpyServerProtocol.h`, the deviations, the review fixes, and the test results.

Baseline inputs: `doc/spyserver-protocol.md` (requirements baseline), `include/Source.h`, `include/AirspyHFSource.h`, `sfmbase/AirspyHFSource.cpp`, `sfmbase/RtlSdrSource.cpp`, `main.cpp`, `include/DataBuffer.h`, `include/ConfigParser.h`, `include/IfResampler.h`, `sfmbase/IfResampler.cpp`, `include/FourthConverterIQ.h`, `CMakeLists.txt`, `README.md`, `CONTRIBUTING.md`, `.claude/skills/architecture/SKILL.md`.

## 1. Goals and non-goals

### Goals

1. Add `-t spyserver`: a `Source` subclass, `SpyServerSource`, that receives IQ from an Airspy SpyServer over TCP and pushes `IQSample` blocks into the existing `DataBuffer<IQSample>`.
2. Streaming mode is IQ only (`SPYSERVER_STREAM_MODE_IQ_ONLY` = 1). No FFT, no AF.
3. Add a small POSIX-socket TCP client (`TcpClient`) because the repository has none. It must work on macOS and Linux, handle IPv4, IPv6 and host names, and shut down promptly from `stop()`.
4. **Fixed requirement (sample-rate path).** The IQ rate delivered by the server, `MaximumSampleRate >> decimation`, goes through the existing `IfResampler` path in `main.cpp` to 384 kHz for FM, or to 48 kHz for NBFM, AM, DSB, USB, LSB, CW and WSPR. The new source adds no resampling path of its own. A rate below the target is also resampled up by the same `IfResampler`; the source never refuses a rate only because it is low (section 5.5). Section 5 states exactly how it plugs in.
5. Follow the `AirspyHFSource` model: `ConfigParser` key=value configuration, a worker thread started by `start()` and joined by `stop()`, `operator bool` plus `error()`, `get_device_names()`, `print_specific_parms()`, `dropped_samples()`, and `--realtime` producer policy support.
6. Own the protocol definitions (not copied from GPL code); see section 2.6.

### Non-goals (version 1)

- FFT and AF streams, server-side spectrum, DINT4.
- Authentication, TLS, or tunneling (use SSH or a VPN, as the protocol document says).
- Automatic reconnect. If the connection ends, the stream ends and the program exits with an error (decided; reconnect is a possible future item).
- Server discovery and multi-server selection. `-d list` only prints one generic entry.
- Windows support.
- A separate resampler, a fractional decimation choice, or any rate other than `MaximumSampleRate >> n`.
- PING/PONG keep-alive (justified in section 3.5).

## 2. Protocol subset

All fields are little-endian `uint32`. Source of constants: the SDR++ header
`source_modules/spyserver_source/src/spyserver_protocol.h`
(https://github.com/AlexandreRouma/SDRPlusPlus/blob/master/source_modules/spyserver_source/src/spyserver_protocol.h).

### 2.1 Verification status

- The header was fetched on 2026-12-08 with the WebFetch tool. The tool returns model-processed text, not raw bytes. Every constant and field order below matches `doc/spyserver-protocol.md`, which is an independent source. Still, mark the struct layouts and constants as **verified against the fetched header text, to be confirmed by one packet capture from a real server** (message body sizes 48 and 36, header size 20).
- Items the header does not define and that are therefore **to verify** are listed in section 2.7.
- The header carries a copyright line of Youssef Touil (Airspy) and "Corrections by Ryzerth". The fetched text showed no license grant.

### 2.2 Constants

| Name | Value | Notes |
| --- | --- | --- |
| Protocol version | `(2 << 24) \| (0 << 16) \| 1700` = 0x020006A4 | major in bits 31-24, minor in 23-16, build in 15-0 |
| Max command body | 256 bytes | |
| Max message body | 1 << 20 bytes | reject larger bodies as a protocol error |
| Command: HELLO | 0 | |
| Command: SET_SETTING | 2 | value 1 is not used |
| Command: PING | 3 | not used in v1 |
| Setting: STREAMING_MODE | 0 | send 1 (IQ only) |
| Setting: STREAMING_ENABLED | 1 | send 1 last; send 0 on shutdown (best effort) |
| Setting: GAIN | 2 | gain index, only when `CanControl` |
| Setting: IQ_FORMAT | 100 | stream format value |
| Setting: IQ_FREQUENCY | 101 | Hz |
| Setting: IQ_DECIMATION | 102 | decimation stage |
| Setting: IQ_DIGITAL_GAIN | 103 | semantics to verify; not sent by default |
| Stream type | status 0, IQ 1, AF 2, FFT 4 | |
| Stream format | invalid 0, uint8 1, int16 2, int24 3, float 4, DINT4 5 | |
| Message: DEVICE_INFO | 0 | |
| Message: CLIENT_SYNC | 1 | |
| Message: PONG | 2 | ignore |
| Message: READ_SETTING | 3 | ignore |
| Message: IQ uint8 / int16 / int24 / float | 100 / 101 / 102 / 103 | |
| Message: AF (200-203), FFT (300, 301) | | not requested; skip the body if received |
| Device type | invalid 0, Airspy One 1, Airspy HF+ 2, RTL-SDR 3 | Airspy R2 and Mini both report 1; distinguish them by `MaximumSampleRate` (seen 2026-12-11: R2 10000000, Mini 6000000) |

The `MessageType` field: mask with 0xFFFF before comparing (SDR++ treats the upper 16 bits as flags).

### 2.3 Byte layouts

Client command header (8 bytes):

| Offset | Field |
| --- | --- |
| 0 | CommandType |
| 4 | BodySize |

HELLO body: `ProtocolVersion` (4 bytes), then the client name as raw bytes (no length field; `BodySize` = 4 + name length). Use the name `airspy-fmradion`. NUL terminator: **to verify** (send none; SDR++ behavior to be checked).

SET_SETTING body (8 bytes): `Setting` (4), `Value` (4). A complete command is therefore 16 bytes: `{2, 8, Setting, Value}`.

Server message header (20 bytes):

| Offset | Field | Use |
| --- | --- | --- |
| 0 | ProtocolID | server version; check major and minor only (`id >> 24`, `(id >> 16) & 0xFF`) |
| 4 | MessageType | low 16 bits are the type |
| 8 | StreamType | 0 status, 1 IQ |
| 12 | SequenceNumber | per stream; gap detection on the IQ stream |
| 16 | BodySize | bytes after the header |

DEVICE_INFO body (48 bytes, 12 fields in this order): DeviceType, DeviceSerial, MaximumSampleRate, MaximumBandwidth, DecimationStageCount, GainStageCount, MaximumGainIndex, MinimumFrequency, MaximumFrequency, Resolution, MinimumIQDecimation, ForcedIQFormat.

CLIENT_SYNC body (36 bytes, 9 fields in this order): CanControl, Gain, DeviceCenterFrequency, IQCenterFrequency, FFTCenterFrequency, MinimumIQCenterFrequency, MaximumIQCenterFrequency, MinimumFFTCenterFrequency, MaximumFFTCenterFrequency.

Accept bodies larger than these sizes (ignore trailing bytes) and reject smaller ones. Parse with explicit byte offsets and a `load_le32()` helper (`memcpy` plus byte swap when `std::endian::native` is big), not by casting packed structs.

### 2.4 IQ data formats and conversion to `IQSample`

IQ message body: interleaved I, Q pairs. Sample count = `BodySize / (2 * bytes_per_component)`. A body that is not a whole number of samples is a protocol error.

| Message type | Component | Bytes per I/Q pair | Conversion to float | Source of scale |
| --- | --- | --- | --- | --- |
| 100 uint8 | offset binary, 128 = zero | 2 | `(v - 128) / 128` | same as `RtlSdrSource::callback` (sfmbase/RtlSdrSource.cpp, `re / 128`) |
| 101 int16 | signed LE | 4 | `v / 32768` | to verify |
| 102 int24 | signed LE, 3 bytes, sign-extend bit 23 | 6 | `v / 8388608` | to verify |
| 103 float | IEEE 754 LE | 8 | as is (full scale +-1.0) | to verify |

Float was the default format for most servers until 2026-12-09; int16 is the default since `a40579f` (section 2.5). The float scale (full scale +-1.0) was the assumption that mattered most and is the first item to check with a real server (section 8.3). Decode by the `MessageType` of each message, not by the configured format. A server that forces another format (`ForcedIQFormat`) is then handled without special cases.

Absolute level matters downstream: the IF squelch (`-l`) and the `if_rms` display use the sample magnitude. The scale above gives the same +-1.0 full scale as the other sources.

### 2.5 Format selection

Key: `format=auto|float|int24|int16|uint8`, default `auto`.

**Revised 2026-12-09 (`a40579f`, the user's decision):** the format given with `format=` is requested first; without it, the default is `int16` instead of `float` (rule 3 below); RTL-SDR is unchanged (`uint8`). A server-forced format still wins (rule 1). The no-data hint now applies to an explicit `format=float` or `format=int24` and suggests `format=int16` or `format=uint8`; the automatic choice gets no hint. The original text follows, with rule 3 and the fallback paragraph updated.

Preference order (quality first, bandwidth last): **float, int24, int16, uint8**. The `auto` rules, applied in this order:

1. If `DEVICE_INFO.ForcedIQFormat` is nonzero, use it. Valid IQ values are 1 to 4. If the user gave an explicit `format=` that differs, print `WARNING: server forces IQ format X; format=Y ignored`. A forced value of 5 (DINT4) or above 5 is not an IQ format; fail with an error.
2. Else, if `DeviceType` is RTL-SDR (3), use `uint8`. The RTL-SDR ADC has 8 bits, so wider formats add bandwidth and no information.
3. Else use `int16` (`float` before `a40579f`). int16 needs half the network rate of float.

An explicit `format=` value is used as given unless rule 1 applies. `uint8` is intended for low-bandwidth links and for RTL-SDR servers.

Fallback order: there is no automatic renegotiation, because SET_SETTING has no reply. The source decodes by the `MessageType` of each IQ message (section 2.4). If the first IQ message has a different type from the one requested, it prints one notice and continues. If no IQ data arrives within the 5 s idle timeout after an explicit `format=float` or `format=int24`, the error text suggests `format=int16` or `format=uint8` (before `a40579f`: in `auto` mode with float, it suggested `format=int24`, then `int16`, then `uint8`). Whether every server version accepts float and int24 is to be tested (section 2.7, item 10).

Payload size per format (bytes per complex sample = 2 x component size). Bitrates exclude the 20-byte message header and TCP/IP overhead, which add about 1 to 3 percent:

| Format | Bytes per complex sample | HF+ at 384 kHz | R2 at 625 kHz | RTL-SDR at 640 kHz |
| --- | --- | --- | --- | --- |
| uint8 | 2 | 0.77 MB/s, 6.1 Mbit/s | 1.25 MB/s, 10.0 Mbit/s | 1.28 MB/s, 10.2 Mbit/s |
| int16 | 4 | 1.54 MB/s, 12.3 Mbit/s | 2.50 MB/s, 20.0 Mbit/s | 2.56 MB/s, 20.5 Mbit/s |
| int24 | 6 | 2.30 MB/s, 18.4 Mbit/s | 3.75 MB/s, 30.0 Mbit/s | 3.84 MB/s, 30.7 Mbit/s |
| float | 8 | 3.07 MB/s, 24.6 Mbit/s | 5.00 MB/s, 40.0 Mbit/s | 5.12 MB/s, 41.0 Mbit/s |

Guidance for README: wired 100 Mbit/s Ethernet carries all rows. A weak Wi-Fi link or a mobile link needs `format=int16` or `format=uint8`; the dynamic range of `uint8` is about 48 dB, which is adequate for NBFM and AM and for RTL-SDR servers.

### 2.6 License point

airspy-fmradion is GPL-3.0, and SDR++, spyserver_client and gr-osmosdr are GPL-3.0, so code reuse is license-compatible. Recommendation: do not copy. Write `include/SpyServerProtocol.h` from this memo: our own `enum class` names, explicit byte offsets, and our own serializer and parser functions. Constants and field order are protocol facts. Cite the SDR++ header in a comment as the reference. The header itself shows a copyright line without a visible license grant, which is one more reason not to paste it.

### 2.7 Items not defined by the header (to verify with a real server)

1. Whether the HELLO name has a NUL terminator. **Seen 2026-12-09 (server D, capture):** the client sends none, and the server accepts it.
2. Meaning of `GAIN` value: assumed gain index in `0..MaximumGainIndex`. **Measured 2026-12-09 (server D, HF+):** an index from 0 to 8, 6.0 dB per step, 8 the highest level; the server's own value 10 (above `MaximumGainIndex`) gives the same level as 8 (`doc/spyserver-protocol.md`, "Gain values").
3. Meaning and range of `IQ_DIGITAL_GAIN`. Do not send it in v1 unless the user needs it (step 8 in section 9 is gated on this). **Measured 2026-12-09 (server D, HF+):** about 1.0 dB per unit, 0 the same as not sent, applied to every format, per client (no control needed); int16 clips at 20 on a -17 dBFS signal. **Measured 2026-12-11 (server D, HF+ at 384000 Hz, AM rate 48000 Hz; section 11):** it improves the signal-to-noise ratio only with uint8 (up to 10 dB at HF+ AM levels); with int16 it scales signal and noise alike. **Server behavior (2026-12-11):** whole dB, signed, no range check, default 0, `-1` for a per-message automatic gain reported in the upper 16 bits of `MessageType`; uint8 clips, int16 and int24 wrap around, float is not limited (`doc/spyserver-protocol.md`, "Gain values"). **Declined by the user (2026-12-11):** `dgain=` is not implemented for the time being.
4. Whether `DecimationStageCount` is an inclusive or exclusive upper bound for the decimation value. Default selection uses `n < DecimationStageCount`; an explicit `decimation=DecimationStageCount` is accepted only after the check. **Seen 2026-12-09 (server D):** for 1475000 Hz the server reports 9 stages; the client accepts 0 to 8, and `decimation=8` (5761 Hz) streams at the expected rate. Whether the server accepts 9 is untested. **Seen 2026-12-09 (server D at 384000 Hz, 7 stages, raw probe, section 11):** the bound is inclusive: decimation 7 (= `DecimationStageCount`) was accepted (3000 Hz, window for that decimation); decimation 8 was ignored without a CLIENT_SYNC, and the server streamed at decimation 0. The client keeps refusing `decimation=DecimationStageCount` (user decision, 2026-12-09: that stage, 3000 Hz here or 2880 Hz at 1475000 Hz, is below every demodulator rate).
5. Whether the server answers a SET_SETTING (it appears to send a CLIENT_SYNC only when state changes). The design does not depend on an answer; the measured data rate check (section 3.4) detects a wrong rate. **Seen 2026-12-09 (server D, control off):** a CLIENT_SYNC after `STREAMING_MODE` or `IQ_FORMAT` and one after `IQ_DECIMATION`, none after `IQ_FREQUENCY`, all before the first IQ message (section 3.4).
6. Whether the server closes idle connections between the handshake and `STREAMING_ENABLED`. **Seen 2026-12-09 (server D, section 11):** idle gaps of 10 to 300 s after `configure()` were followed by normal streaming; after 600 s the server had closed the connection. So the server closes an idle connection after somewhere between 300 and 600 s.
7. The IQ message body size the server uses (the design handles any size up to 1 MiB).
8. Typical `MaximumSampleRate` per device type (section 5.6 uses assumed values).
9. The scale of the int16, int24 and float IQ samples. Assumed: `v / 32768`, `v / 8388608`, and float full scale +-1.0. The float scale is the most important because float is the default for non-RTL-SDR servers. **Checked 2026-12-09:** int16 agrees with float (server C); int24 and uint8 also agree within 0.2 dB of IF level (server D).
10. Whether every server version and device type accepts `IQ_FORMAT` float and int24, and what `ForcedIQFormat` values occur in practice. **Seen 2026-12-09 (server D, HF+):** float and int24 accepted; `force_8bit = 1` in `spyserver.config` gives `ForcedIQFormat` uint8.
11. Whether setting `IQ_FREQUENCY` moves the device center when `CanControl` is true (see the "To test with a real server" list in section 8.3). **Seen 2026-12-09 (server D):** the server tuned from 100 MHz to 810 kHz, but no CLIENT_SYNC followed, so the new device center was not reported. **Answered 2026-12-09 (server D, HF+, section 11):** yes; the device center becomes exactly the IQ center (`freq`), reported only in a CLIENT_SYNC that another client's connection triggers. When the controlling client leaves, the device center returns to the server's own (100 MHz).
12. Multiple clients. **Seen 2026-12-09 (server D, section 11):** control is granted only while one client is connected. A second client gets `CanControl` 0 with the window around the first client's device center, and the first client gets a CLIENT_SYNC with `CanControl` 0 (window: its device center alone); when the second leaves or is refused, the first gets `CanControl` 1 again, and when the first leaves, the second gets `CanControl` 1. So two clients never both control the device, and the resend limit of section 3.4 (mid-stream, item 3) cannot be reached on this server.

## 3. Class design

### 3.1 Why a separate `TcpClient`

Decision: a small separate class in `include/TcpClient.h` and `sfmbase/TcpClient.cpp`.

- It has no knowledge of the protocol, so it is testable alone and reusable.
- It keeps socket error handling (`getaddrinfo`, `poll`, `errno`, partial I/O, platform `SIGPIPE` differences) out of the protocol state machine.
- `SpyServerSource` stays about the protocol and the sample conversion.
- Cost: two more files and CMake entries. Acceptable.

### 3.2 `TcpClient` sketch

```cpp
// include/TcpClient.h
#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

class TcpClient {
public:
  enum class Result { Ok, Timeout, Closed, Cancelled, Error };

  TcpClient() = default;
  ~TcpClient();                      // close()
  TcpClient(const TcpClient &) = delete;
  TcpClient &operator=(const TcpClient &) = delete;

  /// Resolve host (name, IPv4 or IPv6 literal) and connect.
  /// Tries every getaddrinfo result in order, each within the timeout.
  bool connect(const std::string &host, const std::string &port,
               std::chrono::milliseconds timeout, std::string &error);

  /// Request a receive buffer size; call after connect(). Returns the value
  /// the kernel granted (getsockopt), or 0 on failure.
  int set_receive_buffer(int bytes);

  /// Read exactly len bytes. Waits at most idle_timeout for each wait for
  /// data; returns Cancelled when *cancel becomes true (checked at least
  /// every 100 ms), Closed on orderly peer shutdown, Timeout, or Error.
  Result read_exact(void *dst, std::size_t len,
                    std::chrono::milliseconds idle_timeout,
                    const std::atomic_bool *cancel);

  /// Write all bytes; loops over partial writes; thread-safe against other
  /// write_all() calls (internal mutex).
  Result write_all(const void *src, std::size_t len,
                   std::chrono::milliseconds timeout);

  /// Wake any blocked read_exact()/write_all() in another thread. Safe to
  /// call from any thread; does not close the descriptor.
  void shutdown() noexcept;

  /// Close the descriptor. Call only when no other thread uses the object
  /// (after joining the reader).
  void close() noexcept;

  bool is_open() const noexcept;
  std::string peer() const;         // "host:port (resolved address)"
  const std::string &last_error() const { return m_error; }

private:
  Result wait_fd(short events, std::chrono::milliseconds timeout,
                 const std::atomic_bool *cancel);
  std::atomic<int> m_fd{-1};
  std::mutex m_write_mutex;
  std::vector<std::uint8_t> m_rxbuf;   // 64 KiB read-ahead
  std::size_t m_rx_pos = 0, m_rx_end = 0;
  std::string m_peer, m_error;
};
```

Design decisions:

| Topic | Decision | Reason |
| --- | --- | --- |
| Blocking mode | Non-blocking descriptor, `poll()` for every wait | Uniform timeouts and cancellation on macOS and Linux without `SO_RCVTIMEO` differences; connect timeout with the same mechanism |
| Connect | `getaddrinfo(AF_UNSPEC, SOCK_STREAM, AI_NUMERICSERV)` (implemented without `AI_ADDRCONFIG`; see "As implemented" below); for each result: non-blocking `connect`, `poll(POLLOUT)` with timeout, check `SO_ERROR`; next address on failure | Host names, IPv4, IPv6, dual-stack fallback. Default timeout 5 s (`timeout` key). `getaddrinfo` itself has no timeout; document it |
| Resolution | Done in `configure()` on the main thread | Main already holds no threads except the signal thread at that point (`main()`, where the signal mask is set) |
| `TCP_NODELAY` | Set | Commands are 16 bytes and rare; avoids Nagle delay on a retune. No cost for the receive direction |
| `SO_RCVBUF` | Left at the system default until the rate is known; then `set_receive_buffer(clamp(rate_bytes_per_s / 4, 256 KiB, 4 MiB))` before `STREAMING_ENABLED`. Print the granted size in `print_specific_parms()` | About 250 ms of data covers scheduling stalls of the receive thread. The kernel may clamp it (Linux doubles the value and caps at `rmem_max`; macOS caps at `kern.ipc.maxsockbuf`). On Linux an explicit value disables receive buffer autotuning, so do not set it before the handshake and keep it modest |
| `SIGPIPE` | `MSG_NOSIGNAL` on Linux; `SO_NOSIGPIPE` on macOS (implemented: set before connect) | `main.cpp` blocks only SIGINT, SIGQUIT and SIGTERM (in `main()`). A write to a closed socket would otherwise kill the process |
| `TCP_KEEPALIVE` | Set `SO_KEEPALIVE` | Detects a dead peer when the stream is idle before `start()`; the data loop uses its own idle timeout |
| Exact-length reads | `read_exact()` loops on `recv` until `len` bytes arrive; EINTR retried; `EAGAIN` goes to `poll`; `recv` returning 0 gives `Closed` | TCP is a byte stream. A header or body can arrive split across several `recv` calls, and several messages can arrive in one |
| Read-ahead | 64 KiB internal buffer. A request smaller than the buffered amount is a `memcpy`; a request larger than the buffer capacity reads straight into the destination | Header (20 bytes) plus body would otherwise cost two syscalls per message; coalesced messages cost one |
| Shutdown | `shutdown(fd, SHUT_RDWR)` from `stop()`; `close()` only after the reader thread is joined | `shutdown` wakes a blocked `poll`/`recv` on both macOS and Linux. Closing a descriptor another thread still uses allows descriptor reuse races |
| Cancellation | `read_exact` polls in slices of at most 100 ms and checks `*cancel` | The `stop_flag` set by a signal ends the thread even if `shutdown()` is not called |
| Write | `poll(POLLOUT)` loop; mutex-protected | The reader thread may send a corrective `IQ_FREQUENCY` while `stop()` sends `STREAMING_ENABLED=0` |

**As implemented (`d7be01b`).** Differences from the sketch and the table above, after the cpp-expert review:

- **No `AI_ADDRCONFIG`.** With it, `getaddrinfo()` can drop every IPv6 result, `::1` included, on a host whose only IPv6 address is the loopback. Without it, an unusable address family fails quickly in `connect()` and the next address is tried. `AI_NUMERICSERV` is set, so the port must be numeric.
- **Socket options.** `FD_CLOEXEC`, `O_NONBLOCK` and (macOS) `SO_NOSIGPIPE` are set before `connect()`, because macOS `setsockopt()` can fail on a connection the peer has already reset. `TCP_NODELAY` and `SO_KEEPALIVE` are set after `connect()`, and a failure is ignored.
- **`last_error()`** returns `std::string` by value under a mutex, because the receive thread and a writing thread can both set it. The text is set for `Error` results and for `Closed` results caused by `ECONNRESET` or `EPIPE`. Since 2026-12-13, `connect()` and an orderly close by the peer (`recv()` returned 0) clear it, so a close message does not show an older error.
- **`shutdown()` is sticky until the next `connect()`.** After it, `read_exact()` and `write_all()` return `Cancelled`, not `Closed`, and `write_all()` sends nothing. `stop()` must therefore send `STREAMING_ENABLED=0` before `shutdown()`, as section 3.6 already orders. `read_exact()` still returns bytes already in its buffer.
- **`try_write_all()`** (2026-12-13) is `write_all()` that returns `Timeout` at once, without sending, when another thread is inside `write_all()`. `SpyServerSource::stop()` uses it for the best-effort `STREAMING_ENABLED=0`, so that it does not wait for a receive thread that is sending an `IQ_FREQUENCY` request (up to 1 s); `shutdown()` then ends that write within 100 ms.
- **The cancel flag** is checked on every pass of the `read_exact()` loop, not only while waiting, so data that keeps arriving does not delay cancellation.
- **Any `read_exact()` result other than `Ok` ends the connection.** After a timeout or cancellation in the middle of a request, the number of bytes consumed is unknown, so the stream position is lost. `SpyServerSource` must not retry a read.
- **Timeouts are per wait.** The `write_all()` timeout applies to each wait for buffer space, not to the whole call. The connect timeout applies to each address, so a name with several unreachable addresses can take that many timeouts. `connect()` takes an optional cancel flag, which it checks at least every 100 ms while it waits for a connection (since 2026-12-13); name resolution has no timeout and cannot be cancelled.
- **`set_receive_buffer()`** ignores a `setsockopt()` failure and returns the size `getsockopt()` reports (macOS refuses sizes above `kern.ipc.maxsockbuf` instead of clamping).

Tested on macOS with a scratch driver (not committed): IPv4, `::1` and `localhost` streams with mixed request sizes, a refused port, an unresolvable host, a non-numeric port, a 500 ms connect timeout to 192.0.2.1, the idle timeout, `shutdown()` and cancel-flag wakeups (also while data keeps arriving), peer close in the middle of a read, a 4 MiB `write_all()` to a slow reader, a write to a closed peer (no `SIGPIPE`), and reconnect. The Linux paths are untested.

### 3.3 `SpyServerSource` header sketch

```cpp
// include/SpyServerSource.h
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Source.h"
#include "SpyServerProtocol.h"
#include "TcpClient.h"

class SpyServerSource : public Source {
public:
  /// No network access here; dev_index must be 0.
  explicit SpyServerSource(int dev_index);
  virtual ~SpyServerSource() override;     // calls stop(), then closes

  /// Connect, handshake, validate, send all settings except STREAMING_ENABLED.
  virtual bool configure(const std::string &configuration) override;
  virtual std::uint32_t get_sample_rate() const override;   // IQ rate
  virtual std::uint32_t get_frequency() const override;     // IQ center
  virtual bool is_low_if() const override { return true; }  // no Fs/4 shift
  virtual void print_specific_parms() const override;
  virtual bool start(DataBuffer<IQSample> *buf,
                     std::atomic_bool *stop_flag) override;
  virtual bool stop() override;             // idempotent
  virtual operator bool() const override {
    return m_error.empty();                 // a thread failure shows after stop()
  }

  /// One generic entry: there is no server enumeration.
  static void get_device_names(std::vector<std::string> &devices);

private:
  struct Settings;                          // parsed -c values
  bool parse_configuration(const std::string &text, Settings &s);
  bool handshake();                         // HELLO, DEVICE_INFO, CLIENT_SYNC
  bool choose_decimation(const Settings &s);
  bool send_setting(SpyServerSetting id, std::uint32_t value);
  void run();                               // receive thread body
  bool read_message(SpyServerMessageHeader &h);
  void handle_client_sync(const std::uint8_t *body, std::size_t len);
  void convert_and_push(const SpyServerMessageHeader &h);
  void fail(const std::string &message);    // thread-safe; Source::fail_from_thread()

  TcpClient m_tcp;
  SpyServerDeviceInfo m_info{};
  SpyServerClientSync m_sync{};             // updated by the thread: guarded
  std::mutex m_sync_mutex;
  std::uint32_t m_decimation = 0;
  std::uint32_t m_sample_rate = 0;          // MaximumSampleRate >> m_decimation
  std::atomic<std::uint32_t> m_iq_frequency{0};
  std::uint32_t m_format = 0;               // stream format sent in IQ_FORMAT
  bool m_explicit_rate = false;             // srate= or decimation= given
  std::size_t m_block_length = 0;           // samples per pushed block
  std::unique_ptr<std::thread> m_thread;
  std::atomic_bool m_stopping{false};
  // statistics (written by the thread, read by print_specific_parms)
  std::atomic<std::uint64_t> m_messages{0}, m_gap_events{0}, m_lost_messages{0};
  std::vector<std::uint8_t> m_body;         // reused message body buffer
  IQSampleVector m_pending;                 // reblocking accumulator
};
```

Notes on the interface:

- `is_low_if()` returns true. In `main()`, `enable_fs_fourth_downconverter = !is_low_if()`; the Fs/4 converter exists only because the zero-IF devices tune the hardware to `f - Fs/4` (compare `AirspyHFSource::configure()`). SpyServer IQ is already centered on `IQ_FREQUENCY` by the server's DDC, so no shift is applied. The name "low IF" is misleading for this case; add a comment in `SpyServerSource.h` stating that true means "no Fs/4 shift needed".
- `get_frequency()` returns the IQ center frequency actually in effect, and `m_confFreq` is the requested frequency. `main()` prints both only when they differ by more than 1 Hz; `main()` uses `get_frequency()` for the ppm display.
- The constructor performs no I/O because `main()` calls `get_device()`, which constructs the source before `configure()` and has no host to give it. All network work is in `configure()`.
- `get_device_names()` returns `{"SpyServer (set host= and port= with -c)"}`. This makes `-d 0` (the default) valid and `-d list` print one line (`get_device()` and the `-d list` code in `main()`).
- Do not use a static `m_this` pointer as the other sources do (`AirspyHFSource::m_this`). The receive thread is a member function and needs no C callback.
- Thread safety of errors: `Source::error()` (include/Source.h) is non-virtual and unsynchronized. The thread never writes `m_error`. It calls `fail()`, which calls `Source::fail_from_thread()` (the base-class state, as in the three device sources; before 2026-12-13 the class kept its own `m_failed` and `m_thread_error`). `stop()` moves the text into `m_error` with `collect_thread_error()` after the join. `operator bool` reads `m_error` only, so a failure in the thread shows after `stop()`. See section 3.7.

### 3.4 Receive thread and state machine

Phases and who runs them:

| State | Thread | Action | Failure |
| --- | --- | --- | --- |
| 1 Connect | main, in `configure()` | `TcpClient::connect` | error text with host, port, `strerror` |
| 2 HELLO | main | send HELLO | write error |
| 3 Wait DEVICE_INFO + CLIENT_SYNC | main | read messages until both arrived or 5 s (the `timeout` key) elapsed; check protocol major/minor; ignore other types | timeout, protocol mismatch, body too large, wrong size |
| 4 Validate and choose | main | section 4 and 5 rules: frequency window, decimation, format, gain | error text; no settings sent yet |
| 5 Settings | main | `STREAMING_MODE=1`, `IQ_FORMAT`, `IQ_DECIMATION`, `IQ_FREQUENCY`, optional `GAIN` | write error |
| 6 Receive buffer | main | `set_receive_buffer` | warning only |
| (configure returns; main builds the resampler and decoders) | | | |
| 7 Enable | main, in `start()` | send `STREAMING_ENABLED=1`, then create the thread | error returned from `start()` |
| 8 Data loop | receive thread | read header, read body, dispatch by type | `fail()`, then push_end |
| 9 Exit | receive thread | flush nothing, `m_buf->push_end()`, `mark_ready()` if not done | |

`STREAMING_ENABLED=1` is sent from `start()`, not `configure()`, because main spends time between the two (resampler and filter construction, audio setup in `main()` between `configure()` and `start()`). Enabling earlier would let the server drop data while nobody reads, and the first block would be stale.

The data loop in `run()`:

```
loop until stop_flag or m_stopping:
    read_message(header)            // 20 bytes, idle timeout 5 s -> fail("stalled")
    if BodySize > 1 MiB            -> fail("protocol error")
    read body into m_body (resize, reused)
    switch (MessageType & 0xFFFF):
      100..103: check sequence; convert_and_push
      1: handle_client_sync
      0: ignore (a second DEVICE_INFO is not expected; log once)
      2, 3: ignore
      default: ignore body (already consumed); count unknown types
```

Sequence number gap detection:

- Track `m_expected_seq` for `StreamType == 1` only. First IQ message initializes it.
- `delta = seq - m_expected_seq` as `uint32_t` arithmetic (wraps correctly). `delta == 0` is normal. A small positive `delta` means `delta` messages were lost. A very large value (above 2^31) is a reorder or a reset, treated as a resync without counting.
- On loss: `m_lost_messages += delta`, `m_gap_events++`, and add `delta * samples_in_this_message` to the inherited `m_dropped_samples` (an estimate; the message size is assumed constant). Print one line to stderr at the first gap of an episode (same policy as `DataBuffer::push()`), not per gap.
- The existing exit summary already prints `source.dropped_samples()` (`main()`, the exit summary), so the estimate is reported without a main.cpp change.
- Do not discard the partially filled reblock accumulator on a gap; the phase discontinuity is one click in the audio, and splicing is the only other choice.
- Rate verification: for the first 2 seconds of streaming, count received samples and compare against `m_sample_rate`. If the measured rate differs by more than 5 percent, print a warning ("server delivers about X Hz, expected Y Hz"). This catches a rejected decimation setting, since SET_SETTING has no reply.

Reblocking: each message is converted straight into `m_pending` (reserve `m_block_length`). Whenever it reaches `m_block_length` samples it is pushed with `std::move` and a new vector is reserved; a long message produces several blocks. Reason: `main()` derives the nominal block period from the first block and states "Blocks of the sources have a fixed length", and `IfResampler::process` asserts `input_size <= max_input_length` = 65536 (sfmbase/IfResampler.cpp, `assert(input_size <= max_input_length)`). Default block length: the largest power of two not above `rate / 100`, clamped to `[1024, 65536]`, so that one block is about 5 to 10 ms (384 kHz gives 2048, the same as `AirspyHFSource`, see the `if_blocksize` switch in `main()`). `blklen=<int>` overrides it within the same clamp (as `RtlSdrSource::configure()` does).

`CLIENT_SYNC` before the first IQ message (`43187e2`, 2026-12-09): the server answers the settings of state 5 with CLIENT_SYNC messages that describe intermediate states (section 2.7, item 5): the window of decimation 0 is the device center alone, and the IQ center is the one before `IQ_FREQUENCY`. Evaluating them as mid-stream changes gave a false "outside the server's IQ center range" warning with control off, and a needless `IQ_FREQUENCY` resend with control on. `handle_client_sync()` now only records them. At the first IQ message, `settle()` checks the last one once:

1. With `CanControl` 0: a `freq` outside its window ends the stream with an error that names the window, the IQ rate and the device center; a `freq` inside it prints `SpyServer: control not allowed: device center ... Hz; freq can be ... to ... Hz at ... Hz`. A zero maximum means no window, as in `check_frequency()`.
2. With `CanControl` 1 the window is not checked: the server moves the device to follow `IQ_FREQUENCY`. `43187e2` assumed that a CLIENT_SYNC for such a move arrives before the first IQ message. Server D sent none when it retuned from 100 MHz to 810 kHz (section 11), so with control the device center in `prev` can be out of date. The follow-up to `43187e2` (section 9) therefore skipped item 4 with control. Since `ab86d0b`, `settle()` takes `freq` also as the device center with control, because server D tuned the device center to exactly `IQ_FREQUENCY` (section 11, item 10 test).
3. The requested frequency becomes the IQ center of the baseline for later CLIENT_SYNC messages, since none follows `IQ_FREQUENCY`; `get_frequency()` keeps the requested value.
4. The DC spike check runs once, with and without control (`ab86d0b`, user decision, 2026-12-09; from the follow-up to `43187e2` until then, only with `CanControl` 0). It warns only for RTL-SDR and unknown device types (section 4). With control the device center is taken as `freq`, so on an RTL-SDR server the warning appears at startup; a later CLIENT_SYNC that confirms the centers is no change.

`CLIENT_SYNC` mid-stream (`handle_client_sync`, after the first IQ message):

1. Parse and store under `m_sync_mutex`.
2. Print a one-line notice to stderr when `DeviceCenterFrequency`, `IQCenterFrequency` or `CanControl` changed.
3. If `IQCenterFrequency != m_iq_frequency` and the requested frequency lies in the new `[MinimumIQCenterFrequency, MaximumIQCenterFrequency]`, send `IQ_FREQUENCY` again with the requested value (from the receive thread, through the mutex-protected `write_all`), at most 3 times in a row, then warn. Never observed: server D gives control to one client only, so another client cannot move the IQ center of a client with control (section 2.7, item 12).
4. If the requested frequency is outside the new window: print a warning, update `m_iq_frequency` to `IQCenterFrequency`, and keep streaming. The audio will be mistuned, so the warning is the only feedback. Do not abort (a second client retuning the device must not kill a running session).
5. Never change gain or decimation here.

### 3.5 PING/PONG

Not needed in v1.

- The server sends IQ continuously once streaming is enabled; the receive idle timeout (5 s) detects a dead server, and `SO_KEEPALIVE` covers the pre-start window.
- PING is useful only to measure round-trip time or to hold an idle control session open. Neither applies.
- If item 6 in section 2.7 shows the server drops idle sessions between `configure()` and `start()`, add a PING from `start()` or move `STREAMING_ENABLED` earlier. `PONG` bodies are ignored already.

### 3.6 Stop and teardown ordering

`main.cpp` ends the loop (stop flag or `pull_end_reached`), closes audio, then calls `up_srcsdr->stop()` (after the loop in `main()`), prints the summary, and lets the destructor finish.

`SpyServerSource::stop()` (idempotent, so the destructor calls it too):

1. If `m_thread` is null, return true.
2. `m_stopping = true`.
3. Best effort: `write_all(STREAMING_ENABLED=0)` with a 100 ms timeout; ignore failure.
4. `m_tcp.shutdown()` wakes the blocked `poll`/`recv`.
5. `m_thread->join()`; `m_thread.reset()`.
6. `m_tcp.close()`.
7. Move the thread error (if any) into `m_error`.
8. `m_producer->check()` before the join, as the other sources do (`AirspyHFSource::stop()`).

The thread's last action is `m_buf->push_end()`, as `RtlSdrSource::run` does (at the end of `RtlSdrSource::run()`), so a main loop blocked in `DataBuffer::pull()` wakes and exits when the server closes the connection.

`--realtime`: in `start()` call `make_producer("SpyServer", m_block_length / rate)` (as `RtlSdrSource::start()` does). In `run()` call `apply_self()`, `mark_ready()` and `tick()` on each loop pass, and call `mark_ready()` on every exit path, otherwise `wait_realtime_ready()` (called in `main()` after `start()`) waits its full 2 s.

### 3.7 Error propagation to main.cpp

- `configure()` failures: return false with `m_error` set; `main()` prints `ERROR: configuration: ...` and exits.
- `start()` failures (send error): return false; `main()` prints and exits through `operator bool`.
- Failures in the running thread: `fail()` stores the message through `Source::fail_from_thread()` and the thread then calls `push_end()`. The main loop ends through `pull_end_reached()` and sets the stop flag, but **`main()` did not print the source error after the loop** when this was designed. The required change (done): after `up_srcsdr->stop()`, if `!(*up_srcsdr)` print `ERROR: source: {error()}` and return a nonzero exit status. The same silent failure of the device sources was fixed on 2026-12-12 for the two Airspy sources and on 2026-12-13 for `RtlSdrSource` (a lost device now fails with "RTL-SDR: the device stopped streaming").

## 4. Configuration keys (`-c`)

`ConfigParser` splits on `,` and `&` and at the first `=` only (sfmbase/ConfigParser.cpp), so `host=::1` and `host=fe80::1%en0` parse correctly. Values are parsed with `Utility::parse_int(s, v, allow_unit)` (`Utility::parse_int()` in include/Utility.h), which accepts unit suffixes when the third argument is true, as the other sources use for `freq` and `srate`.

| Key | Default | Meaning |
| --- | --- | --- |
| `host=<string>` | `127.0.0.1` | server name, IPv4 or IPv6 literal |
| `port=<int>` | `5555` | TCP port, 1..65535 |
| `freq=<int>` | `100000000` | desired center frequency in Hz; becomes `IQ_FREQUENCY` |
| `srate=<int>` | not given: automatic choice | requested IQ rate in Hz; must equal `MaximumSampleRate >> n` for an allowed `n`. `list` prints the allowed rates as the error text (as `AirspyHFSource::configure()` does). An explicit value takes priority over the automatic choice and is accepted whenever it is a valid stage, also below the target rate (with a warning; section 5.5). An invalid value is an error that lists the valid rates |
| `decimation=<int>` | not given: automatic choice | decimation stage `n` instead of `srate`; giving both is an error unless consistent; same priority and validity rules as `srate` |
| `format=<string>` | `auto` | `auto`, `float`, `int24`, `int16`, `uint8`; rules and fallback order in section 2.5 |
| `gain=<int>` | not sent | gain index `0..MaximumGainIndex`; sent only when `CanControl` |
| `blklen=<int>` | derived | samples per pushed block, clamped to `[1024, 65536]` |
| `timeout=<int>` | `5000` | connect and handshake timeout in ms |
| `dgain=<int>` | not sent | digital gain; not implemented in version 1, deferred until its semantics are verified (section 2.7, item 3) |

Behavior rules:

- **Frequency mapping.** `freq` maps directly to `IQ_FREQUENCY`. `m_confFreq = freq`. `get_frequency()` returns the requested frequency until a CLIENT_SYNC after the first IQ message reports another IQ center (section 3.4; before `43187e2`, any CLIENT_SYNC after the settings). No Fs/4 offset: the server's per-client DDC centers the IQ stream on `IQ_FREQUENCY` (for contrast, `AirspyHFSource::configure()` shifts the tuner by Fs/4 and `main()` shifts back with `FourthConverterIQ`).
- **Frequency validation.** Reject `freq` outside `[MinimumIQCenterFrequency, MaximumIQCenterFrequency]` from CLIENT_SYNC, and outside `[MinimumFrequency, MaximumFrequency]` from DEVICE_INFO when those are nonzero. The error message states both limits. The check runs before any setting is sent. The handshake window describes the server before this client's settings; with `CanControl` 0, `settle()` checks again at the first IQ message against the window of the chosen decimation (section 3.4). On server D the handshake window was the widest one (section 11), so the first check does not reject a frequency that the second accepts.
- **`CanControl` true.** The client may set gain and, through `IQ_FREQUENCY`, move the hardware. Whether `IQ_FREQUENCY` also moves the hardware center is server behavior, to be tested with a real server (section 8.3). **Seen 2026-12-09 (server D, HF+):** it does; the device center becomes `freq` exactly.
- **`CanControl` false.** `freq` is still sent, inside the window. `gain=` is not sent; print `WARNING: server does not allow gain control; gain ignored` once. A frequency outside the window is a hard error with the allowed range.
- **`MinimumIQDecimation` and the target rate.** The decimation `n` must satisfy `n >= MinimumIQDecimation`. An explicit `srate` or `decimation` that violates it is an error that prints the minimum allowed stage and the resulting maximum rate. A low IQ rate is not an error. Without `srate=` or `decimation=`, the automatic choice never picks a rate below the target when a stage at or above it exists, and when the server's limits leave no such stage it uses the highest allowed rate with a warning. An explicit `srate=` or `decimation=` has priority over the automatic choice: it is accepted when it is a valid stage, also below the target, with a warning. In both cases `IfResampler` upsamples (section 5.5).
- **`ForcedIQFormat`.** If nonzero it overrides `format` (warning printed when an explicit `format=` differs). The IQ_FORMAT setting is then sent with the forced value. See section 2.5.
- **DC spike warning.** The server-side DDC of a zero-IF device leaves the hardware DC spike at `DeviceCenterFrequency - IQCenterFrequency` from baseband. When `abs(DeviceCenterFrequency - IQCenterFrequency)` is below 5 kHz print a warning that the spike falls inside the audio passband. Fine tuning is not available in `main()` (see the comment at the `FourthConverterIQ` step). Since `ab86d0b` the warning is printed only for RTL-SDR servers and unknown device types: Airspy R2 and Mini sample a real IF, and the HF+ uses a low IF at 650000 Hz and below, while at higher rates libairspyhf removes the DC offset and shifts the IF by 5 kHz. Changed later on 2026-12-09 (the Fs/4 shift, user's memo and decisions): RTL-SDR servers, and HF+ servers (and unknown device types) at 768000 Hz and higher, are zero IF, and the client applies the existing Fs/4 shift to them; Airspy R2 and Mini servers stay low IF. The warning now applies to zero-IF servers and compares the device center with the station frequency (the IQ center plus the shift). Since `ef9f311` (2026-12-11) the warning says that the spike "may fall inside the audio passband", because an RTL-SDR server removed the DC before streaming (section 11, entry of 2026-12-11). See "Future items" in section 10 and section 11.

## 5. Sample rate integration

### 5.1 How the other sources reach 384 kHz or 48 kHz (main.cpp)

1. `main()` reads `ifrate = get_sample_rate()` **after** `configure()` and **before** `start()`. This ordering forces the SpyServer rate to be known inside `configure()`, hence the connect and handshake there.
2. `main()` sets `enable_fs_fourth_downconverter = !is_low_if()`. Airspy HF+ and RTL-SDR (zero-IF) give true; their hardware is tuned to `f - Fs/4` and `FourthConverterIQ(false)` (in `main()`, include/FourthConverterIQ.h) shifts the stream by +Fs/4 at the source rate. This step does not change the rate. The Airspy R2/Mini source reports low-IF (no shift).
3. `main()` selects the decimation ratio by modulation: `FM` uses `FmDecoder::sample_rate_if` = 384000 (include/FmDecode.h); `NBFM` uses `NbfmDecoder::internal_rate_pcm` = 48000 (include/NbfmDecode.h); `AM`, `DSB`, `USB`, `LSB`, `CW`, `WSPR` use `AmDecoder::internal_rate_pcm` = 48000 (include/AmDecode.h).
4. `main()` sets `demodulator_rate = ifrate / if_decimation_ratio`, which equals the target.
5. `main()` builds `IfResampler(ifrate, demodulator_rate)` and sets `enable_downsampling = (ifrate != demodulator_rate)`. This is an exact floating-point comparison; at an exact 384000 or 48000 the resampler is bypassed (in the decode loop of `main()`).
6. `main()` applies `if_resampler.process()` to every block. The `-r` ppm adjustment (`main()`) changes `ifrate` only.

The Airspy R2 at 10 MHz and the RTL-SDR at 1.152 MHz already go through this path with non-integer ratios (10 000 000 / 384 000 = 26.04), so r8brain accepts arbitrary rational ratios.

### 5.2 How `SpyServerSource` plugs in

- It reports `get_sample_rate() = MaximumSampleRate >> decimation` (exact integer).
- It reports `is_low_if() = true`, so no `FourthConverterIQ` runs. The IQ stream is already centered.
- Every block goes through the same `IfResampler` and decoders. There is no resampler in the source and none is added to `main.cpp`.
- A rate below the target is upsampled by the same `IfResampler` object (r8brain accepts any ratio); no other path exists for it.
- `ifrate` equals the target exactly for the HF+ at a base rate of 768000 Hz at decimation 1 (768000 >> 1 = 384000) and decimation 4 for 48 kHz, and at 384000 Hz at decimations 0 and 3; the resampler is bypassed there and the path costs nothing. Real HF+ servers also run at 1475000 Hz and 512000 Hz, where the resampler is always used (section 5.6).

### 5.3 Assumptions in main.cpp and IfResampler about the rate ratio

| Assumption | Location | Effect on SpyServerSource |
| --- | --- | --- |
| Rate must be positive | `main()`, check of `ifrate` | always true |
| Upsampling ratio `demodulator_rate / ifrate` must not exceed 64 | `main()`, `max_if_upsampling_ratio = 64` | Hard limit; stays as is. Reached only when `ifrate` is below 6000 Hz (FM) or 750 Hz (48 kHz modes); see section 5.5 |
| No integer-ratio requirement | `IfResampler` is r8brain `CDSPResampler` (the `IfResampler` constructor) | any `MaximumSampleRate >> n` works |
| Input block size at most `IfResampler::max_input_length` = 65536 | `IfResampler::max_input_length` in include/IfResampler.h, assert in `IfResampler::process` | `blklen` is clamped to 65536 |
| Equal-rate bypass uses `!=` on doubles | `main()`, `enable_downsampling` | exact for integer rates |
| Block length is constant (period taken from the first block) | `main()`, block period from the first block | reblocking in the source |
| r8brain transition band is 10 percent of the output Nyquist, 140 dB | `IfResampler::req_trans_band` and `req_atten` in include/IfResampler.h | none |
| Downsampling ratio is not limited | no check in main.cpp | large ratios cost CPU (R2 at 10 MHz to 48 kHz is 208:1); the default decimation selection keeps the ratio below 2 |

### 5.4 Target rate interface (`Source::set_target_rate`)

`Source` does not know the modulation, and `main.cpp` selects the target only after `configure()` (the selection of `if_decimation_ratio` in `main()`). The source needs the target to choose the default decimation. Proposal: `main()` computes the demodulator target rate once, before `configure()`, and hands it to the source.

**Declarations to add to `include/Source.h`** (public, after `get_configured_frequency()` at :51; the member goes in the protected section after `m_confFreq`, :115):

```cpp
  /// Set the IF sample rate in Hz to which main() resamples the IQ stream,
  /// that is, the demodulator input rate (384000 for FM, 48000 for the other
  /// modulation types). Call it once, before configure(). A source may use it
  /// to choose a default sample rate; a source that does not need it ignores
  /// it, and its behavior is unchanged.
  void set_target_rate(double hz) { m_target_rate = hz; }

  /// Return the target IF rate in Hz given to set_target_rate(), or 0.0 if
  /// it was never set. 0.0 means that the caller expresses no preference.
  double get_target_rate() const { return m_target_rate; }

protected:
  double m_target_rate = 0.0;
```

Choices:

- **Type `double`.** The decoder constants are `static constexpr double` (`FmDecoder::sample_rate_if`, `NbfmDecoder::internal_rate_pcm`, `AmDecoder::internal_rate_pcm`) and `ifrate`, `demodulator_rate` are `double` (in `main()`). A `double` needs no conversion and no narrowing; 384000 and 48000 are exact. `get_sample_rate()` stays `uint32_t` because it reports a device rate, a different quantity.
- **Non-virtual setter and getter.** The setter only stores a value, and a source reads it later in `configure()`. A virtual hook would allow reaction at set time, which no source needs, and would force a decision on every subclass.
- **Default 0.0 means "no preference".** `SpyServerSource` treats 0.0 as 384000 so that a caller that never sets it still gets a usable FM default.
- No setter validation; values are the decoder constants.

**`main.cpp` change.** `modtype` is parsed in the option loop of `main()`, well before `configure()`. Before (the constants at :899-901 and the switch at :937-952, abbreviated):

```cpp
  // after configure() and get_sample_rate():
  const double fm_target_rate = FmDecoder::sample_rate_if;
  const double am_target_rate = AmDecoder::internal_rate_pcm;
  const double nbfm_target_rate = NbfmDecoder::internal_rate_pcm;
  ...
  switch (modtype) {
  case ModType::FM:   if_decimation_ratio = ifrate / fm_target_rate;   break;
  case ModType::NBFM: if_decimation_ratio = ifrate / nbfm_target_rate; break;
  case ModType::AM: case ModType::DSB: case ModType::USB:
  case ModType::LSB: case ModType::CW:  case ModType::WSPR:
                      if_decimation_ratio = ifrate / am_target_rate;   break;
  }
```

After:

```cpp
  // File scope, near the other static helpers (exhaustive switch, no default,
  // so a new ModType triggers a compiler warning):
  static double demodulator_target_rate(ModType modtype) {
    switch (modtype) {
    case ModType::FM:   return FmDecoder::sample_rate_if;
    case ModType::NBFM: return NbfmDecoder::internal_rate_pcm;
    case ModType::AM: case ModType::DSB: case ModType::USB:
    case ModType::LSB: case ModType::CW:  case ModType::WSPR:
                        return AmDecoder::internal_rate_pcm;
    }
    return 0.0; // unreachable
  }

  // In main(), before configure() (`main()`):
  const double target_rate = demodulator_target_rate(modtype);
  up_srcsdr->set_target_rate(target_rate);
  if (!up_srcsdr->configure(config_str)) { ... }

  // Replaces the three constants and the switch at :899-901 and :937-952:
  if_decimation_ratio = ifrate / target_rate;
```

The remaining code (`demodulator_rate = ifrate / if_decimation_ratio` at :962, the 64x check at :970, `IfResampler` at :1016) is unchanged and uses the same value, so the constants appear once. Check before committing that nothing else uses the removed `*_target_rate` locals (a grep shows uses only at :899-901 and :940-951).

**Existing sources.** `RtlSdrSource`, `AirspySource`, `AirspyHFSource` and `FileSource` neither call `get_target_rate()` nor override anything, so they compile unchanged and behave identically. The commit is verified by running a `filesource` decode in each modulation mode before and after and comparing the printed `IF sample rate`, `IF decimation` and `Demodulator rate` lines and the audio output.

**Alternatives considered.**

| Alternative | Problem |
| --- | --- |
| Pass the target as an argument: `configure(const std::string &, double target)` | Changes the pure virtual `configure()` and every existing source and its private overloads (AirspyHFSource has a second private `configure`); all of them would ignore the argument. Larger diff with no benefit for them |
| A `mode=fm\|nbfm\|am` key in the `-c` string | The user must repeat the modulation already given with `-m`; the two can disagree; each source would have to parse it |
| **Proposal: `set_target_rate()` on `Source`** | Two small additive members; one call site in `main.cpp`; `-m` stays the single source of truth; existing sources untouched |

### 5.5 Decimation choice and low rates

There is no refusal because of a low rate. `IfResampler` upsamples any rate up to the 64x limit.

Selection algorithm in `choose_decimation()`:

```
target = get_target_rate()       (0.0 -> 384000)
lo = MinimumIQDecimation
hi = DecimationStageCount - 1    (inclusive or exclusive bound to verify, section 2.7 item 4)
if lo > hi: error ("server reports inconsistent decimation limits")
above = { n in [lo, hi] : (MaximumSampleRate >> n) >= target }

automatic (neither srate= nor decimation= given):
    exact = { n in above : MaximumSampleRate divisible by 2^n }   // since 2026-12-12
    if exact is not empty: n = max(exact)       // largest exact stage with rate >= target
    elif above is not empty: n = max(above)     // largest stage with rate >= target
    else:                  n = lo               // highest allowed rate; warn (below)

explicit (decimation=n, or srate= converted to n); takes priority over automatic:
    n must be in [lo, hi] and srate must equal MaximumSampleRate >> n;
        else error listing the valid rates (below)
    if rate(n) < target: warn (below)           // accepted, not an error
```

Rules, summarized:

1. Default (no `srate=` or `decimation=`): the automatic choice. It never picks a rate below the target when a stage at or above it exists. Since 2026-12-12 (user's decision) it prefers a stage whose rate is an integer: `MaximumSampleRate >> n` truncates, so a stage with a fractional rate would be resampled with a rate a few ppm off (section 5.6, the 1475 kHz HF+ row). Only when no exact stage reaches the target does it take a fractional one. When the preference skips a fractional stage, the startup lines say so, for example `SpyServer: decimation 4 (92187.5 Hz) skipped, its rate is not an integer; decimation=4 selects it`.
2. If the server's limits (`MinimumIQDecimation`, `DecimationStageCount`) leave no stage at or above the target, the highest allowed rate (stage `lo`) is used and `configure()` prints: `WARNING: IQ rate {rate} Hz is below the {target} Hz demodulator rate; the IQ bandwidth is narrower than the demodulator expects and IfResampler will upsample`. An example is the Airspy Mini stage 4 (375 kHz) in FM mode when the server's `MinimumIQDecimation` leaves nothing higher; 375 to 384 kHz is a ratio of 1.024.
3. An explicit `srate=` or `decimation=` takes priority over the automatic choice. It is always accepted when it is a valid stage: `n` within `[MinimumIQDecimation, DecimationStageCount - 1]`, and `srate` equal to `MaximumSampleRate >> n`. If its rate is below the target, the same warning as in rule 2 is printed and the program continues. This is the override; there is no separate `force` key.
4. An invalid explicit value is a `configure()` error. The message lists the valid stages and rates, for example `SpyServer: srate=500000 is not valid; valid rates (Hz): 768000, 384000, 192000` (the list respects `MinimumIQDecimation`). `srate=list` prints the same list.
5. An explicit rate above the target is accepted without a warning; it costs only CPU in the resampler.

**64x limit.** `main()` exits with `ERROR: IF sample rate ... is too low for demodulator rate ...` when `demodulator_rate / ifrate > 64`. That is `ifrate` below 6000 Hz for FM or below 750 Hz for the 48 kHz modes, which no listed server device reaches unless the user gives an explicit tiny `srate=`. The check runs after `configure()` and before `start()`: the source has connected and sent its settings but not `STREAMING_ENABLED`. `main()` calls `exit(1)` and the operating system closes the socket, so the server sees an ordinary disconnect. The source does not duplicate the check.

**Quality cost of upsampling for FM.** Upsampling adds no information; the IQ passband stays at plus or minus half the delivered rate. At 192 kHz complex the passband is +-96 kHz. Stereo plus RDS needs about +-130 kHz by Carson's rule (2 x (75 kHz deviation + 57 kHz subcarrier) = 264 kHz), so the outer edges of the signal are cut. Mono reception stays close to normal (2 x (75 + 15) = 180 kHz, +-90 kHz); stereo separation, RDS and strong-signal peaks degrade. The program still runs. For the 48 kHz modes the same applies to wide signals: an IQ rate of 24 kHz would cut an AM signal of +-9 kHz less than it cuts NBFM +-20 kHz.

### 5.6 Decimation stages per server device type

The first version of this table used **assumed** typical `MaximumSampleRate` values: Airspy R2 10 000 000; Airspy Mini 6 000 000; Airspy HF+ 768 000; RTL-SDR depends on the server configuration (2 560 000 and 3 200 000 shown). Real servers reported (section 11): R2 10 000 000 and Mini 6 000 000, as assumed; RTL-SDR 1 536 000 (the server's `device_sample_rate`); HF+ 1 475 000 (servers B, C and D), 768 000 and 384 000 (server D) and 512 000 (server C). The base rate of an HF+ server is the device rate set in the server's configuration, so the table has one row for each HF+ rate seen (revised 2026-12-12). Stage `n` gives `MaximumSampleRate >> n`, truncated to an integer. "FM" columns mean rate at or above 384 kHz; "48k" columns mean at or above 48 kHz. The default is the largest stage in the range whose rate is an integer (since 2026-12-12; section 5.5, rule 1). All stages are further limited by `MinimumIQDecimation` and `DecimationStageCount`. The defaults are for `ifshift=auto`, which leaves HF+ servers without the Fs/4 shift at every rate (`e9e2178`); with `ifshift=on` the targets double (see below the table).

| Device (max rate) | Rates by stage n | FM stages (>= 384 kHz) | FM default | 48k stages (>= 48 kHz) | 48k default |
| --- | --- | --- | --- | --- | --- |
| Airspy R2 (10 MHz) | 0: 10 000 000; 1: 5 000 000; 2: 2 500 000; 3: 1 250 000; 4: 625 000; 5: 312 500; 6: 156 250; 7: 78 125; 8: 39 062 | 0-4 | 4 (625 000) | 0-7 | 7 (78 125) |
| Airspy Mini (6 MHz) | 0: 6 000 000; 1: 3 000 000; 2: 1 500 000; 3: 750 000; 4: 375 000; 5: 187 500; 6: 93 750; 7: 46 875 | 0-3 | 3 (750 000) | 0-6 | 6 (93 750) |
| Airspy HF+ (1475 kHz) | 0: 1 475 000; 1: 737 500; 2: 368 750; 3: 184 375; 4: 92 187; 5: 46 093; 6: 23 046; 7: 11 523; 8: 5 761 | 0-1 | 1 (737 500) | 0-4 | 3 (184 375; stage 4 is fractional) |
| Airspy HF+ (768 kHz) | 0: 768 000; 1: 384 000; 2: 192 000; 3: 96 000; 4: 48 000; 5: 24 000 | 0-1 | 1 (384 000, bypasses resampler) | 0-4 | 4 (48 000, bypasses resampler) |
| Airspy HF+ (512 kHz) | 0: 512 000; 1: 256 000; 2: 128 000; 3: 64 000; 4: 32 000 | 0 | 0 (512 000) | 0-3 | 3 (64 000) |
| Airspy HF+ (384 kHz) | 0: 384 000; 1: 192 000; 2: 96 000; 3: 48 000; 4: 24 000; 5: 12 000; 6: 6 000 | 0 | 0 (384 000, bypasses resampler) | 0-3 | 3 (48 000, bypasses resampler) |
| RTL-SDR (2.56 MHz) | 0: 2 560 000; 1: 1 280 000; 2: 640 000; 3: 320 000; 4: 160 000; 5: 80 000; 6: 40 000 | 0-2 | 2 (640 000) | 0-5 | 5 (80 000) |
| RTL-SDR (3.2 MHz) | 0: 3 200 000; 1: 1 600 000; 2: 800 000; 3: 400 000; 4: 200 000; 5: 100 000; 6: 50 000; 7: 25 000 | 0-3 | 3 (400 000) | 0-6 | 6 (50 000) |

Checked on 2026-12-11 for the Airspy Mini (server D): `MaximumSampleRate` 6000000 and 11 stages, 0 to 10 (8: 23437; 9: 11718; 10: 5859 Hz); FM chose stage 3 (750000 Hz) as shown.

Notes on the HF+ rows (2026-12-12):

- 1475 kHz: seen on servers B, C and D (`DecimationStageCount` 9 on server D; the client accepts 0 to 8). FM chose 737 500 Hz on servers B, C and D, and AM, NBFM, USB and LSB chose 92 187 Hz on server C, both resampled (ratios 1.92057292 and 1.9205625). The server's rates from stage 4 on are not integers: 92 187.5 Hz at stage 4, 46 093.75 at stage 5, 23 046.875 at stage 6, 11 523.4375 at stage 7 and 5 761.71875 at stage 8. The client uses the truncated value (`MaximumSampleRate >> n`, an integer through `Source::get_sample_rate()`), which is below the real rate by 5.4 ppm at stage 4, 16 ppm at stage 5, 38 ppm at stages 6 and 7, and 125 ppm at stage 8. The IfResampler then works with that value, so the IF and audio frequencies are scaled down by the same amount and the audio runs that much longer than real time (at stage 4: a 1000 Hz tone 0.0054 Hz low, 19 ms per hour). Since 2026-12-12 the automatic choice avoids these stages when an exact one reaches the target: AM-type modes get stage 3 (184 375 Hz, exact, ratio 3.84114583), at twice the network rate of stage 4 (5.9 instead of 2.95 Mb/s with int16). An explicit `decimation=4` or `srate=92187` still selects stage 4 with the truncated rate. Other base rates in the table are exact at their defaults; fractional stages appear only above stage 7 on the R2 (39 062.5 Hz at stage 8) and the Mini (23 437.5 Hz at stage 8), by explicit choice.
- 768 kHz: seen on server D (2026-12-09 and 2026-12-10). The stage count was not recorded; the row stops at stage 5. Those runs predate `e9e2178`, so they used the shift (or `ifshift=off`, which gives the defaults in the table: FM 384 000 Hz, AM 48 000 Hz).
- 512 kHz: seen on server C (2026-12-09, FM, int16: stage 0) and on server D (2026-12-12: `DecimationStageCount` 7, the client accepts 0 to 6, 512 000 down to 8 000 Hz; FM stage 0 and AM stage 3 as shown; section 11).
- 384 kHz: seen on server D (`DecimationStageCount` 7; the client accepts 0 to 6). FM chose stage 0 and AM stage 3, both without the resampler.
- With `ifshift=on` the automatic choice needs twice the target rate. FM: stage 0 at 1475 kHz (1 475 000 Hz) and at 768 kHz (768 000 Hz); at 512 kHz and 384 kHz no stage reaches 768 000 Hz, and `configure()` fails with "ifshift=on needs an IQ rate of at least 768000 Hz". 48k modes (96 000 Hz needed): stage 3 at 1475 kHz (184 375 Hz) and at 768 kHz (96 000 Hz), stage 2 at 512 kHz (128 000 Hz) and at 384 kHz (96 000 Hz). These follow from `choose_decimation()`. On server D (section 11, 2026-12-09 and 2026-12-10) the 768 kHz cases and the 384 kHz cases were run (FM error and AM at 96 000 Hz as stated); the 1475 kHz and 512 kHz cases were run on server D on 2026-12-12 (section 11) and gave the stages and the error stated.

Fallback when the server's `MinimumIQDecimation` (m) leaves no stage at or above the target. The source uses stage `m`, prints the warning of section 5.5, and `IfResampler` upsamples. Examples in FM mode (target 384 kHz):

| Device | m | IQ rate used | Upsampling ratio to 384 kHz | IQ passband |
| --- | --- | --- | --- | --- |
| Airspy HF+ (768 kHz) | 2 | 192 000 | 2.0 | +-96 kHz |
| Airspy HF+ (768 kHz) | 3 | 96 000 | 4.0 | +-48 kHz |
| Airspy HF+ (1475 kHz) | 2 | 368 750 | 1.041 | +-184 kHz |
| Airspy HF+ (1475 kHz) | 3 | 184 375 | 2.083 | +-92 kHz |
| Airspy Mini | 4 | 375 000 | 1.024 | +-187 kHz |
| Airspy Mini | 5 | 187 500 | 2.048 | +-94 kHz |
| Airspy R2 | 6 | 156 250 | 2.458 | +-78 kHz |
| RTL-SDR (2.56 MHz) | 4 | 160 000 | 2.4 | +-80 kHz |

Observations:

- Airspy Mini, FM, no server limit: the default is stage 3 (750 kHz), because stage 3 is at or above the target. An explicit `decimation=4` (375 kHz) is accepted with the warning; it halves the network rate for a ratio of only 1.024.
- Airspy Mini with `MinimumIQDecimation >= 4`: 375 kHz (stage 4) is used with a warning; this is the case the user's answer 4 resolves.
- HF+ with `MinimumIQDecimation = 2` in FM mode: at a base rate of 768 kHz, 192 kHz is used with a warning; mono works, stereo and RDS are degraded (section 5.5). At 1475 kHz the same limit gives 368 750 Hz, a ratio of only 1.041.
- For the 48 kHz modes, a server limit rarely matters, because rates at or above 48 kHz exist on every device in the table. A default at 48 kHz exactly (HF+ at a base rate of 768 kHz or 384 kHz) sits close to the server filter's Nyquist edge; at 1475 kHz the default is 184 375 Hz (92 187 Hz before 2026-12-12) and at 512 kHz 64 000 Hz, which leave more margin. AM and NBFM use a bandwidth of at most about +-20 kHz (README filter list), which is inside 24 kHz but close for NBFM `wide`. If this matters in testing, use `srate=96000` (HF+ stage 3 at 768 kHz, stage 2 at 384 kHz); this is above the target and prints no warning.

### 5.7 Frequency stability, block rate, and CPU

- Block period for a 384 kHz stream with 2048-sample blocks is 5.3 ms; at the R2 default of 625 kHz the derived block is 4096 samples (6.6 ms).
- The `if_blocksize` switch in `main()` has no `DevType::SpyServer` case in its `if_blocksize` switch; without one `if_blocksize` is uninitialized. Add `case DevType::SpyServer: if_blocksize = 2048;`. It only sets the status line refresh interval (`stat_rate`). With a different derived `blklen` the refresh interval differs somewhat from the other sources; this is cosmetic.

## 6. Buffering and real-time behavior

- The server has no flow control. If the client reads too slowly, the TCP window closes, and the server discards data (the sequence number gap). The receive thread must never block on anything but the socket.
- The only push path is `DataBuffer::push()` (include/DataBuffer.h). It takes a short lock, never waits, and drops the oldest blocks beyond 1024 blocks (about 8 MB at 2048 samples, 64 MB at 16384) or beyond 128 MiB of queued samples (`DataBuffer::max_queue_bytes`; 256 blocks of 65536 complex samples, so that a large `blklen` or a server that sends large messages cannot grow the queue to gigabytes). The receive thread therefore stays fast; overflow shows in the existing "DataBuffer: queue overflow" message and the drop summary. That message is printed at most once per second, with the number of suppressed messages in the next one, and `print_line()` of `SpyServerSource` allows at most 5 lines per second, so that a hostile server cannot flood stderr.
- Conversion cost: about 1 to 2 ns per component; at 625 kHz it is under 1 percent of a core.
- Memory: one reused `m_body` buffer (up to 1 MiB), one `m_pending` vector, and the 64 KiB read-ahead. No per-message allocation except the pushed block, which is moved out.
- Push size: `m_block_length` samples (section 3.4). Pushing per message instead would give variable-size blocks, which `main()` (block period from the first block) does not expect.
- Latency: network latency, plus server-side buffering (unknown), plus the kernel buffer (about 250 ms worst case when the reader stalls), plus up to one block (5 to 10 ms), plus the resampler's 0.7 ms group delay (comment at `IfResampler::req_trans_band`). In steady state the kernel buffer stays near empty and latency is network RTT plus a few blocks. Report this in README as "network dependent".
- Receive thread priority: no special handling beyond `--realtime` (macOS) through `ProducerPolicy`; it is a plain blocking thread.
- Drop accounting: `m_dropped_samples` receives the estimate from sequence gaps. Lost samples inside the server are not visible to the client beyond gaps.

## 7. Changes needed outside the new files

New files (design only; not created now): `include/SpyServerProtocol.h`, `include/TcpClient.h`, `sfmbase/TcpClient.cpp`, `include/SpyServerSource.h`, `sfmbase/SpyServerSource.cpp`.

| File | Change |
| --- | --- |
| `include/SoftFM.h`, `enum class DevType` | Add `SpyServer` to `enum class DevType`. |
| `include/Source.h` | Add `set_target_rate(double)`, `get_target_rate()` and `m_target_rate` (section 5.4). No other change; `is_low_if()`, `error()` and `dropped_samples()` already suffice. |
| `main.cpp` includes (about :41-55) | `#include "SpyServerSource.h"`. |
| `main.cpp` usage text (:84-90, after the Airspy HF section :199-209) | Add `- spyserver: Airspy SpyServer (IQ over TCP)` to the `-t` list and a "Configuration options for SpyServer" block. |
| `main()`: `get_device()` | Add `DevType::SpyServer` cases in both switches (names; construction). |
| `main()`: the `-t` option parsing | Parse `-t spyserver`; update the error text listing the types. |
| `main.cpp` :876 and :899-901, :937-952 | Add `demodulator_target_rate(ModType)`; call it once before `configure()` and call `set_target_rate()`; replace the three `*_target_rate` constants and the `switch` with `if_decimation_ratio = ifrate / target_rate`. Own commit (section 9, step 1); behavior of the existing sources does not change. |
| `main()`: the `if_blocksize` switch | Add the `if_blocksize` case (section 5.7). |
| `main.cpp` after `stop()` (about :1443) | Print the source error if `!(*up_srcsdr)` (section 3.7). |
| `CMakeLists.txt:237-258, 260-290` | Add `sfmbase/SpyServerSource.cpp`, `sfmbase/TcpClient.cpp` to `sfmbase_SOURCES`; the four headers to `sfmbase_HEADERS`. No new link libraries (BSD sockets are in libc on macOS and Linux). Run `cmake-format -i CMakeLists.txt`. |
| `README.md` (:23, :140, after :222) | Add SpyServer to the supported frontends and to the `-t` description; add a "SpyServer configuration options" section with the keys of section 4; note that there is no authentication or encryption, and that the IQ stream is network-bandwidth dependent. |
| `CHANGES.md` | Add the feature, the `CanControl`/`MinimumIQDecimation` limits, and the "no reconnect" known limitation. |
| `.claude/skills/architecture/SKILL.md` | Add `SpyServerSource` to the source list in the signal flow, and `is_low_if()` note. |

Run clang-format on all new and changed C++ files (CONTRIBUTING.md: `clang-format -i main.cpp include/*.h sfmbase/*.cpp`). CLAUDE.md constraint: do not touch `OPTIMIZATION_FLAGS` (no `-ffast-math`).

## 8. Test plan

The repository has no automated tests (CLAUDE.md "Testing"); verification is by running the binary. This plan keeps that convention and adds a fake server kept outside the build.

### 8.1 Fake SpyServer (Python, scratch directory, not committed)

Decided (2026-12-08): the fake server stays out of the repository. It lives in a scratch directory on the developer's machine, is not added to git, and is not mentioned in README.md. The test procedure is recorded only in this memo.

A single-file script, `fake_spyserver.py`, using only `socket`, `struct`, `threading`, `time`, and `wave` or `numpy` (via the python-expert and numpy-expert agents, per the memory notes). Behavior:

1. Listen on a loopback port (default 5555, configurable); accept one client at a time, or several for the multiple-client test.
2. Read the 8-byte command header and body; require HELLO first and print the protocol version and client name.
3. Send DEVICE_INFO (48 bytes) and CLIENT_SYNC (36 bytes) with command-line selectable values: device type, `MaximumSampleRate`, `DecimationStageCount`, `MinimumIQDecimation`, `ForcedIQFormat`, `CanControl`, window limits.
4. Record SET_SETTING values and print them. Optionally echo a CLIENT_SYNC after each frequency change.
5. After `STREAMING_ENABLED=1`, send IQ messages with a 20-byte header, correct sequence numbers, chosen format, and a chosen message size, paced in real time at `MaximumSampleRate >> decimation` (using a monotonic clock).
6. IQ source: a synthetic FM signal (carrier plus a tone, stereo pilot optional), or a replay of a file from `test-files/` (for example `test-files/interfm-20260724102822z-iq.wav`) resampled to the requested rate, so the audio can be compared against `-t filesource` decoding of the same file.
7. Fault injection flags: `--chunk N` (split every send into N-byte pieces), `--coalesce` (concatenate several messages per `send`), `--drop-every K` (skip sequence numbers), `--close-after S` (close the socket), `--stall S` (stop sending without closing), `--send-sync-at S` (CLIENT_SYNC mid-stream with a moved center frequency), `--bad-version`, `--oversize-body`.

### 8.2 Test cases without hardware

| Case | Expected result |
| --- | --- |
| Normal FM run, HF+ profile, int16, decimation default | Stream starts; `IF sample rate: 384000`; resampler bypassed; audio decodes; `stat_rate` printed |
| Same with R2 profile (10 MHz) | default stage 4, rate 625 000; audio identical in character |
| Each of `format=uint8`, `int16`, `int24`, `float` | The fake's log shows the matching `IQ_FORMAT` value (1, 2, 3, 4); same audio level within quantization error; scale check with a full-scale test tone |
| `format=auto` with the HF+ profile, then the R2 profile | `IQ_FORMAT` = 2 (int16) since `a40579f`; 4 (float) before |
| `format=auto` with the RTL-SDR profile | `IQ_FORMAT` = 1 (uint8) |
| `ForcedIQFormat=2` with `format=auto`; with `format=float` | int16 used; with the explicit float, a warning that the server forces int16 |
| `ForcedIQFormat=5` (DINT4) | Error: not an IQ format |
| Fake sends int16 messages although float was requested | One notice; audio decodes by message type |
| Explicit `format=float` or `format=int24`, fake sends no IQ data | Idle timeout error with the hint `format=int16` or `format=uint8` |
| `format=auto` (the default) or explicit `int16` or `uint8`, fake sends no IQ data | Idle timeout error without a hint (changed by `a40579f`; before it, `auto` gave the hint `format=int24`, `int16`, `uint8`) |
| Partial messages (`--chunk 1`, `--chunk 7`) | No error, identical audio; checks `read_exact` |
| Coalesced messages (`--coalesce`) | No error, identical audio |
| Sequence gaps (`--drop-every 100`) | One notice per episode; exit summary shows a nonzero dropped count |
| Server closes (`--close-after 3`) | Main loop ends; `ERROR: source: ...` printed; no hang; exit within 1 s |
| Server stalls (`--stall 20`) | Idle timeout error after 5 s |
| `CanControl=0` with `gain=3` | Warning, gain not sent (confirmed from the fake's log) |
| `CanControl=0`, `freq` outside the window | Error with the allowed range; no SET_SETTING sent |
| `MinimumIQDecimation=3` with HF+ profile in FM mode | No error; warning that 96 000 Hz is below 384 000 Hz; `IF sample rate: 96000`, decimation ratio 0.25, `IfResampler` upsamples; mono audio plays, stereo is degraded |
| Same profile in `-m am` | Rate 48 000 Hz (stage 4, the largest allowed stage >= 48 kHz), no warning (corrected during step 4; this row said 96 000 Hz, stage 3, which contradicts sections 5.5 and 5.6) |
| Automatic choice, Mini profile, FM, no limit | Stage 3, 750 000 Hz, no warning (a stage at or above the target exists) |
| Automatic choice, Mini profile with `MinimumIQDecimation=4`, FM | Stage 4, 375 000 Hz, with the warning (no reachable target) |
| Automatic choice, R2 profile, `-m am`, no limit | Stage 7, 78 125 Hz, no warning |
| Explicit `decimation=4`, Mini profile, FM, no limit | Accepted (explicit has priority); 375 000 Hz with the warning |
| Explicit `srate=96000`, HF+ profile, FM | Accepted; 96 000 Hz with the warning; upsampled; mono plays |
| Explicit `srate=768000`, HF+ profile, `-m am` | Accepted without a warning; resampled down to 48 kHz |
| Explicit `srate=500000`, HF+ profile | `configure()` error listing the valid rates |
| Explicit `decimation=2` with `MinimumIQDecimation=3` | `configure()` error listing the valid rates and the minimum stage |
| Explicit `decimation` above the last stage | `configure()` error |
| `srate=` and `decimation=` that disagree | `configure()` error |
| Profile whose only allowed rate is 5 kHz, FM | `main.cpp` exits at the 64x check before `start()`; the fake sees a disconnect with no `STREAMING_ENABLED` |
| `-m nbfm` and `-m am` with the default decimation | Rate is the largest stage >= 48 kHz; compare against a `filesource` run for the same audio |
| Mid-stream CLIENT_SYNC moving `IQCenterFrequency` inside the window | `IQ_FREQUENCY` re-sent; log shows it |
| Mid-stream CLIENT_SYNC moving the window away from `freq` | Warning, stream continues |
| `srate=list` | Lists allowed rates as the error text |
| `srate=500000` on the HF+ profile | Error (not a `768000 >> n` rate) |
| IPv6 loopback (`host=::1`, server bound to `::1`) and `host=localhost` | Connects |
| Connect to a closed port; connect to an unroutable address | Error within the timeout |
| SIGINT during streaming; SIGINT during the handshake | Clean exit; `stop()` joins within 1 s; no `SIGPIPE` death. During the handshake (and while waiting for a connection) the first signal ends `configure()` within about 100 ms with exit status 1 (since 2026-12-13; before, only a second signal ended it). Not covered: name resolution, and the writes of the settings |
| Oversize body, bad protocol version | Protocol error, clean exit |
| `-d list` with `-t spyserver` | One entry |
| `--realtime` on macOS | `wait_realtime_ready()` returns quickly, also when connect fails |

The HF+ profile in the cases above has a base rate of 768000 Hz, the rate assumed in section 5.6 before real servers were seen. Real HF+ servers reported 1475000, 768000, 512000 and 384000 Hz (section 5.6). The HF+ cases give the following at each base rate (revised 2026-12-12; `ifshift=auto`, so no Fs/4 shift since `e9e2178`; ratios are IQ rate to demodulator rate):

| Base rate | FM default | 48k default | `MinimumIQDecimation=3`, FM | `srate=96000`, FM | `srate=768000`, `-m am` | Seen on a real server |
| --- | --- | --- | --- | --- | --- | --- |
| 1475000 | 737500 (stage 1), resampled, ratio 1.92057292 | 184375 (stage 3, exact), resampled, ratio 3.84114583; before 2026-12-12 92187 (stage 4, truncated from 92187.5), ratio 1.9205625 | 184375 with the warning, upsampled | error (not a stage; 92187 or 184375 are) | error (not a stage; 737500 or 1475000 are) | FM on servers B, C and D; AM, NBFM, USB and LSB at 92187 on server C; AM at 184375 on server D (2026-12-12) |
| 768000 | 384000 (stage 1), resampler bypassed | 48000 (stage 4), resampler bypassed | 96000 with the warning, upsampled | accepted (stage 3) with the warning | accepted (stage 0), no warning | server D, before `e9e2178` (`ifshift=off` gave these defaults) |
| 512000 | 512000 (stage 0), resampled, ratio 1.33333333 | 64000 (stage 3), resampled, ratio 1.33333333 | 64000 with the warning, upsampled | error (not a stage) | error (above the base rate) | FM, int16, on server C; FM, AM and both `ifshift=on` cases on server D (2026-12-12) |
| 384000 | 384000 (stage 0), resampler bypassed | 48000 (stage 3), resampler bypassed | 48000 with the warning, upsampled | accepted (stage 2) with the warning | error (above the base rate) | FM and AM on server D |

The `srate=500000` cases stay errors at every base rate. The fake-server runs were not repeated with the other base rates.

Build with `-fsanitize=address,undefined` and `-fsanitize=thread` in a scratch build directory outside `build/` for the cases above.

### 8.3 Real-server tests

1. Airspy HF+ server: FM broadcast at the default stage (384 kHz, float); compare audio with a direct `-t airspyhf` run at the same frequency (level, stereo lock, ppm display). **Done 2026-12-09 (server D at 384000 Hz float against a local HF+, FM 82.5 MHz, section 11):** audio within 0.2 dB, stereo locked in both, ppm -0.61 against -0.34 (separate clocks).
2. Airspy R2/Mini server: FM at the default stage; check CPU and network rate (about 40 Mbit/s at 625 kHz with float, 20 Mbit/s with `format=int16`).
3. RTL-SDR server: FM and AM; check the real `MaximumSampleRate` and `DecimationStageCount`; check that `auto` selects uint8. **Done 2026-12-11 (server D as an RTL-SDR, section 11):** `MaximumSampleRate` 1536000 (the server's `device_sample_rate`), decimations 0 to 8 offered (`DecimationStageCount` 9, `MinimumIQDecimation` 0); the server forced uint8 (`force_8bit = 1`), so the automatic choice was not exercised; FM and AM decode.
4. Server with `allow_control` off: confirm `CanControl=0` handling; two simultaneous clients with different frequencies in the window. **Done 2026-12-09 for one client (server D, section 11)**; two clients done 2026-12-09 (server D, section 11): control goes to one client only, so the resend limit was not reached.
5. WiFi and a remote host: observe sequence gaps and the exit summary; repeat with `format=int16` and `uint8`.
6. Capture the first exchange with a packet capture to confirm body sizes 48 and 36, and the HELLO name termination. **Done 2026-12-09 (server D, through a `socat` relay):** DEVICE_INFO 48 bytes, CLIENT_SYNC 40 bytes, HELLO name without NUL accepted (section 11).
7. Measure the received sample rate against the expected rate (the 5 percent check) to confirm the decimation semantics, including whether `decimation = DecimationStageCount` is accepted. **Done 2026-12-09 for stages 0 to 8 (server D, section 11)**; `decimation = DecimationStageCount` is refused by the client; **the server accepts it (server D, 2026-12-09, raw probe, section 11)** and ignores a larger value.

**To test with a real server** (decided to defer to real hardware; these items have no answer in the protocol header):

- Retuning: when `CanControl` is true, does setting `IQ_FREQUENCY` also move the device center (`DeviceCenterFrequency` in the next CLIENT_SYNC)? The result decides whether the DC spike warning (section 4) needs a more active remedy. **Answered 2026-12-09 (server D):** yes, to `freq` exactly, without a CLIENT_SYNC (section 11); the startup DC spike check takes it into account since `ab86d0b`.
- Whether `decimation = DecimationStageCount` is valid (section 2.7, item 4). **Answered 2026-12-09 (server D):** yes; a larger value is ignored without notice.
- The `GAIN` value semantics and the `IQ_DIGITAL_GAIN` semantics (section 2.7, items 2 and 3). **Measured 2026-12-09 (server D).**
- The scale of int16, int24 and float samples, and whether all server versions accept float and int24 for each device type (items 9 and 10).
- Whether the server drops idle connections between `configure()` and `start()` (item 6). **Seen 2026-12-09 (server D):** not within 300 s; closed by 600 s (section 11). airspy-fmradion starts streaming milliseconds after `configure()`, so this does not affect it.
- Whether the HELLO name needs a NUL terminator (item 1). **Not needed (server D).**

## 9. Implementation plan (commit-sized steps)

Commit messages follow CONTRIBUTING.md ("Target: action", short first line). Each step builds without warnings under `-Wall -Wextra`. Run clang-format and cmake-format before each commit.

1. **`Source: add set_target_rate`**: `include/Source.h` (`set_target_rate`, `get_target_rate`, `m_target_rate`) and the `main.cpp` change of section 5.4 (`demodulator_target_rate()`, one call before `configure()`, removal of the three constants and the `switch`). This is its own commit, ahead of every SpyServer step, and does not change the behavior of any existing source. Check: `filesource` runs in `fm`, `nbfm` and `am` modes print the same `IF decimation` and `Demodulator rate` lines before and after. **Done: `4f49069`.** `fm`, `nbfm`, `am` and `usb` runs on `test-files/piano_iqtest.wav` gave the same rate lines and bit-identical audio.
2. **`TcpClient: add POSIX socket client`**: `include/TcpClient.h`, `sfmbase/TcpClient.cpp`, CMake entries. Check with a scratch driver against `nc -l` or a Python echo server, `localhost`, `::1`, a closed port, and the `shutdown()` unblock. **Done: `d7be01b`** (tested with in-process servers instead of `nc`; see section 3.2, "As implemented").
3. **`SpyServerProtocol: add constants and message codecs`**: `include/SpyServerProtocol.h` with enums, `encode_hello`, `encode_setting`, `parse_header`, `parse_device_info`, `parse_client_sync`, `load_le32`, IQ converters (`uint8`, `int16`, `int24`, `float` to `IQSample`). Checked by a scratch program with fixed byte arrays. **Done: `dab3455`.** 33 checks on fixed byte arrays pass under ASan and UBSan with clang and GCC 16, with no warnings from `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`.
   - **Names.** Everything is in `namespace spyserver` with short names: `Setting`, `MessageHeader`, `DeviceInfo`, `ClientSync`, `StreamFormat`, `MessageType`, `DeviceType`. The class sketch in section 3.3 uses global `SpyServer...` names; step 4 uses the namespace names instead.
   - **Helpers beyond the plan.** `encode_hello(std::string_view)`, `protocol_compatible()` (compares major and minor), `body_size_ok()` (1 MiB limit), `iq_sample_size()`, `iq_body_valid()` (whole number of samples), `iq_message_type(uint32_t format)` (0 for Invalid, DINT4 or out of range), `stream_format_name()`, `device_type_name()`. `convert_iq()` writes to a caller-provided `IQSample *`, ignores trailing bytes, and converts part of a body when given an offset pointer and a smaller size.
   - **Notes for step 4 (from the review).** Server values are untrusted. `maximum_sample_rate >> decimation` is undefined for a shift of 32 or more, so reject a `DecimationStageCount` of 32 or more and keep the decimation below it. Validate `ForcedIQFormat` with `iq_message_type(v) != 0`.
   - **Note for step 5 (from the review).** The float path passes NaN and Inf through unchanged. Consider one scan per block for non-finite values when the float format is in use, and fail or zero the block. Check `body_size_ok()` and `iq_body_valid()` before reading or converting a body.
4. **`SpyServerSource: connect and configure`** (includes adding `SpyServer` to `DevType` in SoftFM.h): class skeleton, configuration parsing, handshake, validation, format selection (section 2.5), automatic and explicit decimation selection with the low-rate warning (section 5.5), settings, `get_sample_rate`, `get_frequency`, `get_device_names`. `start()` returns an error stub. Check against the fake server for all handshake cases. **Done: `b6db60c`**, preceded by `51b35aa` (`TcpClient: add read_exact with a deadline`). Checked with a scratch harness and an in-process C++ fake server instead of the Python fake (76 checks under ASan and UBSan; section 8.2 rows that apply to `configure()`, plus a non-SpyServer peer, a slowly sent 1 MiB body, a missing CLIENT_SYNC, a 2 GHz maximum rate, and `dgain=`).
   - **Deviations from the plan.**
     - `SpyServer` is not added to `DevType` here. Adding it before main.cpp handles it would cause `-Wswitch` warnings, so it moves to step 6.
     - `get_frequency()` returns the frequency sent in `IQ_FREQUENCY`. `configure()` does not read after sending the settings; step 5's thread updates the value from CLIENT_SYNC.
     - The DC spike warning (section 4) moves to step 5, because it needs the CLIENT_SYNC sent after the retune.
     - `operator bool` is `m_error.empty()`; `m_failed` comes in step 5.
     - `dgain=` prints `WARNING: SpyServer: dgain= is not implemented; ignored`.
     - `DecimationStageCount` is an exclusive bound. A count of 0 or above 32, or a `MinimumIQDecimation` at or above the count, is an error. Stages whose rate is 0 Hz are dropped from the top. A `MaximumSampleRate` of 0 or above 1 GHz is an error.
     - The IQ window check is skipped when the CLIENT_SYNC maximum is 0; the device range check is skipped when the DEVICE_INFO maximum is 0. Each failing range has its own error text.
     - An explicit `blklen=` is clamped to [1024, 65536] with a warning and is not rounded.
     - A peer whose protocol ID has an implausible major version gets "did not answer as a SpyServer (protocol ID 0x...); check host= and port=".
     - The handshake deadline holds for a body sent slowly: `TcpClient::read_exact()` gained an overload with an overall deadline (`51b35aa`), because the idle timeout restarts on every byte.
   - **Known limitation (changed 2026-12-13).** At the time of this step, SIGINT during `configure()` did not interrupt it: the signal thread of `main()` only sets the stop flag. Since 2026-12-13, `main()` gives the stop flag to the source with `Source::set_cancel_flag()` before `configure()`, and `TcpClient::connect()` and the handshake reads check it every 100 ms, so the first signal ends them. Still uninterruptible: `getaddrinfo()`, and the writes of `HELLO` and the settings (each bounded by `timeout=`, and a write to an idle connection returns at once).
   - **Notes for step 5 (from the review).**
     - `m_sync` is read by `print_specific_parms()`. Once the thread updates it, guard it with `m_sync_mutex`, or keep the handshake copy unchanged and add a guarded live copy. The thread's change detection starts from the handshake values.
     - `stop()` is currently shutdown and close. Replace it with the section 3.6 order: return if there is no thread; set `m_stopping`; send `STREAMING_ENABLED=0` before `shutdown()`; `shutdown()`; join; close; move the thread error into `m_error`.
     - Members still to add: `m_thread`, `m_failed`, `m_stopping`, `m_thread_error`, `m_sync_mutex`, the expected sequence number, the statistics counters, `m_body`, `m_pending`.
5. **`SpyServerSource: stream IQ in a receive thread`**: `start()`, `run()`, conversion, reblocking, sequence gap accounting, `CLIENT_SYNC` handling, rate check, `stop()` teardown, `--realtime` hooks. **Done (`c285280`).**
   - **As implemented.**
     - `start()` checks that no thread runs and that `configure()` succeeded before it assigns `m_buf` and `m_stop_flag` (TSan found a race when the assignment came first and `start()` was called twice). It makes the producer policy (period = block length / rate), sends `STREAMING_ENABLED=1`, and starts `run()`.
     - `run()` reads with the `timeout=` value as the idle timeout and the main stop flag as the cancel flag. IQ messages go to `handle_iq()`, CLIENT_SYNC to `handle_client_sync()`; other types are ignored. Every exit path calls `push_end()`. A Cancelled result while stopping is a normal end; Closed, Timeout, Error and protocol errors go to `fail()` (mutex-protected, sets `m_failed`); `stop()` moves the text into `m_error`.
     - The timeout error adds "try format=int24, format=int16 or format=uint8" only when no IQ message arrived and the float format came from the automatic rule (section 2.5). Changed in `a40579f`: see the 2026-12-09 follow-up after step 7.
     - `handle_iq()`: `iq_body_valid()` check; sequence gaps modulo 2^32 (2^31 or more is a resync), one notice per episode, `m_dropped_samples += delta x samples in this message`; one notice when the message type differs from the requested format; rate check over 2 s from the first IQ message (warning above 5 percent); conversion straight into fixed-length blocks; float NaN and Inf replaced with 0, warned once and counted.
     - `handle_client_sync()`: stores `m_sync` under `m_sync_mutex` (also read by `print_specific_parms()`); prints a notice when a center or `CanControl` changes; updates `m_iq_frequency`; re-sends `IQ_FREQUENCY` once per change when the IQ center differs from the request and the request is inside the window, otherwise warns and keeps streaming.
     - DC spike warning (moved here from step 4): when a center changes and the device center is within 5 kHz of the IQ center, for HF+ and RTL-SDR only. Airspy One (R2, Mini) is skipped because it samples a real IF. This choice is mine, not the user's.
     - `stop()` follows section 3.6: `m_stopping`, producer check, best-effort `STREAMING_ENABLED=0` (100 ms), `shutdown()`, join, close, error hand-over. It prints one statistics line when there were gaps or replaced samples.
     - `--realtime`: `apply_self()`, `mark_ready()` and `tick()` at thread start, then `tick()` at most every 100 ms. `on_callback()` is not used.
   - **Tests.** Scratch harness with a C++ fake server that streams IQ and a consumer that pulls like main.cpp and checks every sample value: all formats, a type mismatch, 70000-sample messages, 7-byte pieces, coalesced messages, sequence gaps, server close, server stall (with and without the hint), mid-stream CLIENT_SYNC (center moved inside the window, then the window moved away), NaN, an oversize body, a partial sample, the stop flag during paced streaming, the rate check at full and half rate, `--realtime`, and lifecycle errors. All pass under ASan and UBSan (3 runs) and TSan (2 runs, no races). The step 4 harness still passes.
   - **Test note.** With every 10th of 100 messages dropped, only 9 gaps are visible: the last dropped message has no later message to reveal it.
   - **cpp-expert review fixes (applied before the commit).**
     - `operator bool` checks `m_error` only. A thread failure becomes visible after `stop()`, which joins the thread and moves the message into `m_error`. Before, a failure between `start()` and main's check printed `ERROR: source: ` with an empty text.
     - While stopping (stop() or the stop flag), any read result ends the thread without an error, because the server may close the connection at the same time.
     - IQ_FREQUENCY resend: at most 3 in a row that the server does not follow (the count resets when the IQ center matches the request), then one warning, so that two controlling clients do not retune forever. No resend when `CanControl` is 0; a warning instead. The resend uses a 1 s write timeout, because `stop()` waits for it.
     - A sequence difference above 1,000,000 messages is a resynchronization and is not counted.
     - The rate check counts lost messages as received.
     - `run()` catches exceptions from the loop (now `receive_loop()`), reports them through `fail()`, and still marks the end of the buffer.
     - Texts: the type notice names the format, the oversize error gives the type and the limit, the DC spike offset is printed as an absolute value. `m_sync_mutex` is renamed `m_state_mutex`, since it also guards `m_thread_error`.
     - Harness cases added for no control, a retune war, and a sequence jump. All pass under ASan/UBSan and TSan.
6. **`main: add -t spyserver`** (includes adding `SpyServer` to `DevType` in SoftFM.h, moved from step 4): usage text, device parse, `get_device()`, `if_blocksize` case, source error print after `stop()`. **Done (`1b5821e`).**
   - **As implemented.** After `stop()`, main prints `ERROR: source: <text>` when the source reports a failure, and exits with status 1. This applies to every source; of the existing sources only RtlSdrSource sets an error during streaming (`rtlsdr_read_async` failing without a stop request), so a normal end is unchanged. The `if_blocksize` case is 2048; it sets only the status refresh interval, since the source derives its own block length.
   - **End-to-end test.** A standalone fake server (scratchpad `fakess/fakess.cpp`) streams a 384 kHz float IQ recording (`test-files/joakfm-20260715045930z-iq.wav`) as float IQ messages in real time, with an Airspy HF+ profile.
     - 10 s of FM: the `-F` output of `-t spyserver -c port=...,freq=88100000,blklen=2048` is bit-identical to the first 10 s of `-t filesource -c filename=...,srate=384000,freq=88100000,blklen=2048`. No dropped blocks or samples.
     - The server closing the stream: `ERROR: source: SpyServer: connection closed by the server`, exit status 1.
     - SIGTERM and SIGINT during streaming: exit status 0 within about 10 ms, `STREAMING_ENABLED=0` sent, no error. A background job of a non-interactive shell starts with SIGINT ignored, so a SIGINT test from a script needs the default disposition restored first.
     - Connection refused: `ERROR: configuration: SpyServer: cannot connect to ...`, exit status 1.
   - **Observation.** The fake server sends 4096-sample messages and the client uses 2048-sample blocks, so two blocks arrive at once; the exit summary (`push gap ... >1.5x period`) then counts nearly every push gap as above 1.5 times the period. This reflects the message size, not a fault.
7. **`doc: document SpyServer source`**: README.md (including the format and bitrate table of section 2.5), CHANGES.md, architecture skill update. **Done (`939fcb4`).** On 2026-12-09, `02a3224` removed the remote server test results from the CHANGES.md entry.
   - **As implemented.** The README bandwidth table uses the rates seen on real servers instead of those of section 2.5: RTL-SDR 400 kHz (3.2 MHz / 8), Airspy HF+ 737.5 kHz (1.475 MHz / 2), and Airspy R2 625 kHz (10 MHz / 16, not observed). The README notes cover bandwidth, control, the DC spike warning, errors (no reconnect) and security (no authentication or encryption). CHANGES.md records the feature with the section 11 test results, the source error report after `stop()`, the internal `set_target_rate()` change, and the known limitations (no reconnect, no authentication, `IQ_DIGITAL_GAIN` not sent). The architecture skill does not refer to this memo, because it was in the untracked `work/` directory at the time (moved to `doc/` on 2026-12-09).
   - **Follow-up, 2026-12-09: `SpyServerSource: default to int16 IQ format` (`a40579f`).** At the user's request: the format given with `format=` is requested first; the default is int16 instead of float; RTL-SDR unchanged (uint8); a server-forced format still wins. `m_format_auto` is replaced by `m_format_given` (format from the command line and not forced). The no-data hint applies to an explicit float or int24 and suggests `format=int16` or `format=uint8`. Usage text, README.md (format key, bandwidth note, AM rate example) and the CHANGES.md format bullet updated.
     - Tests: srctest 81 checks (new: HF+ and R2 default int16, explicit float and uint8 on HF+, `format=auto` on HF+ and RTL-SDR); streamtest 41 checks (float-path cases now request `format=float`; new: default int16 values and `IQ_FORMAT=2`, hint for explicit float and int24, no hint for automatic or explicit int16). All pass under ASan/UBSan and TSan.
     - cpp-expert review: code correct, no race (`m_format`, `m_format_given` written in `configure()` before the thread starts); the must-fix items were the stale README and CHANGES text, fixed before the commit; the header comment moved above the member.
     - Real server: see section 11, "int16 default on the third server".
   - **Follow-up, 2026-12-09: `SpyServerSource: check the IQ center window at the first IQ message` (`43187e2`).** At the user's request, after the server D tests (section 11). CLIENT_SYNC messages before the first IQ message are only recorded; `settle()` checks the last one (section 3.4). The format line of `print_specific_parms()` adds `(forced by the server)` when `ForcedIQFormat` is nonzero. CHANGES.md entry in the same commit.
     - Tests: streamtest 51 checks (new: the fake server sends CLIENT_SYNC messages when it receives `IQ_DECIMATION`, as server D did; no control with `freq` inside the final window, inside the handshake window only, at the device center, and outside the handshake window; control on with a stale IQ center; control on with `freq` at the device center for the DC spike warning); srctest 83 checks (the forced-format text). All pass under ASan/UBSan and TSan; 7 of the new streamtest checks fail with the previous source.
     - cpp-expert review: no bug. Applied: the DC spike check in `settle()` also with control on (reverted by the next follow-up); the error text matched to `check_frequency()`. Not applied: a suspected stale IQ center in later CLIENT_SYNC messages (the stale centers came before `IQ_FREQUENCY` was processed; the two-client tests will show any such case). Accepted: the failure at the first IQ message is fatal, unlike the mid-stream warning, because the server cannot follow the request.
     - Real server: section 11, server D, retest with the fix.
   - **Follow-up, 2026-12-09: no DC spike check at startup with control.** Server D retuned from 100 MHz to 810 kHz with control and sent no CLIENT_SYNC (section 11, "first exchange and gain values"), so the device center that `settle()` used could be out of date. At the user's decision, `settle()` runs `warn_dc_spike()` only with `CanControl` 0; the comments in `settle()` and its declaration say why, and the CHANGES.md entry of `43187e2` says "when the server does not allow control". The streamtest case for control on with `freq` at the device center now expects no warning. srctest 83 and streamtest 51 checks pass under ASan/UBSan and TSan. cpp-expert review: no bug; applied its fix to the declaration comment.
   - **Follow-up, 2026-12-09: DC spike warning for RTL-SDR only; receive-thread messages on a new line (`ab86d0b`).** User decision after the item 9 and 10 tests (section 11): `warn_dc_spike()` also skips Airspy HF+ servers; with control, `settle()` sets the device center of `prev` to `freq` and checks the DC spike, so an RTL-SDR server with control gets the warning at startup. New `Source::set_status_line(bool)` (`m_status_line`, set by `main.cpp` with `!quietmode` before `start()`); `SpyServerSource::print_line()` starts every message of the receive thread (`handle_iq`, `handle_client_sync`, `settle`, `warn_dc_spike`) with a newline when a status line is printed, so the messages no longer end up after the `\r` status line. README.md DC spike note and a CHANGES.md entry. Tests: streamtest 56 checks (5 new: HF+ no warning without control, RTL-SDR warning without control, the leading newline with and without a status line, RTL-SDR with control: one warning at startup and none for a confirming CLIENT_SYNC), srctest 83; all pass under ASan/UBSan and TSan. Real server: server D, two clients, no DC spike warning, mid-stream lines on their own lines. cpp-expert review: no bug. Not covered: the `--realtime` messages that the shared `RealtimeThread` code prints from the receive thread.
   - **Follow-up, 2026-12-13: fixes of the code review of 2026-12-13 (doc/CODEREVIEW_20261213.md).**
     - A message (header and body) must arrive within `timeout=` of the end of the previous one (`TcpClient::read_exact()` with a deadline), so a server that sends one message slowly fails with "no data from the server" instead of holding the client indefinitely.
     - `print_line()` prints at most 5 lines per second; the others are counted and reported ("N messages suppressed").
     - The first termination signal interrupts `connect()` and the handshake (`Source::set_cancel_flag()`).
     - An empty IQ message no longer starts the rate check, so no "about 0 Hz" warning. A sequence gap counts as loss only if it is at most 1000000 messages and the samples it implies (gap times the size of the last non-empty message) fit in what the server could have sent since the first IQ message plus one second; other jumps are treated as a resynchronization. This bounds the dropped-sample statistic that a server can inflate with its sequence numbers.
     - `stop()` skips the final `STREAMING_ENABLED=0` when the receive thread is writing (`TcpClient::try_write_all()`), so it does not wait for that write.
     - The thread-failure state is the base-class one (`Source::fail_from_thread()`).
8. **`SpyServerSource: add dgain option`** (deferred; not part of version 1. Do it only after the verification in section 2.7, item 3.) **Declined by the user for the time being (2026-12-11),** after the tests and the server behavior recorded in section 11 (entry of 2026-12-11).

Step 6 is the first commit that makes the feature usable; steps 2 to 5 add code that the executable does not call until then, which keeps each commit small and reviewable.

## 10. Decisions, open items and risks

### Decided (2026-12-08)

1. **Fake server:** kept out of the repository, in a scratch directory (section 8.1).
2. **Retuning behavior:** whether `IQ_FREQUENCY` moves the device center when `CanControl` is true is tested later with a real server (section 8.3, "To test with a real server"). **Tested 2026-12-09 (server D):** it moves to `freq` exactly (section 11).
3. **IQ format:** `format=auto|float|int24|int16|uint8`, default `auto`; preference float, int24, int16, uint8; `ForcedIQFormat` first, then uint8 for RTL-SDR, then float (section 2.5). **Revised 2026-12-09 (user, `a40579f`):** `format=` first, default int16, RTL-SDR uint8 unchanged, `ForcedIQFormat` still wins.
4. **Low rates:** no refusal. The automatic choice is the largest stage at or above the target within the server limits. If none exists, the highest allowed rate is used with a warning, and `IfResampler` upsamples. An explicit rate below the target is also accepted with a warning (item 5). The 64x limit in main.cpp stays a hard limit (section 5.5).
5. **Override:** the explicit `srate=` or `decimation=` key is the override. When neither is given (the default), the automatic choice applies. An explicit key has priority over the automatic choice and is always accepted when it is a valid stage, with a warning if its rate is below the target; an invalid stage is a `configure()` error that lists the valid rates. There is no `force` key. (Decided by the user, replacing the earlier interpretation of answers 4 and 5.)
6. **Server close:** the program exits with an error for now. Reconnect is a possible future item.
7. **Target rate handoff:** `Source::set_target_rate(double)` with `get_target_rate()`; the interface text is in section 5.4 and has its own commit (section 9, step 1). The user reviewed and accepted the interface as proposed: `double` type, non-virtual, default 0.0 meaning no preference.
8. **Low-rate warning:** always printed when the IQ rate is below the target, including small shortfalls such as 375 kHz against 384 kHz (section 5.5).
9. **Digital gain:** `dgain` is not implemented for now. Section 9, step 8 is deferred. Confirmed by the user on 2026-12-11 after the digital gain tests: not implemented for the time being.
10. **Highest decimation (2026-12-09):** the client keeps refusing `decimation=DecimationStageCount`, although the server accepts it (section 11, item 7a): that stage is below every demodulator rate.

### Open items

- Resolved 2026-12-09: with control, `settle()` no longer runs the DC spike check (section 9, follow-up after `43187e2`). With control, the client still cannot see the device center after a retune until a CLIENT_SYNC arrives. Superseded by `ab86d0b`: with control, the device center is taken as `freq` (section 9).
- The protocol items still marked "to verify" in section 2.7 and the remaining tests in section 8.3 need a real server.
- Decided by the user (2026-12-10): HF+ servers get no Fs/4 shift by default at any base rate, and no DC spike warning; `ifshift=on` still forces the shift. The zero-IF rule stays for RTL-SDR and unknown device types, and the local `AirspyHFSource` is unchanged. The startup transient of section 11 (the entry on the startup tone) remains in AM without the shift and is documented in the README. Implemented and tested on 2026-12-10 (section 11, last entry; `doc/spyserver-zeroif-design.md`, section 11).

### Future items

- Fs/4 shift for zero-IF servers (planned 2026-12-09 in `doc/spyserver-zeroif-design.md`; implemented the same day, see section 11). Server-side decimation does not remove the DC spike: with control, the device center follows `IQ_FREQUENCY` (section 11, item 10). Decided by the user: a server is zero IF when its base rate (`MaximumSampleRate`) is 768000 Hz or higher and its device is not an Airspy R2 or Mini, or when its device is an RTL-SDR (base rates below 900 kHz are not practical for a SpyServer and are ignored). Airspy R2 and Mini servers are low IF: libairspy samples a real IF at a quarter of the ADC clock, removes the DC from the real samples, and then translates the signal so that the tuned frequency is at the IQ center, with no DC spike there (survey of libairspy and the Airspy firmware, 2026-12-09, in section 2.4 of `doc/spyserver-zeroif-design.md`). The user first included R2 and Mini and reversed that after the survey. The client then requests `freq - Fs/4` (`Fs` the decimated IQ rate), reports `is_low_if()` false so that `main.cpp` applies `FourthConverterIQ`, and chooses an IQ rate of at least twice the demodulator rate. A new key `ifshift=auto|on|off` (default `auto`) overrides the rule. The DC spike warning will compare the device center with `freq` on zero-IF servers and skip low-IF servers, including R2 and Mini. The network rate doubles on zero-IF servers. Low-IF HF+ servers (server D at 384000 Hz) are unchanged. Tests on 2026-12-10 (section 11) found no DC spike in the IQ stream of an HF+ at 768000 Hz, locally or through server D, and no measurable difference in the audio between 768000 Hz with the shift and 384000 Hz without it, in FM and in AM; through server D, AM and FM with `ifshift=on` and `ifshift=off` also showed no difference. But without the shift, AM through server D starts with a 5 kHz tone of 0.13 to 0.15 s: the HF+ has a transient at +5 kHz for 0.13 to 0.2 s after a start or retune at every zero-IF rate (section 11, the entry on the startup tone). The user then decided that HF+ servers get no shift by default (section 11, last entry).
- Automatic reconnect after a server close.
- The `dgain` option. Its semantics were measured on 2026-12-09 (section 2.7, item 3): about 1 dB per unit, per client, for every format. Useful for weak signals with int16 or uint8; a warning about clipping is needed. **Revised after the 2026-12-11 tests (section 11):** useful with uint8 only; int16 at HF+ AM levels is limited by receiver noise, not quantization, so the gain adds nothing there. Proposed (not decided): a manual `dgain=<int>` sent before streaming, not sent by default, with a one-time clipping warning and a clip count in the exit summary; README advice to use it with `format=uint8`. Open for the user: the allowed range (0 to 60 proposed; no server cap was found) and whether an automatic mode is wanted. **Superseded on 2026-12-11:** with the server behavior known (int16 and int24 wrap around past full scale; an automatic mode `-1` exists), the proposal became `dgain=auto` for uint8 only (send `-1` and divide each message by the gain in its header), with a manual value allowed only for the clipping formats. The user then declined `dgain=` for the time being.
- Automatic format downgrade when the server does not support the requested format (needs a way to detect rejection, since SET_SETTING has no reply). Less pressing since the default is int16 (`a40579f`).

### Risks

- Protocol details marked "to verify" (section 2.7), particularly the decimation bound, gain semantics and the float scale. Mitigation: the rate check and a first real-server capture before step 5 is merged.
- The header copy was obtained through a text-processing fetch; a byte-level confirmation is recommended.
- (Before `a40579f`; the default is now int16, half these rates.) `auto` selected float for the Airspy servers, which needs 25 to 41 Mbit/s at the default FM rates (section 2.5). A user on a weak Wi-Fi link sees sequence gaps and must set `format=int16` or `uint8`. The README must say so. If a server does not support float, the first symptom is an idle timeout; the error text names the manual fallback.
- FM stereo and RDS quality degrade when a server limit forces an IQ rate below 384 kHz; the warning is the only indication (section 5.5).
- Server behavior with idle connections between `configure()` and `start()` is unknown.
- `getaddrinfo` has no timeout; a bad DNS server can delay startup. Documented, not mitigated.
- Receive thread error reporting depends on the main.cpp change in section 3.7; without it, a server disconnect ends the program silently.
- The resampler's `assert` on block size is the only guard on `max_input_length`; the `blklen` clamp must stay.
- `SO_RCVBUF` clamps differ between macOS and Linux; the granted value is printed so the effect is visible.
- Sequence-gap sample loss is an estimate (message size assumed constant).
- The `Source::set_target_rate` commit edits `main.cpp` code shared by all sources; the before and after comparison in section 9, step 1 limits the regression risk.

## 11. Test against a real SpyServer

Servers: SpyServer on the local network with an Airspy HF+ Discovery or HF+. Test: broadcast FM at 82.5 MHz, audio written with `-F` to a file (no `-P`). Binary: the scratch build of `1b5821e`. The servers are named server A, server B and server C here instead of by their network addresses.

### 2026-12-08: first server (server A): server does not serve clients

- Command: `airspy-fmradion -t spyserver -c host=<server A>,port=5555,freq=82500000,srate=list -F /dev/null`, run nine times, then once with `srate=768000` (instead of `srate=list`) and `-F` to a file.
- Result each time: the TCP connection opened, the client sent HELLO, and the server closed the connection without sending DEVICE_INFO or CLIENT_SYNC. The client printed `ERROR: configuration: SpyServer: DEVICE_INFO and CLIENT_SYNC not received from <server A>:5555 ... (connection closed by the server; timeout=5000 ms); check host= and port=, or the server may refuse more clients` and exited with status 1.
- Server side (reported by the user): `usb_claim_interface error -6`, which is `LIBUSB_ERROR_BUSY`; SpyServer could not claim the HF+ Discovery.
- Raw probe with `nc`: a HELLO with protocol version 2.0.1700 and the client name `SDR++`, and one with `airspy-fmradion`, both got no reply bytes. The client name is not the cause; the server refuses every client.
- Conclusion: a server-side device problem, not a client fault. The client's failure handling worked as designed (a clear error, exit status 1, no hang).
- Possible client improvement: the error text could also say that the server may have failed to open its device. Done on 2026-12-12: the error now ends with "check host= and port=; the server may refuse more clients, or it may have failed to open its device (see the server's log)".

### 2026-12-08: second server (server B): first successful decode

Server: Airspy HF+ Discovery, SpyServer protocol 2.0.1922, maximum rate 1475000 Hz, gain index 5, control allowed.

- `freq=82500000`, broadcast FM, automatic rate and format, 20 s, stopped with SIGTERM (exit status 124 from `timeout`): the source chose 737500 Hz (1475000 Hz / 2^1, decimation 1) and float, block length 4096, receive buffer 1475000 bytes. The IfResampler converts 737500 Hz to 384000 Hz (ratio 1.92057292).
- Stereo locked (`got stereo signal`, pilot level about 0.098); IF level about -67 dB, AF level about -29 dB.
- No sequence gaps, no dropped samples, no dropped blocks; decode blocks 3577 with one block over the period (max 7.2 ms against 5.6 ms); wake latency max 3.5 ms.
- Audio: 19.86 s at 48 kHz stereo, peak 0.658, RMS 0.055 (sox). Saved as scratchpad `real/fm_srvB-82.5MHz.wav` for listening.

Observations:

- The HF+ servers (this one, and server C on 2026-12-09) report a maximum rate of 1475000 Hz, not the 768000 Hz assumed in section 8.2. With the automatic rule, FM uses 737500 Hz and AM uses 92187 Hz, both resampled. The section 8.2 tables should be revised for this case. (Revised 2026-12-12 in sections 5.2, 5.6 and 8.2.)
- The IF level (-67 dB) is far below the -23 dB of the FileSource recordings. The FM demodulator does not depend on the level, but the AM AGC does; this may relate to `IQ_DIGITAL_GAIN`, which the source does not send (`dgain=` is not implemented).
- With `timeout -s TERM`, main printed `Stopping by getting signal: Terminated` twice; a single `kill -TERM` printed it once. This is the signal thread receiving two signals, not a SpyServerSource issue.

### 2026-12-09: third server (server C), and the second server again

All three runs used the same command and binary as the 2026-12-08 run on server B: `freq=82500000`, broadcast FM, automatic rate and format, 20 s under `timeout -s TERM`.

- Server C, first try: `cannot connect to <server C>:5555: Connection refused`, exit status 1, no audio. The host answered but nothing listened on the port.
- Server B, retry: `cannot connect to <server B>:5555: Operation timed out`, exit status 1, no audio. Nothing answered; the host was off or unreachable, or a firewall dropped the connection. No other probe was sent.
- Server C, second try: success.
  - Server: Airspy HF+, protocol 2.0.1922, maximum rate 1475000 Hz, gain index 5 (set by the server), control allowed.
  - The source chose 737500 Hz (1475000 Hz / 2^1) and float, block length 4096, receive buffer 1475000 bytes; the IfResampler converts 737500 Hz to 384000 Hz (ratio 1.92057292).
  - Stereo locked (pilot level about 0.105); IF level about -35.5 dB, AF level about -14 to -16 dB.
  - No sequence gaps, no dropped samples, no dropped blocks; decode blocks 3580 with one block over the period (max 7.7 ms against 5.6 ms); wake latency max 0.1 ms.
  - Audio: 19.88 s at 48 kHz stereo, peak 0.557, RMS 0.079 (sox). Saved as scratchpad `real/fm_srvC-82.5MHz.wav`; log `real/fm_srvC-2.log`.

Observations:

- The IF level on this server (-35.5 dB) is about 32 dB higher than on server B (-67 dB) at the same frequency, gain index and rate. The client sends the same settings to both, so the difference is on the server side (antenna, or the server's own gain or digital gain setting). This weakens the guess in the previous entry that the low level comes from `IQ_DIGITAL_GAIN`.
- `Stopping by getting signal: Terminated` was printed twice again under `timeout -s TERM`.
- The connection errors are reported as configuration errors with exit status 1, as designed.

### 2026-12-09: AM on the third server (server C)

Both runs: `-m am`, automatic rate and format, 20 s under `timeout -s TERM` (exit status 124), audio to a file. The source chose 92187 Hz (1475000 Hz / 2^4, decimation 4) and float, block length 1024, receive buffer 262144 bytes; the IfResampler converts 92187 Hz to 48000 Hz (ratio 1.9205625). Gain index 5 (set by the server). These are the first AM runs on a server that streams data.

- `freq=810000` (medium wave): IF level about -60 dB (between -60.8 and -58.5 dB after the start), AGC settled at about +60 dB, AF level about -9 dB. No sequence gaps, no dropped samples, no dropped blocks; decode blocks 1790, none over the 11.1 ms period (max 1.5 ms); wake latency max 0.4 ms. Audio: 19.88 s at 48 kHz mono, peak 0.488, RMS 0.129 (sox). Saved as scratchpad `real/am_srvC-810kHz.wav`; log `real/am_srvC-810k.log`.
- `freq=6055000` (shortwave): IF level between about -91 and -67 dB, mostly -70 to -75 dB (fading); the AGC followed it between about +67 and +84 dB; AF level about -10 to -13 dB. No sequence gaps, no dropped samples, no dropped blocks; decode blocks 1790, none over the period (max 1.9 ms); wake latency max 0.1 ms. Audio: 19.88 s at 48 kHz mono, peak 0.712, RMS 0.118 (sox). Saved as scratchpad `real/am_srvC-6055kHz.wav`; log `real/am_srvC-6055k.log`.

Observations:

- The AM AGC works with the HF+ server levels of -60 to -91 dB without `IQ_DIGITAL_GAIN`; its gain stays well inside its range.
- Whether the audio is a station or noise was not checked by listening at the time of writing.
- `Stopping by getting signal: Terminated` was printed once in the 810 kHz run and twice in the 6055 kHz run, both under `timeout -s TERM`. The count varies between runs.

### 2026-12-09: NBFM on the third server (server C)

`-m nbfm`, `freq=147880000`, automatic rate and format, 20 s under `timeout -s TERM` (exit status 124), audio to a file. The source chose 92187 Hz (1475000 Hz / 2^4, decimation 4) and float, block length 1024, receive buffer 262144 bytes; the IfResampler converts 92187 Hz to 48000 Hz (ratio 1.9205625). Gain index 5 (set by the server). This is the first NBFM run on a server that streams data.

- IF level steady at about -78 dB from about 2 s on, AF level steady at about -10 dB, ppm settled at about -0.30.
- No sequence gaps, no dropped samples, no dropped blocks; decode blocks 1789, none over the 11.1 ms period (max 1.5 ms); wake latency max 0.3 ms.
- Audio: 19.87 s at 48 kHz mono, peak 0.465, RMS 0.113 (sox). Saved as scratchpad `real/nbfm_srvC-147.88MHz.wav`; log `real/nbfm_srvC-147.88M.log`.

Observations:

- The steady IF and AF levels may mean receiver noise only, with no station on the air; not yet checked by listening. The stream, rate selection, resampling and demodulator path work for NBFM either way.
- `Stopping by getting signal: Terminated` was printed twice.

### 2026-12-09: USB on the third server (server C)

`-m usb`, `freq=6115000`, automatic rate and format, 20 s under `timeout -s TERM` (exit status 124), audio to a file. The source chose 92187 Hz (1475000 Hz / 2^4, decimation 4) and float, block length 1024, receive buffer 262144 bytes; the IfResampler converts 92187 Hz to 48000 Hz (ratio 1.9205625). Gain index 5 (set by the server). This is the first SSB run on a server that streams data.

- IF level between about -92 and -76 dB after the start, often -80 to -90 dB; the AGC followed it between about +79 and +90 dB; AF level about -10 dB.
- No sequence gaps, no dropped samples, no dropped blocks; decode blocks 1790, none over the 11.1 ms period (max 3.6 ms); wake latency max 0.2 ms.
- Audio: 19.88 s at 48 kHz mono, peak 0.504, RMS 0.111 (sox). Saved as scratchpad `real/usb_srvC-6115kHz.wav`; log `real/usb_srvC-6115k.log`.

Observations:

- Not yet checked by listening (station or noise).
- The startup output prints `AM demodulator deemphasis: 100 [µs]` for USB. This comes from the existing mode setup in `main.cpp`, not from SpyServerSource.
- `Stopping by getting signal: Terminated` was printed twice.

### 2026-12-09: LSB on the third server (server C)

Both runs: `-m lsb`, automatic rate and format, 20 s under `timeout -s TERM`, audio to a file.

- `freq=594000`: refused before streaming with `ERROR: configuration: SpyServer: freq=594000 is outside the server's IQ center frequency range 635000 to 1699365000 Hz`, exit status 1, no audio. The client sent no `IQ_FREQUENCY` and no `STREAMING_ENABLED`. The range is reported by the server; the client check worked as designed. The range is symmetric (635 kHz above 0 Hz and 635 kHz below 1.7 GHz), so the server seems to keep the center 635 kHz away from its tuning limits; the reason is not known. Whether the server would clamp or reject `IQ_FREQUENCY=594000` was not tested.
- `freq=954000`: success (exit status 124 from `timeout`). The source chose 92187 Hz (1475000 Hz / 2^4, decimation 4) and float, block length 1024, receive buffer 262144 bytes; the IfResampler converts 92187 Hz to 48000 Hz (ratio 1.9205625). Gain index 5 (set by the server). This is the first LSB run on a server that streams data.
  - IF level between about -90 and -75 dB after the start, mostly -77 to -79 dB; the AGC followed it between about +76 and +80 dB; AF level about -10 to -11 dB.
  - No sequence gaps, no dropped samples, no dropped blocks; decode blocks 1790, none over the 11.1 ms period (max 2.5 ms); wake latency max 0.4 ms.
  - Audio: 19.88 s at 48 kHz mono, peak 0.638, RMS 0.107 (sox). Saved as scratchpad `real/lsb_srvC-954kHz.wav`; log `real/lsb_srvC-954k.log`.

Observations:

- The IF level is about 17 dB below the AM run at 810 kHz. This is expected if 954 kHz carries an AM station, since the LSB filter passes one sideband without the carrier. Not yet checked by listening (station or noise).
- The startup output again prints `AM demodulator deemphasis: 100 [µs]` (existing `main.cpp` mode setup). `Stopping by getting signal: Terminated` was printed twice.

### 2026-12-09: int16 default on the third server (server C)

Binary: the scratch build with the `a40579f` change. `freq=82500000`, broadcast FM, automatic rate and format, 20 s under `timeout -s TERM` (exit status 124), audio to a file. Run twice.

- The server now reports a maximum rate of 512000 Hz (earlier runs the same day: 1475000 Hz), so its sample rate setting was changed between runs. The source chose 512000 Hz (512000 Hz / 2^0, decimation 0) and int16, block length 4096, receive buffer 512000 bytes; the IfResampler converts 512000 Hz to 384000 Hz (ratio 1.33333333).
- First run: stereo locked (pilot about 0.104); IF level about -35 dB, AF level about -10 dB. No sequence gaps, no dropped samples, no dropped blocks; decode blocks 2456, none over the 8.0 ms period (max 5.2 ms); wake latency max 0.7 ms. Audio: 19.64 s at 48 kHz stereo, peak 0.585, RMS 0.110 (sox). Saved as scratchpad `real/fm_srvC-int16-82.5MHz.wav`; log `real/fm_srvC-int16.log`.
- In the first run the exit summary showed `DataBuffer queue=30 max=30` and a backlog maximum age of 37.9 ms: 30 blocks (about 240 ms) were left in the queue at the end, which matches the audio being about 0.24 s shorter than 20 s. The cause is not known.
- Second run: `DataBuffer queue=0 max=2`, backlog maximum age 5.0 ms, decode blocks 2485 with 2 over the period (max 9.5 ms), wake latency max 1.6 ms, no gaps or drops; audio 19.87 s. Log `real/fm_srvC-int16-2.log`.

Observations:

- int16 streams and decodes on a real HF+ server; the IF level (-35 dB) matches the float run on the same server, so the int16 scale (`v / 32768`) agrees with float.
- The 30-block queue in the first run did not repeat in the second run. See "queue build-up check" below: not reproduced in 35 further runs.

### 2026-12-09: queue build-up check (third server, FM 82.5 MHz, int16)

Follow-up to the `DataBuffer queue=30 max=30` seen in the first int16 run above. Same command and binary (512000 Hz int16, block 4096, 8.0 ms period), audio to a file under `/private/tmp`.

Analysis of the first run:

- The source delivered every block: 2456 decoded plus 30 left in the queue is 2486, the count of a normal 20 s run. Push gap max 16.6 ms; no sequence gaps, no dropped samples.
- The decoder stopped pulling near the end. No pulled block waited more than 37.9 ms (backlog max age), so a pause earlier in the run is excluded: a later pull would have shown its age. The pause was in the last ~240 ms, and the 30 blocks pushed during it were never pulled.
- The shutdown order is not the cause: the receive thread (`read_exact()` checks the cancel flag on every pass) and the decode loop stop on the same `stop_flag`, so the queue cannot grow after the signal.
- The decode time in the summary (max 5.2 ms) is measured before `audio_output->write()`. With `-F`, that write is a synchronous file write in the decode thread, so a stall there does not appear in any statistic. A slow file write or the thread not being scheduled is the most likely cause; the summary has no data to tell which.

Repeats:

- Five 20 s runs: queue 0 at the end in all five (max 2 to 4). One of them decoded 2453 blocks instead of 2486 with an empty queue, no gaps and no drops: a different and harmless effect; streaming probably started about 0.26 s later within the fixed 20 s `timeout`.
- Thirty 5 s runs writing to a file: queue 0 at the end in all thirty (max 2 or 3), 607 to 611 decode blocks.
- Earlier logs (18 runs on 2026-12-08 and 2026-12-09, every server and mode): only the one run showed it.
- The planned comparison with `-F /dev/null` was skipped, since the file runs did not reproduce it.

Conclusion: not reproduced in 35 further runs; not a SpyServerSource fault. A possible main.cpp change (not made): time `audio_output->write()` and report its maximum in the exit summary, so that a later occurrence can be explained. Logs: scratchpad `qtest/`. Done on 2026-12-12: the exit summary has an `output write` line (count, mean, longest write with its block number, writes over the block period) and the `-v` status line a `Wr=` field; see `doc/THREAD_OPTIMIZATION_20261114.md`, section 8.3.

### 2026-12-09: fourth server (server D): formats, rates, forced format, no control

Server D: SpyServer on the local network with an Airspy HF+, protocol 2.0.1922 (whether it is the same machine as server C was not checked). It first offered 384000 Hz in 7 stages; the user set the device rate to 1475000 Hz (9 stages, decimation 0 to 8). Gain index 10, set by the server. Binary: `build/` at `5c5bf1f`, then at `43187e2` for the retest. Runs of 10 s with `-v -W` under an 11 s `timeout -s TERM`; every run had 0 dropped blocks and 0 dropped samples. The user changed the server configuration between the parts. These are the remaining-test items 5 to 8 of the handoff list.

Formats (FM 82.5 MHz, 737500 Hz, stereo lock in all runs). IF level median:

| `format=` | IF level | Socket buffer (bytes) |
|---|---|---|
| float | -17.2 dB | 1475000 |
| int24 | -17.2 dB | 1106250 |
| int16 | -17.3 dB | 737500 |
| uint8 | -17.4 dB | 368750 |

The `IF=` level is the RMS before the IF AGC (`sfmbase/FmDecode.cpp`), so the four scales agree within 0.2 dB.

Explicit rates: FM `decimation=0` (1475000 Hz) and `srate=368750` (below-rate warning), AM 810 kHz `decimation=3` (184375 Hz), `srate=46093` and `decimation=8` (5761 Hz, the highest stage the client accepts), and `srate=184375,decimation=3` all streamed. The 2 s rate check stayed quiet, and the decode block counts match the expected rates. `decimation=9`, `srate=100000`, and `srate=184375,decimation=4` were refused before streaming with exit status 1.

Forced format (`force_8bit = 1`): automatic format gave uint8; `format=float` and `format=int16` printed `server forces IQ format uint8; format=... ignored` and used uint8; `format=uint8` gave no warning. No message-type mismatch.

No control (`allow_control = 0`, device center 100 MHz), with `5c5bf1f`:

- `freq=82500000`: refused at configure time against the handshake window 99365000 to 100635000 Hz.
- `gain=5`: `server does not allow gain control; gain ignored`; no GAIN setting sent; the gain line says `control not allowed`.
- `freq=100500000` passed the configure-time check, and the client warned twice that it was outside the window (first 100000000 to 100000000 Hz, then 99682500 to 100317500 Hz).
- `freq=100200000` produced a false warning against the 100000000 to 100000000 Hz window.

A raw probe at the user's request (`probe` harness, 100.2 MHz, decimation 1, int16) showed the CLIENT_SYNC order of section 2.7, item 5. This led to `43187e2`.

Retest with `43187e2` (`allow_control = 0`, `force_8bit = 1`):

| Run | Result |
|---|---|
| `freq=100200000` | control line with the window 99682500 to 100317500 Hz, no warning |
| `freq=100500000` | `ERROR: source: SpyServer: freq=100500000 is outside the server's IQ center frequency range 99682500 to 100317500 Hz at 737500 Hz; ...`, exit status 1 |
| `freq=100000000` | DC spike warning (0 Hz from the IQ center) |
| `freq=100200000,decimation=0` | error: window 100000000 to 100000000 Hz at 1475000 Hz |
| `freq=100200000,decimation=2` | streams; window 99523750 to 100476250 Hz |
| `freq=100200000,decimation=3` | streams; window 99444375 to 100555625 Hz |

The format line read `format uint8 (forced by the server)` in every run.

Observations:

- The window half-width is 635000 x (1 - 2^-decimation) Hz for decimations 0 to 3 (see `doc/spyserver-protocol.md`, "Multiple clients").
- With uint8 the stations near 100 MHz are close to the quantization floor (IF level -61 to -66 dB, against -77 dB with int16 earlier). Stereo lock at 100.0 and 100.2 MHz came and went in some runs, and the order changed between runs. Stereo lock is therefore no evidence of which frequency the server tuned to.
- At decimation 3 (184375 Hz) the stereo subcarrier is outside the IQ band; no stereo lock.

### 2026-12-09: server D: first exchange and gain values

Server D as above, with `allow_control = 1` and no forced format. The user asked for these tests (remaining-test items 15 and 16).

First exchange (item 15). `tcpdump` needs root, so airspy-fmradion connected to a local `socat -x -v` relay that forwarded to the server and hex-dumped both directions; this records the TCP payload, not the packet headers. Run: AM at 810 kHz, `decimation=8`, 3 s.

- HELLO: command 0, body 19 bytes: protocol `0x020006A4` (2.0.1700) and the 15 bytes `airspy-fmradion`, no NUL. Accepted.
- Settings, 16 bytes each: STREAMING_MODE 1, IQ_FORMAT 2, IQ_DECIMATION 8, IQ_FREQUENCY 810000; STREAMING_ENABLED 1 at start and 0 at exit.
- DEVICE_INFO: header protocol 2.0.1922, body 48 bytes. Device type 2 (HF+), `MaximumSampleRate` 1475000, `MaximumBandwidth` 1270000, `DecimationStageCount` 9, `GainStageCount` 0, `MaximumGainIndex` 8, frequency 0 to 1700000000, resolution 16, `MinimumIQDecimation` 0, `ForcedIQFormat` 0.
- CLIENT_SYNC: body 40 bytes, the nine documented fields and a tenth field of value 1 (meaning unknown). At the handshake: control 1, gain 10, device, IQ and FFT centers 100 MHz, IQ window 635000 to 1699365000 Hz.
- In reply to the settings: one CLIENT_SYNC unchanged, one with the window 2480 to 1699997520 Hz (decimation 8). None after IQ_FREQUENCY, although the server tuned to 810 kHz: the IF level was -43 dB, as in the earlier 810 kHz runs. Then 296 int16 IQ messages of 224 bytes.
- `MaximumBandwidth` / 2 = 635000 is the constant of the window formula (`doc/spyserver-protocol.md`, "Multiple clients").

GAIN (item 16): `gain=0` to `8`, FM at 82.5 MHz, decimation 1, int16, 6 s each.

| `gain=` | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
|---|---|---|---|---|---|---|---|---|---|
| IF level (dB) | -65.4 | -59.4 | -53.5 | -47.5 | -41.5 | -35.4 | -29.4 | -23.2 | -17.2 |

6.0 dB per step. The server's default gain 10 gives -17.2 to -17.4 dB, the same as 8. After each run the server reported gain 10 to the next client.

IQ_DIGITAL_GAIN (item 16), with the `probe` harness (raw settings, at the user's request), FM at 82.5 MHz, decimation 1, 2 s each. RMS level of the IQ samples:

| Value | not sent | 0 | 1 | 2 | 4 | 6 | 8 | 10 | 12 | 16 | 20 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| int16 (dBFS) | -17.3 | -17.3 | -16.3 | -15.3 | -13.4 | -11.3 | -9.2 | -7.2 | -5.3 | -1.3 | -0.2 |

About 1.0 dB per unit; at 20 the I and Q samples reach full scale (peak magnitude 1.414). (2026-12-11: int16 wraps around past full scale rather than clipping, so some of these samples may have wrapped; see the entry of 2026-12-11.) With value 10 against not sent: float -16.9 to -7.3 dBFS, int24 -17.3 to -7.3, uint8 -17.1 to -7.5.

### 2026-12-09: server D against a local HF+ (FM 82.5 MHz)

The user asked for this test (remaining-test item 4, section 8.3 item 1). Server D as above, with the device rate set by the user to 384000 Hz (7 stages, decimation 0 to 6); the client printed no "control not allowed" line, so control was allowed. A second Airspy HF+ (firmware R6.0.1) was attached to the client machine; whether it shares an antenna with server D was not checked. Binary: `build/` at `38c4c9d`.

The two runs ran at the same time for 30 s with `-v -W` under `timeout -s TERM 30`:

- Direct: `-t airspyhf -c freq=82500000,srate=384000` (HF+ AGC on, the default).
- SpyServer: `-t spyserver -c freq=82500000,srate=384000,format=float`: decimation 0, float, block 2048 samples, gain index 10 (set by the server).

Both had IF decimation 1 and audio decimation 8 (384000 Hz to 48000 Hz). Medians after the first 2 s, and `sox stats` on the WAV files from 2 s to 27 s:

| | Direct HF+ | SpyServer |
|---|---|---|
| IF level | -13.9 dB | -17.2 dB |
| AF level | -19.1 dB | -19.5 dB |
| Pilot level | 0.105 | 0.106 |
| ppm | -0.335 (-0.342 to -0.323) | -0.609 (-0.621 to -0.592) |
| Stereo | locked at start, never lost | locked at start, never lost |
| Dropped blocks / samples | 0 / 0 | 0 / 0 |
| Audio RMS, left / right | -23.28 / -25.25 dB | -23.28 / -25.19 dB |
| Audio peak, left / right | -6.79 / -9.84 dB | -6.83 / -9.84 dB |
| L-R RMS | -28.24 dB | -28.05 dB |

Observations:

- The audio of the two runs agrees within 0.2 dB in RMS, peak and stereo difference: the SpyServer path adds no measurable loss at 384000 Hz float.
- The IF level differs by 3.3 dB because the devices, antennas and gain (local AGC against server gain index 10) differ, not because of the transport.
- The ppm values differ because the two HF+ units have separate clocks; each was stable within 0.015 ppm. The SpyServer value settled in about 0.5 s (-0.162 at block 40, -0.281 at block 60).
- The server sends the 2048-sample blocks (5.3 ms) in pairs about every 10.7 ms, so the summary counted 2794 push gaps over 1.5 times the block period. The queue maximum was 7 blocks and nothing was dropped.
- The direct run's exit status was 19 in this parallel run, not the 124 that `timeout` returns; its log ended normally ("airspy-fmradion terminated"). Two direct reruns (foreground and background, 8 s) returned 124. Not reproduced; `main.cpp` returns only 0 or 1, so the 19 probably came from the shell's `wait` on the two background jobs.

### 2026-12-09: server D: device center with control (item 10)

The user asked for this test (remaining-test item 10). Server D: HF+ at 384000 Hz (7 stages), control allowed, `MaximumBandwidth` 330000 (so the window constant B is 165000 at this rate; the handshake window was 165000 to 1699835000 Hz). Binary: `build/` at `38c4c9d`. airspy-fmradion connected through local `socat -r -R` relays that saved the raw bytes of both directions; a shell script decoded the messages. FM, `srate=384000`, `format=int16`; the server sent int16 IQ messages of 15360 bytes (3840 samples, 10 ms).

| Run | Result |
|---|---|
| `freq=100000000`, 8 s | Device and IQ center 100 MHz at the handshake; no CLIENT_SYNC after the settings beyond the usual one; no DC spike warning (as intended since `38c4c9d`). |
| A: `freq=82500000`, 12 s, one client | CLIENT_SYNC only before the first IQ message (device center 100 MHz); none after the retune; no warning. |
| B: `freq=82500000`, 15 s; at 5 s a second client (`srate=list`) | The server refused the second client (closed before DEVICE_INFO; the server then allowed one client). At that moment the first client got a CLIENT_SYNC with device center 82500000, IQ center 82500000, `CanControl` 1, and printed the mid-stream DC spike warning (0 Hz). |
| Handshake after B | Device center 100 MHz again: the server returns to its own center when the controlling client leaves. |

Observations:

- With control, the server tunes the device center to `IQ_FREQUENCY` exactly, and reports it only in a CLIENT_SYNC that some other event triggers. Both clients sent only the six usual settings; no `IQ_FREQUENCY` resend.
- This led to `ab86d0b` (section 9): the startup DC spike check takes `freq` as the device center with control, and the warning is limited to RTL-SDR servers.
- `-R -` (raw output to stdout) failed with "embedding not supported" when stdout was a file shared with stderr: libsndfile refuses a descriptor whose offset is not 0. Not a SpyServer problem; `>> file` would fail the same way.
- The exit status 19 of the item 4 run came from the shell: a client run in a subshell recorded 124, while `wait` on a background job in zsh reported 19 in another run.

### 2026-12-09: server D: two clients (item 9)

The user asked for this test (remaining-test item 9) after setting the server's maximum number of clients to 5. Same server, binary and relays as for item 10.

Run 1: client A FM 82.5 MHz for 25 s; client B FM 80.0 MHz at 5 s.

- B's handshake: `CanControl` 0, window 82335000 to 82665000 Hz (A's device center +-165000). B stopped at configure time: `freq=80000000 is outside the server's IQ center frequency range 82335000 to 82665000 Hz`, exit status 1.
- A got a CLIENT_SYNC with `CanControl` 0 and the window 82500000 to 82500000 Hz when B connected, and one with `CanControl` 1 when B left; streaming continued, 0 dropped blocks.

Run 2: A FM 82.5 MHz for 20 s; B NBFM 82.6 MHz, `decimation=2` (96000 Hz), from 5 s to 30 s.

- While both were connected, neither had control: A got `CanControl` 0 (window 82.5 MHz alone) and kept streaming at 82.5 MHz.
- B printed `control not allowed: device center 82500000 Hz; freq can be 82376250 to 82623750 Hz at 96000 Hz` (half-width 165000 - 41250 = 123750, as the window formula gives) and streamed at 82.6 MHz with no DC spike warning (100 kHz from the device center).
- When A left at 20.7 s, B got `CanControl` 1 and the full window; the device center stayed at 82.5 MHz. B's IQ center already equaled its `freq`, so it sent no `IQ_FREQUENCY`.
- 0 dropped blocks in both clients; A's queue maximum was 9 blocks.

Observations:

- Control goes to one client only, so two clients never both control the device, and the resend limit with the "another client keeps changing the frequency" warning was not reached. It may be unreachable with this server version; the code stays.
- A's mid-stream DC spike warning in the item 10 test and in these runs came from the CLIENT_SYNC that B's connection triggered. Since `ab86d0b` it is not printed for HF+ servers.
- Mid-stream messages were appended to the `\r` status line in `-v` mode. Fixed in `ab86d0b`. Rechecked with the scratch build of `ab86d0b` (run 2 repeated): no DC spike warning, and each mid-stream line on its own line; the `settle()` line at the first IQ message is preceded by an empty line, since no status line exists yet.

### 2026-12-09: server D: server stopped during reception (item 12)

The user asked for this test (remaining-test item 12) and stopped the server during reception. Server D: HF+ at 384000 Hz, control allowed. Binary: `build/` at `ab86d0b`. FM 82.5 MHz, `srate=384000`, `format=int16`, `-v -W`, under a 300 s `timeout` as a guard against a hang.

| How the server stopped | Audio before the stop | Error | Exit after the data stopped | Exit status |
|---|---|---|---|---|
| Suspended (process paused; the TCP connection stays open) | 13.5 s | `ERROR: source: SpyServer: no data from the server for 5000 ms` | 5 s (the receive timeout) | 1 |
| Killed (the connection closes) | 8.2 s | `ERROR: source: SpyServer: connection closed by the server` | at once (within the 1 s resolution of the timestamps) | 1 |

In both runs stereo was locked, nothing was dropped before the stop (0 dropped blocks, 0 dropped samples), the exit summary was printed, and the WAV file was closed normally (its length matches the decode block count). No hang. An unplugged network cable is expected to behave like the suspended server (no data until the timeout); it was not tested.

### 2026-12-09: server D: idle connection before streaming (item 14)

The user asked for this test (remaining-test item 14). In airspy-fmradion the gap between `configure()` and `start()` lasts milliseconds, so a scratch harness, `idletest` (`work/spyserver-harness/idletest.cpp`, untracked, ASan/UBSan, linked with the `ab86d0b` sources), drives `SpyServerSource` directly: `configure()` with FM 82.5 MHz, `srate=384000`, `format=int16`; then no socket read for IDLE seconds; then `start()` and 3 s of streaming. Server D: HF+ at 384000 Hz, control allowed, no other client. The runs ran one after another.

| Idle | Result | First block after `start()` | Samples in 3 s | Dropped | Error |
|---|---|---|---|---|---|
| 2 s (check of the harness, 2 s stream) | streamed | 0.07 s | 741376 in 2.01 s | 0 | none |
| 10 s | streamed | 0.07 s | 1126400 | 0 | none |
| 30 s | streamed | 0.08 s | 1126400 | 0 | none |
| 60 s | streamed | 0.07 s | 1126400 | 0 | none |
| 120 s | streamed | 0.18 s | 1083392 | 0 | none |
| 300 s | streamed | 0.08 s | 1126400 | 0 | none |
| 600 s | stream ended at once | none | 0 | 0 | `SpyServer: connection closed by the server` |

The sample counts are 360 to 375 kHz over the 3 s window because the window includes the delay to the first block; the rate itself is 384000 Hz. Server D keeps a connection left idle for at least 300 s after the settings and streams normally once `STREAMING_ENABLED` arrives; by 600 s it had closed the connection. With 600 s, `start()` succeeded (sending `STREAMING_ENABLED` to a closed connection does not fail at once), and the first read found the connection closed: the source reported `connection closed by the server` 0.01 s after `start()`, with no hang. The exact closing time between 300 and 600 s was not measured (a `socat` relay that logs the close would show it). airspy-fmradion calls `start()` milliseconds after `configure()`, so this limit does not affect it.

### 2026-12-09: server D: decimation equal to DecimationStageCount (item 7a)

The user asked for this test (remaining-test item 7a), which needs a raw probe: the client refuses `decimation=DecimationStageCount`. The `probe` harness (`work/spyserver-harness/probe.cpp`) sends the same settings as `SpyServerSource` with any decimation. Server D: HF+ at 384000 Hz, `DecimationStageCount` 7 (the client accepts 0 to 6), control allowed. FM 82.5 MHz, int16, 5 s each, one after another.

| Decimation | Expected rate | Delivered (samples / 5 s) | CLIENT_SYNC window after the settings | Server's response |
|---|---|---|---|---|
| 5 | 12000 Hz | 11832 Hz | 5156 to 1699994844 Hz | normal |
| 6 | 6000 Hz | 5916 Hz | 2578 to 1699997422 Hz | normal |
| 7 (= `DecimationStageCount`) | 3000 Hz | 2958 Hz | 1289 to 1699998711 Hz | accepted; 120-byte messages (30 samples, 10 ms) |
| 8 | 1500 Hz | 378624 Hz | none | ignored; streams at decimation 0 (15360-byte messages) |

The delivered rates are about 1.4 percent below nominal because the 5 s window includes the delay to the first message; each run had 493 IQ messages (10 ms each) and no all-zero message.

Observations:

- `DecimationStageCount` is an inclusive bound: there are `DecimationStageCount` + 1 stages. The windows follow B x 2^-decimation with B = 165000 (165000 / 128 = 1289).
- A decimation above it is ignored without notice. The client never sends one; its 2 s rate check would warn ("the server delivers about ... Hz, expected ... Hz").
- The client still refuses `decimation=DecimationStageCount`. That stage is the lowest rate (3000 Hz here, 2880 Hz at 1475000 Hz), below every demodulator rate, so the automatic choice never uses it. The user decided to keep the client as is (2026-12-09).

### 2026-12-09: Fs/4 shift for zero-IF servers, server D at 768000 Hz

The Fs/4 shift of `doc/spyserver-zeroif-design.md` was implemented in `SpyServerSource` (rules: zero IF for RTL-SDR, or a base rate of 768000 Hz or higher except Airspy R2/Mini; the shift needs an IQ rate of at least twice the demodulator rate; `IQ_FREQUENCY` = `freq` - Fs/4; key `ifshift=auto|on|off`). Harness: srctest 116 checks and streamtest 66, under ASan/UBSan and TSan. cpp-expert review: no bugs; its notes (the shift-off warning moved to the end of `configure_session()` and printed with control only, a reset of that flag, a clearer comment) were applied.

Server D was running at a base rate of 768000 Hz for this test, so the plan's check that a 384000 Hz server is unchanged (plan section 7.2, item 1) was not possible; the harness covers it. FM 82.5 MHz, int16, 20 s each, one run after another:

| Build | `ifshift` | IQ rate | IQ center | Stereo | IF level | ppm (last) | Warnings |
|---|---|---|---|---|---|---|---|
| before (`0ce5985` code) | - | 384000 Hz (decimation 1) | 82500000 Hz | yes | -17.2 dB | -0.578 | "the server delivers about 424825 Hz, expected 384000 Hz" |
| new | `auto` (shift on) | 768000 Hz (decimation 0) | 82308000 Hz | yes | -16.6 dB | -0.646 | none |
| new | `off` | 384000 Hz (decimation 1) | 82500000 Hz | yes | -17.2 dB | -0.573 | DC spike warning at startup (device center 0 Hz from the station) |

All runs had 0 dropped blocks and samples. The rate warning of the first run did not repeat in the `ifshift=off` run at the same decimation; it is probably a burst at the start of the stream, not related to this change. The audio levels of the runs cannot be compared, because the program material differs between runs. Whether the HF+ IQ stream at 768000 Hz has a DC spike at all (plan section 8.2, item 1) needed an IQ capture; done on 2026-12-10: no spike (see below).

The user then set server D back to a base rate of 384000 Hz (plan section 7.2, item 1), and the runs were repeated (FM 82.5 MHz 20 s, AM 810 kHz 15 s):

| Build | Mode, `ifshift` | IQ rate | IQ center | Result |
|---|---|---|---|---|
| before (`0ce5985` code) | FM | 384000 Hz (decimation 0) | 82500000 Hz | stereo, IF -16.3 dB, ppm -0.611, no warning |
| new | FM, `auto` | 384000 Hz (decimation 0) | 82500000 Hz | stereo, IF -16.7 dB, ppm -0.593, no warning; new line "low-IF server (base rate 384000 Hz); Fs/4 shift off" |
| new | FM, `on` | - | - | configure error: "ifshift=on needs an IQ rate of at least 768000 Hz", with the valid rates; exit 1 |
| new | AM, `auto` | 48000 Hz (decimation 3) | 810000 Hz | IF -43.6 dB, AGC +43.2 dB, audio RMS -17.61 dB |
| new | AM, `on` | 96000 Hz (decimation 2) | 786000 Hz | IF -43.5 dB, AGC +43.4 dB, audio RMS -17.66 dB |

All runs had 0 dropped blocks and samples. A low-IF server is unchanged apart from the new startup line, and the forced shift on a low-IF server (`ifshift=on` in AM) decodes the same as without it.

### 2026-12-10: server D at 768000 Hz: the shift against a local HF+, device center, IQ spectrum, out-of-range IQ center

The user set server D (HF+) to a base rate of 768000 Hz (`MaximumBandwidth` 660000, B = 330000; window with control 330000 to 1699670000 Hz) and raised its maximum number of clients from 1 to 5. The local Airspy HF+ on the client machine reports firmware R6.0.1-CD. Binary: `build/` at `4182412` (`1e704df` differs in documents only). Plan: `doc/spyserver-zeroif-design.md`, section 7.2.

**The shift against a local HF+ (plan 7.2, item 2).** FM 82.5 MHz, both runs at the same time for 30 s: `-t spyserver -c freq=82500000` (automatic: decimation 0, int16, `ifshift=auto`) and `-t airspyhf -c freq=82500000,srate=768000`. Both tuned the device to 82308000 Hz (IF decimation 2). Medians after the first 4 status lines; `sox stats` on the WAV files from 5 s to 25 s:

| | SpyServer, shift on | Direct HF+, 768000 Hz |
|---|---|---|
| IF level | -16.0 dB | -14.1 dB |
| AF level | -12.3 dB | -12.4 dB |
| ppm (last) | -0.602 | -0.307 |
| Stereo | yes | yes |
| Audio RMS, left / right / both | -20.17 / -20.11 / -20.24 dB | -20.16 / -20.09 / -20.24 dB |
| Audio peak, left / right | -5.51 / -5.56 dB | -5.51 / -5.53 dB |
| Dropped blocks / samples | 0 / 23040 | 0 / 0 |

The audio agrees within 0.03 dB. The IF level and ppm differ because the devices, antennas, gain and clocks differ (as in the 384000 Hz comparison of 2026-12-09). The SpyServer run lost 3 IQ messages at the start (one sequence gap, queue maximum 33 blocks) and then warned "the server delivers about 849605 Hz, expected 768000 Hz". Two more SpyServer runs alone (20 s each) had no gap and no warning; the loss probably came from starting both decoders at the same moment.

**Device center at decimation 1 and 2 (plan 7.2, item 3).** airspy-fmradion held control for 16 s; after 6 s a second client (`probe`) connected for 1 s. Both clients' CLIENT_SYNC messages reported:

| Mode, decimation | IQ rate | Requested IQ center (`freq` - Fs/4) | Device center | IQ center |
|---|---|---|---|---|
| FM, 0 | 768000 Hz | 82308000 Hz | 82308000 Hz | 82308000 Hz |
| NBFM, 1 | 384000 Hz | 82404000 Hz | 82404000 Hz | 82404000 Hz |
| NBFM, 2 | 192000 Hz | 82452000 Hz | 82452000 Hz | 82452000 Hz |

With control, the device center equals the requested IQ center at decimations 0 to 2 (away from the ends of the frequency range; see the last part of this section). No DC spike warning was printed (HF+).

**IQ spectrum at 768000 Hz (DC spike check).** A capture tool (`work/spyserver-harness/iqcap.cpp`) took 3.5 s of float IQ from server D at decimation 0; `airspyhf_rx -a 768000` took the same from the local HF+. A spectrum tool (`work/spyserver-harness/iqspec.cpp`) averaged about 275 Hann-windowed 8192-point FFTs (93.8 Hz bins, first 0.5 s skipped) and compared the bins at DC and at plus or minus 5 kHz with the median floor within plus or minus 20 kHz. First at three frequencies in the FM band, then, at the user's request, at three quiet frequencies outside it:

| IQ center | Source | Floor (dB/bin) | Max at DC | Max at +5 kHz | Max at -5 kHz |
|---|---|---|---|---|---|
| 82.308 MHz | server D | -110.7 | +0.0 | +3.4 | +0.1 |
| | local HF+ | -114.8 | +0.3 | +1.1 | +0.3 |
| 81.0 MHz | server D | -116.4 | +3.8 | +2.9 | +0.2 |
| | local HF+ | -115.1 | +0.7 | +0.4 | +0.3 |
| 83.7 MHz | server D | -108.8 | +4.4 | +1.1 | +3.1 |
| | local HF+ | -115.6 | +2.4 | +3.2 | -0.6 |
| 105 MHz | server D | -111.7 | +1.1 | +1.2 | +0.0 |
| | local HF+ | -121.5 | +0.5 | +2.9 | +0.3 |
| 106 MHz | server D | -113.6 | +0.4 | +2.0 | +0.6 |
| | local HF+ | -121.3 | +0.6 | +2.7 | +0.3 |
| 107 MHz | server D | -114.0 | +0.6 | +2.1 | +0.4 |
| | local HF+ | -121.1 | +0.7 | +2.4 | +0.1 |

Values are dB over the floor, the largest of the 7 bins around each point. As a scale check, the FM station at +192 kHz in the 82.308 MHz capture was 81 dB over the floor.

Observations:

- Neither source has a DC spike at 768000 Hz. At the quiet frequencies the DC bins are within about 1 dB of the floor; the mean of the samples is -137 to -156 dBFS. The bumps of 3 to 4 dB near DC at 81.0 and 83.7 MHz (server D) are spread over several bins and did not appear at the quiet frequencies; they are probably weak signals in the FM band.
- Both sources show a bump of 2 to 3 dB at +5 kHz at every quiet frequency, largest in the 4969 Hz bin. This agrees with libairspyhf at zero-IF rates: it tunes the device 5 kHz above the request and rotates the signal back, after its DC removal, so what remains of the hardware DC appears at +5 kHz. The residue is about -118 dB per bin on the local unit, far below any signal to be decoded.
- So SpyServer delivers the HF+ IQ stream after libairspyhf's DC removal, and on an HF+ server the Fs/4 shift avoids no spike. The noise floor of server D was 7 to 10 dB above the local unit's (different units, antennas and gain).

**IQ center outside the range (remaining-test item 3a, raw probe on server D).** `iqcap` held control and requested an IQ center outside the window for 8 s; after 3 s a second client (`probe`) connected and reported the device and IQ centers:

| Requested IQ center, decimation | Device center | IQ center | Response |
|---|---|---|---|
| 200000 Hz, 0 | 100000000 Hz | 100000000 Hz | ignored without notice; streaming went on at the previous center |
| 329999 Hz, 0 | 100000000 Hz | 100000000 Hz | ignored |
| 330000 Hz, 0 (the minimum) | 330000 Hz | 330000 Hz | accepted |
| 1699700000 Hz, 0 (above the maximum) | 100000000 Hz | 100000000 Hz | ignored |
| 50000 Hz, 3 (window 41250 to 1699958750 Hz) | 330000 Hz | 50000 Hz | accepted; device center held at its minimum |

Observations:

- The 635000 Hz lower limit seen on server C at decimation 0 is `MaximumBandwidth` / 2, as on server D (330000 Hz at 768000 Hz). The limit is inclusive.
- An IQ center outside the window is neither clamped nor reported: no CLIENT_SYNC, no close, and the stream continues at the previous center. airspy-fmradion checks `freq` against the window before sending it, so it does not run into this.
- Near the ends of the range, the device center stays inside the device's own limits (B from each end) and the IQ center is offset from it inside the device band, so "device center = IQ center with control" does not hold there. For the zero-IF rule this matters only for RTL-SDR, whose range starts at about 24 MHz, far from such an end.

### 2026-12-10: local HF+: 768000 Hz with the shift against 384000 Hz low IF

The user asked how much FM recordings with the Fs/4 shift (768000 Hz, zero IF) and without it (384000 Hz, low IF) differ, measured on the local HF+ (firmware R6.0.1-CD, which accepts 384000 Hz and treats it as low IF: no "device tuned for" line). `-t airspyhf -c freq=F,srate=R -v -W`, 20 s per run, the two rates alternated twice per station (768000, 384000, 768000, 384000), on 82.5, 89.7 and 90.5 MHz. All 12 runs were stereo with no dropped blocks or samples. A WAV tool (`work/spyserver-harness/wavstat.cpp`) analyzed each file after the first 3 s: RMS of M = (L+R)/2 and S = (L-R)/2, and band levels over 2048-sample frames. The 5th percentile of the frame levels in a high band approximates the noise floor in quiet passages.

| Run (MHz, rate, repeat) | IF (median) | Pilot (median) | RMS M | RMS S | S, 10-15 kHz, p5 | M, 10-15 kHz, p5 |
|---|---|---|---|---|---|---|
| 82.5, 768000, 1 | -16.4 dB | 0.1029 | -19.38 | -31.27 | -61.2 | -59.4 |
| 82.5, 384000, 1 | -16.8 dB | 0.1026 | -20.14 | -32.46 | -61.4 | -59.3 |
| 82.5, 768000, 2 | -16.6 dB | 0.1068 | -26.16 | -41.04 | -86.2 | -86.7 |
| 82.5, 384000, 2 | -16.9 dB | 0.1049 | -24.97 | -63.56 | -86.3 | -83.4 |
| 89.7, 768000, 1 | -31.1 dB | 0.0950 | -16.53 | -22.27 | -51.3 | -47.3 |
| 89.7, 384000, 1 | -31.5 dB | 0.0949 | -16.85 | -21.92 | -51.4 | -46.6 |
| 89.7, 768000, 2 | -31.1 dB | 0.0949 | -17.05 | -22.94 | -53.3 | -46.8 |
| 89.7, 384000, 2 | -31.4 dB | 0.0951 | -16.46 | -22.58 | -51.2 | -46.9 |
| 90.5, 768000, 1 | -26.3 dB | 0.1025 | -19.05 | -30.91 | -78.2 | -78.9 |
| 90.5, 384000, 1 | -26.7 dB | 0.1026 | -18.50 | -32.16 | -75.7 | -76.6 |
| 90.5, 768000, 2 | -26.3 dB | 0.1030 | -18.65 | -31.73 | -74.5 | -75.7 |
| 90.5, 384000, 2 | -26.6 dB | 0.1022 | -18.70 | -31.33 | -75.4 | -76.0 |

Audio levels are in dBFS.

Observations:

- No difference beyond the run-to-run variation of the program material. The noise estimates agree where the program allows a comparison: 82.5 MHz repeat 2 had quiet passages at both rates (S, 10-15 kHz: -86.2 against -86.3 dBFS), and 89.7 MHz gives -51.3 and -53.3 against -51.4 and -51.2 dBFS. Large differences, such as the S level of 82.5 MHz repeat 2 (-41.04 against -63.56 dBFS), come from the program (a mono passage), not from the rate.
- The IF level is 0.3 to 0.4 dB higher at 768000 Hz at every station; the pilot level is the same.
- Decoding takes 0.5 ms per 5.3 ms block at 768000 Hz (about 9 percent of real time) and 0.7 ms per 10.7 ms block at 384000 Hz (about 7 percent).
- The ppm values of 20 s runs had not settled (from -0.82 to +1.44 at 89.7 MHz), so they were not compared.
- Limits: the runs were one after another, so the program material differs; distortion and stereo separation were not measured.

Together with the IQ spectrum above, this shows no benefit of the Fs/4 shift on an HF+ at 768000 Hz: libairspyhf already removes the DC. The shift doubles the IQ rate (and the network rate on a SpyServer) and costs more CPU. Whether to treat HF+ servers as low IF (no automatic shift and no DC spike warning, with the zero-IF rule kept for RTL-SDR and unknown device types) is for the user to decide; see `doc/spyserver-zeroif-design.md`, section 10.

### 2026-12-10: local HF+: AM at 768000 Hz with the shift against 384000 Hz low IF

The same comparison as the previous entry, in AM, at the user's request: `-m am -f wide -t airspyhf -c freq=F,srate=R -v -W` (filter plus or minus 9 kHz), 20 s per run, the two rates alternated twice per station (768000, 384000, 768000, 384000), on 594, 810, 954 and 1134 kHz and 6055 kHz. At 768000 Hz the device was tuned 192000 Hz below each station (IF decimation 16); at 384000 Hz it was low IF (IF decimation 8). Both rates demodulated at 48000 Hz. All 20 runs had no dropped blocks or samples. AM writes mono WAV files; `wavstat` was extended to read them. Levels are medians after the AGC settles (status lines after the 15th); audio bands are from the WAV files after the first 3 s, as the median and 5th percentile (p5) over 2048-sample frames. The p5 values come from quiet passages and approximate the noise floor.

| Station | IF (dB), runs 768k / 384k / 768k / 384k | Audio RMS (dBFS) | 5-10 kHz p5 (dBFS) | 10-15 kHz p5 (dBFS) |
|---|---|---|---|---|
| 594 kHz | -59.7 / -59.4 / -59.8 / -59.4 | -20.48 / -20.57 / -20.67 / -20.75 | -57.9 / -58.0 / -57.4 / -58.0 | -103.9 / -104.0 / -103.3 / -104.8 |
| 810 kHz | -38.2 / -37.2 / -38.0 / -39.0 | -17.72 / -17.83 / -17.53 / -18.13 | -44.8 / -42.5 / -40.1 / -44.0 | -106.4 / -105.3 / -104.2 / -105.1 |
| 954 kHz | -34.6 / -34.2 / -34.8 / -34.2 | -21.49 / -20.58 / -21.63 / -21.50 | -73.5 / -71.7 / -74.5 / -74.5 | -108.4 / -108.5 / -108.4 / -108.5 |
| 1134 kHz | -59.0 / -58.5 / -58.9 / -58.2 | -20.05 / -20.08 / -19.87 / -19.44 | -55.3 / -54.9 / -54.3 / -52.8 | -98.8 / -98.1 / -98.3 / -98.3 |
| 6055 kHz | -50.1 / -54.8 / -57.0 / -61.9 | -19.41 / -20.32 / -20.32 / -21.01 | -65.9 / -63.1 / -60.4 / -61.6 | -107.9 / -107.2 / -105.4 / -105.8 |

Observations:

- No difference beyond the variation of the program material and the propagation. The noise estimates in 5-10 kHz agree within the run-to-run spread at every station (594 kHz: -57.9 and -57.4 dBFS at 768000 Hz against -58.0 and -58.0 dBFS at 384000 Hz). Outside the audio filter (10-15 kHz) the levels agree within 1.5 dB.
- The audio RMS agrees within about 1 dB, with no pattern by rate; the AGC follows the IF level.
- The IF level on medium wave was 0.3 to 0.7 dB lower at 768000 Hz at 594, 954 and 1134 kHz, with no consistent sign at 810 kHz (in FM it was 0.3 to 0.4 dB higher at 768000 Hz). A small level offset between the two paths, not a quality difference.
- 6055 kHz was fading: the IF level fell from about -50 to -62 dB over the four runs and moved by 8 to 25 dB within each run, so its levels cannot be compared. Its noise estimates are similar at both rates.
- Decoding took about 2 percent of real time at both rates (0.1 ms per 5.3 ms block at 768000 Hz, 0.2 ms per 10.7 ms block at 384000 Hz).
- Limits: the runs were one after another; distortion was not measured and the recordings were not listened to.

This extends the FM result to AM, on medium wave and at 6055 kHz: the Fs/4 shift at 768000 Hz gives no measurable benefit on an HF+ over 384000 Hz low IF.

### 2026-12-10: server D at 768000 Hz: AM with `ifshift=on` against `ifshift=off`

At the user's request, the AM comparison of the previous entry through server D (HF+, base rate 768000 Hz): `-m am -f wide -t spyserver -c freq=F,ifshift=on|off -v -W`, int16, automatic rate choice, 20 s per run, `on` and `off` alternated twice per station on 594, 810, 954 and 1134 kHz and 6055 kHz. All 20 runs had no dropped blocks or samples and no sequence gaps.

| | `ifshift=on` | `ifshift=off` |
|---|---|---|
| IQ rate | 96000 Hz (decimation 3) | 48000 Hz (decimation 4) |
| IQ center | station - 24000 Hz | station |
| Server's +5 kHz residue | 19 kHz below the carrier, outside the filter | 5 kHz from the carrier, inside the filter |
| Startup warning | none | "the device center is 0 Hz from the station frequency ...; its DC spike falls inside the audio passband" |
| Decoding | 0.1 ms per 10.7 ms block | 0.2 ms per 21.3 ms block (both about 1 percent of real time) |
| Network rate (int16) | about 3.1 Mbit/s | about 1.5 Mbit/s |

Levels are medians after the AGC settles; band values are the 5th percentile (p5) over 2048-sample frames of the WAV files after the first 3 s, in dBFS. The last column is a new `wavstat` check for a steady narrow line near 5 kHz: the 10th percentile over 4096-sample frames of each 11.7 Hz bin, and the largest bin in 4800 to 5200 Hz relative to the median of that percentile in 4000 to 4700 Hz and 5300 to 6000 Hz.

| Station, run | IF (dB), on / off | Audio RMS, on / off | 5-10 kHz p5, on / off | 5 kHz line, on / off |
|---|---|---|---|---|
| 594 kHz, 1 | -62.6 / -62.3 | -18.00 / -18.65 | -36.1 / -36.9 | +2.5 / +4.8 dB |
| 594 kHz, 2 | -62.9 / -62.6 | -18.07 / -18.51 | -36.6 / -36.4 | +3.5 / +3.5 dB |
| 810 kHz, 1 | -45.1 / -44.8 | -17.51 / -17.58 | -48.7 / -48.4 | +1.7 / +3.8 dB |
| 810 kHz, 2 | -45.1 / -44.8 | -17.55 / -17.58 | -47.4 / -49.9 | +2.8 / +2.2 dB |
| 954 kHz, 1 | -49.1 / -49.0 | -21.59 / -21.78 | -51.1 / -51.0 | +15.0 / +13.5 dB (4969 Hz) |
| 954 kHz, 2 | -49.5 / -49.3 | -21.93 / -20.68 | -50.5 / -50.2 | +14.3 / +11.1 dB (4969 Hz) |
| 1134 kHz, 1 | -63.3 / -63.0 | -20.55 / -20.65 | -38.8 / -39.0 | +1.6 / +1.5 dB |
| 1134 kHz, 2 | -62.9 / -62.8 | -20.51 / -20.43 | -39.2 / -39.2 | +2.5 / +2.7 dB |
| 6055 kHz, 1 | -53.5 / -52.9 | -19.81 / -19.91 | -45.6 / -44.1 | +1.4 / +2.1 dB |
| 6055 kHz, 2 | -50.0 / -54.9 | -19.71 / -18.71 | -47.7 / -41.8 | +1.8 / +1.4 dB |

Observations:

- No difference between `on` and `off` beyond the variation of the program material and the propagation. The IF level agrees within 0.6 dB on medium wave; the audio RMS within 0.7 dB except 954 kHz run 2 (program); the noise estimates within the run-to-run spread, except 6055 kHz run 2, where the signal had faded.
- The server's +5 kHz residue does not show in the `off` runs: their 5 kHz line values are within the spread between repeats of the `on` runs. The estimate in `doc/spyserver-zeroif-design.md`, section 10.2, predicts about +2 dB per 11.7 Hz bin over the receiver noise; on medium wave the audio floor is far above the receiver noise (10-15 kHz p5 at 594 kHz: -58 dBFS through server D, against -104 dBFS on the local unit), so such a line is buried.
- The line at 4969 Hz on 954 kHz belongs to the station: it is as strong with `on`, where the residue cannot reach the audio, and it also appears in the local recordings at both 768000 and 384000 Hz. The local recordings show station-specific lines near 5 kHz at both rates (about 4.81 kHz on 594 kHz, 4.97 kHz on 954 kHz, 4.98 kHz on 6055 kHz).
- With `ifshift=off` the startup DC spike warning was printed on every run. The IQ captures of the previous entries found no spike on this HF+, so the warning is a false alarm here.
- Through server D, the 10-15 kHz p5 at 594 and 1134 kHz (IF about -63 dB) was -58 to -62 dBFS with both settings, against below -98 dBFS on the local unit. It follows the low IF level and is probably noise mixing with itself in the envelope detector at low CNR; it is not related to the shift.
- Limits: one server; runs one after another; nothing was listened to. The comparison also changes the IQ rate (96000 against 48000 Hz), as the automatic choice does.

### 2026-12-10: server D at 768000 Hz: FM with `ifshift=on` against `ifshift=off`

At the user's request, the same comparison in FM: `-t spyserver -c freq=F,ifshift=on|off -v -W`, int16, automatic rate choice, 20 s per run, `on` and `off` alternated twice per station on 80.0, 81.3, 82.5, 89.7 and 90.5 MHz. All 20 runs were stereo, with no dropped blocks or samples and no sequence gaps.

| | `ifshift=on` | `ifshift=off` |
|---|---|---|
| IQ rate | 768000 Hz (decimation 0) | 384000 Hz (decimation 1) |
| IQ center | station - 192000 Hz | station |
| Server's +5 kHz residue | 187 kHz below the carrier | 5 kHz from the carrier |
| Startup warning | none | the DC spike warning (device center 0 Hz from the station) |
| Decoding | 0.5 ms per 5.3 ms block | 0.4 ms per 5.3 ms block |
| Network rate (int16) | about 24.6 Mbit/s | about 12.3 Mbit/s |

IF and pilot levels are medians after the first 5 status lines. The noise estimate is the 5th percentile (p5) over 2048-sample frames of S = (L-R)/2 in 5 to 10 kHz, from the WAV files after the first 3 s, in dBFS. The 5 kHz line check is the `wavstat` check of the previous entry (per-bin 10th percentile of M, 11.7 Hz bins).

| Station | IF (dB), on 1, on 2 / off 1, off 2 | Pilot, on / off | S 5-10 kHz p5, on 1, on 2 / off 1, off 2 | 5 kHz line, on 1, on 2 / off 1, off 2 |
|---|---|---|---|---|
| 80.0 MHz | -15.3, -15.4 / -14.1, -14.1 | 0.090 / 0.089 | -71.2, -81.4 / -69.7, -55.2 | +6.3, +4.2 / +3.0, +3.4 dB |
| 81.3 MHz | -13.9, -13.9 / -14.3, -14.3 | 0.106 / 0.106 | -83.7, -80.1 / -85.1, -61.9 | +3.9, +1.2 / +3.0, +2.1 dB |
| 82.5 MHz | -16.4, -16.4 / -16.8, -16.7 | 0.110 / 0.106 | -84.7, -84.7 / -84.5, -82.6 | +1.4, +2.1 / +1.7, +3.0 dB |
| 89.7 MHz | -20.0, -19.8 / -20.5, -20.4 | 0.093 / 0.092 | -56.1, -80.2 / -57.3, -70.6 | +1.8, +3.1 / +2.6, +2.2 dB |
| 90.5 MHz | -13.8, -13.9 / -13.7, -13.5 | 0.103 / 0.102 | -83.0, -79.1 / -83.7, -66.3 | +2.4, +1.8 / +0.5, +3.3 dB |

Observations:

- No difference beyond the variation of the program material. Where both settings caught quiet passages, the noise estimates agree within about 1 dB: 82.5 MHz run 1 (S-M about -34 dB in both), S 5-10 kHz -84.7 against -84.5 dBFS, S 10-15 kHz -87.4 against -87.8 dBFS, M 10-15 kHz -89.1 against -89.4 dBFS; 81.3 MHz run 1, -83.7 against -85.1 dBFS; 90.5 MHz run 1, -83.0 against -83.7 dBFS. Large spreads, such as 80.0 MHz run 2 (-81.4 against -55.2 dBFS), come from the program, as do the audio RMS and S-M values.
- No line from the +5 kHz residue with `off`: the `off` values (+0.5 to +3.4 dB) are no larger than the `on` values (+1.2 to +6.3 dB), also in the quietest `off` runs, whose percentile floor reached -126 dBFS (81.3 MHz) and -128 dBFS (90.5 MHz), near the 16-bit quantization floor (+3.0 dB at 5004 Hz and +0.5 dB at 4828 Hz, not at 4969 Hz). On these strong stations the audio hiss from the receiver noise is probably at or below the 16-bit floor, and the residue is about at that hiss level in a 100 Hz band (estimate in `doc/spyserver-zeroif-design.md`, section 10.2), so it cannot show.
- The IF level differs by 0.2 to 1.2 dB between the settings, with a sign that is consistent per station but not the same at every station (`off` higher at 80.0 and 90.5 MHz, `on` higher at 81.3, 82.5 and 89.7 MHz): small level offsets between the two IQ rate paths, not a quality difference. The pilot level agrees within 0.3 dB.
- With `off` the startup DC spike warning was printed on every run, a false alarm on this HF+, as in AM.
- Limits: one server; runs one after another; distortion and stereo separation were not measured; nothing was listened to.

### 2026-12-10: startup 5 kHz tone with `ifshift=off` (AM through server D) and the startup transient of a local HF+

The user heard a short tone of about 5 kHz at the start of AM 6055 kHz (`-f wide`) through server D at 768000 Hz with `ifshift=off`, and not with `ifshift=on`. The earlier analyses skipped the first 3 s of each recording, so they missed it. A new tool, `work/spyserver-harness/wavtone.cpp`, prints for each frame of a WAV file the strongest bin within a range around a given frequency and its excess over the bins 4 to 8 times that range away.

**Through server D (AM 6055 kHz).** Three 7 s runs with each setting, alternated (`off` at 48000 Hz with the IQ center at the station, `on` at 96000 Hz with the IQ center 24 kHz below), first 5 s analyzed with 21 ms frames (47 Hz bins):

| | `ifshift=off`, runs 1 to 3 | `ifshift=on`, runs 1 to 3 |
|---|---|---|
| Line near 5 kHz in the first 0.15 s | yes, 4969 to 5016 Hz | no |
| Largest excess over the neighboring bins | +43.5, +43.7, +40.3 dB | +10.8, +8.3, +10.9 dB (program, at random frequencies) |
| Level of the line | -58 to -86 dBFS, largest at 0 and 0.085 s | - |
| End | 0.13 to 0.15 s; afterwards +1 to +7 dB, as in the rest of the recording | - |

With 85 ms frames the line measures 4992 Hz. It is audible at that level because it comes while the AM AGC is still raising the gain: the audio around it is at -55 to -70 dBFS, against about -20 dBFS once the program comes up.

The start of the earlier recordings, checked the same way (first 0.3 s):

- AM through server D (previous entries, 594 to 6055 kHz): all 10 `off` runs have the line at 5016 Hz within the first 0.1 s, 33 to 44 dB over the neighboring bins; the 10 `on` runs peak at +8 to +14 dB at random frequencies.
- FM through server D: no consistent line with either setting; the peaks of the first 0.3 s are at random frequencies, alike for `on` and `off`.
- Local HF+ in AM (768000 Hz with the shift, 384000 Hz low IF): no line at the start.

**Local HF+ IQ at the start of streaming (6055 kHz).** To see the cause in the IQ stream, `airspyhf_rx -f 6.055 -a R` took 2 s of IQ three times at each zero-IF rate of the HF+ (firmware R6.0.1-CD), each run a fresh open and tune, so the station is at the IQ center as with `ifshift=off`. `airspyhf_rx` accepted 1024000 and 1475000 Hz (measured 1.0240 and 1.4750 MS/s), although its help text says only 768 kS/s is supported. A new tool, `work/spyserver-harness/iqtone.cpp`, prints for each frame of an IQ file the strongest bin near a signed offset (here +5 kHz) and the level of the DC bin. Frames of about 10 ms; levels relative to a full-scale complex tone:

| Rate | Start level at +5 kHz | Decay | Time constant, measured / 1/(1e-4 x Fs) | Second burst | Last frame above -85 dB | Level after 0.3 s |
|---|---|---|---|---|---|---|
| 768000 Hz | -25.4 to -25.5 dB | 7.15 dB per 10.67 ms | 13.0 / 13.0 ms | 0.096 s, -28.7 to -29.0 dB | 0.18 to 0.20 s | -101.6 to -102.7 dB |
| 1024000 Hz | -24.9 to -25.2 dB | 7.05 to 7.15 dB per 8.00 ms | 9.7 to 9.9 / 9.8 ms | 0.096 s, -26.9 to -27.4 dB | 0.168 s | -99.9 to -102.0 dB |
| 1475000 Hz | -29.3 to -29.4 dB | 14.3 to 14.45 dB per 11.11 ms | 6.7 / 6.8 ms | 0.089 s, -28.0 to -28.6 dB | 0.133 s | -98.9 to -103.1 dB |

Observations:

- At every zero-IF rate a component appears at +5 kHz (the bin nearest 5000 Hz) when streaming starts, 15 to 35 dB stronger than the station's carrier at DC (-42 to -64 dB). It decays exponentially with the time constant of libairspyhf's DC removal at zero-IF rates (a rate of 1e-4 per sample): libairspyhf tunes the device 5 kHz above the request and rotates the signal back, so the hardware DC appears at +5 kHz until the DC filter has converged.
- A second step comes about 0.09 to 0.1 s after the start at all three rates, independent of the sample rate, and decays the same way. It is probably an event in the device, such as a gain step; the IQ data do not show its cause. It sets most of the total duration, 0.13 to 0.2 s (shorter at higher rates).
- The three captures at each rate agree within 0.5 dB at the start and within 0.15 dB per frame in the decay.
- Through server D the same mechanism follows a retune: when the client takes control, the server retunes its HF+ from its own center (100 MHz) to the requested frequency, the hardware DC offset changes, and the DC filter catches up. With `ifshift=off` the station is at the IQ center, so the error is 5 kHz from the carrier and AM envelope detection turns it into the short tone; with `ifshift=on` it is 19 kHz from the carrier, outside the AM filter. This part is inferred: the server's own IQ after a retune was not captured, and the local captures are fresh starts, not retunes. In FM a beat of this length does not show against a strong carrier.
- The local airspy-fmradion is protected at both rates: at 768000 Hz by the Fs/4 shift, and at 384000 Hz because libairspyhf applies neither the DC removal nor the 5 kHz offset at low-IF rates.
- So the Fs/4 shift does have an effect on an HF+ at a zero-IF rate, which the steady-state comparisons did not show: it keeps this startup (and retune) transient out of the AM audio. See `doc/spyserver-zeroif-design.md`, section 10.2.

### 2026-12-10: no Fs/4 shift by default for HF+ servers

Decided by the user after the tests above: an Airspy HF+ server gets no Fs/4 shift by default at any base rate (`ifshift=auto` is off for `DeviceType::AirspyHF`), and no DC spike warning; `ifshift=on` still forces the shift. RTL-SDR servers and servers of unknown device types at 768000 Hz and higher keep the shift by default; R2 and Mini servers are unchanged (no shift). The local `AirspyHFSource` is unchanged: it applies the shift at zero-IF rates, and the user can choose a low-IF rate instead. Plan and results: `doc/spyserver-zeroif-design.md`, section 11.

Code: a new `auto_shift_server()` (zero IF and not HF+) decides the shift for `ifshift=auto` and which servers `warn_dc_spike()` checks; the startup line for a zero-IF HF+ server without the shift reads "SpyServer: zero-IF server (base rate 768000 Hz); Fs/4 shift off (Airspy HF+: no shift by default; ifshift=on enables it)". cpp-expert review: no bugs; four text and cleanup notes applied. Harness: `srctest` 130 checks, `streamtest` 69, passing under ASan/UBSan and TSan.

Server D (HF+, base rate 768000 Hz), with the scratch build:

- FM 82.5 MHz, default: 384000 Hz (decimation 1), IQ center `freq`, stereo, no warning, `SDRdrop=0`. With `ifshift=on`: 768000 Hz, IQ center 82308000 Hz, stereo, no warning.
- AM `-f wide`, default: 48000 Hz (decimation 4), IQ center `freq`, no warning; 6055 and 954 kHz decode. The 5 kHz startup tone is there in the first 0.17 s (+28 to +31 dB over the neighboring bins), as with `ifshift=off` before. With `ifshift=on` at 954 kHz: 96000 Hz, IQ center 930000 Hz, no line at the start.
- After the review changes, FM 82.5 MHz with the default and with `ifshift=off`: the new startup line in both, no warning.

### 2026-12-11: server D as an RTL-SDR (1536000 Hz, uint8 forced)

Server D ran an RTL-SDR with `device_sample_rate = 1536000`, `force_8bit = 1` and `initial_gain = 7` (settings reported by the user); control allowed, protocol 2.0.1922. Scratch build of `e9e2178`; no local RTL-SDR for comparison. Full results: `doc/spyserver-zeroif-design.md`, section 13.

- Startup: "format uint8 (forced by the server)"; `format=int16` gives the forced-format warning. FM with `ifshift=auto`: 768000 Hz (decimation 1), IQ center `freq` - 192000; `ifshift=off`: 384000 Hz with the DC spike warning at startup. AM: 96000 Hz (decimation 4), IQ center `freq` - 24000; `ifshift=off`: 48000 Hz. `srate=list` offers decimations 0 to 8 and prints them as "ERROR: configuration: ..." with exit status 1 (existing behavior).
- Device center = IQ center with control, read by a second client at decimations 1, 2 and 4: no server-side offset.
- IQ spectrum (`iqcap`): no DC spike; the 0 Hz bin is 3 to 4.5 dB below its neighbors, so the server removes DC. The noise floor rises away from the center, more at lower IQ rates: +3.6 dB at 150-250 kHz at 768000 Hz, +9 dB at 20-48 kHz at 96000 Hz; this matches the server's uint8 conversion with first-order error feedback, which shapes the quantization noise toward the band edges (see the next entries). With the shift the channel sits in that higher floor.
- FM 82.5 MHz, 30 s runs: all stereo, no loss. S was 1.5 to 3 dB lower with the shift than without (partly the higher IQ rate); ppm -1.91 against -1.75 with and without the shift (about 13 Hz; cause not confirmed). AM at 300 MHz (empty): with the shift the IF noise was 6.4 dB higher than without at the same rate.
- First real-server test of the DC spike warning without control: while `iqcap` held control at 82.5 MHz, airspy-fmradion warned at `freq` 82500000 (0 Hz) and 82504000 (4000 Hz) and not at 82550000.
- No loss at 12.3 Mb/s (uint8 at 768000 Hz).

Decided by the user: the shift stays on by default for RTL-SDR servers (an RTL-SDR needs about 900 kHz or more for full performance, and the weak-signal noise floor issue remains). The DC spike warning text ("its DC spike falls inside the audio passband") is harsher than needed and will be reworded later.

Reworded the same day in `ef9f311` ("SpyServerSource: soften the DC spike warnings", pushed), with the user's wording: "...; the DC spike may fall inside the audio passband" and "...; the Fs/4 shift is off and the DC spike may remain at the station frequency". Conditions unchanged; README and CHANGES.md updated; harness passes (srctest 133, streamtest 69, ASan/UBSan and TSan). Not yet seen on a real server (server D was an HF+ again).

### 2026-12-11: server D (HF+ at 384000 Hz): `IQ_DIGITAL_GAIN` against the IQ format

At the user's request ("try step 8 with server D"). `dgain=` is not implemented, so the tests used the `iqcap` harness with new optional FORMAT and DGAIN arguments (raw settings) and a new `iqfloor` tool (total level, peak, clip count, the 10th percentile of the averaged spectrum within +-20 kHz as the noise floor, and the strongest bin over it). Server D was an HF+ at 384000 Hz; AM rate 48000 Hz (decimation 3), gain index 10 set by the server.

Levels through airspy-fmradion (scratch build of `ef9f311`, int16, no digital gain): FM 82.5 MHz IF -17.5 dB; AM 6055 kHz IF -48.8 dB; AM 954 kHz IF -51.0 dB.

Two clients captured at the same moment, one in float without digital gain (control) and one in the format and gain under test (no control, same frequency and decimation), so that fading does not enter the comparison. 4.5 s of overlap each. Loss of signal-to-noise ratio against the float capture (carrier bin over the floor), or the floor excess on the noise-only frequency:

| Format, `IQ_DIGITAL_GAIN` | 6055 kHz | 954 kHz | 6500 kHz (noise only), floor excess | Peak (of 1.0) |
|---|---|---|---|---|
| int16, not sent | 0 dB (42.9 against 42.8) | - | 0 dB | 0.005-0.006 |
| int16, 20 | 0 dB (49.8 against 49.8) | - | 0 dB (floor +20.1 dB) | 0.06-0.08 |
| int16, 40 | 0 dB (50.1 against 50.1) | 0 dB (54.3 against 54.3) | - | 0.64-0.86 |
| uint8, not sent | 10.2 dB (38.7 against 48.9) | - | 4.0 dB | 0.008-0.016 |
| uint8, 20 | 2.6 dB (49.7 against 52.3) | - | 0.3 dB | 0.05-0.11 |
| uint8, 30 | 0.5 dB (50.2 against 50.7) | 1.0 dB (53.1 against 54.1) | - | 0.20-0.29 |
| uint8, 40 | 0 dB (48.8 against 48.8) | 0.1 dB (54.0 against 54.1) | - | 0.60-0.77 |

Single-client captures in sequence at 6500 kHz (noise only) agree: the int16 floor equals the float floor (-106.0 against -106.1 dBFS/Hz) and rises by 10 dB per 10 units; uint8 without gain is 4.2 dB above it, with 10 units 0.8 dB, with 20 units 0 dB. No capture clipped.

- int16 (the default) is limited by receiver noise at these levels; the digital gain only scales the signal and the noise together.
- uint8 puts these signals at about one LSB and loses up to 10 dB; 30 to 40 units of gain recover it, with little headroom left at 40 (peak 0.77).
- FM at -17.5 dB IF needs no gain in any format; about +17 units would bring int16 to full scale (2026-12-09), past which it wraps around.
- Not tested: whether the server caps the value, and the RTL-SDR server, whose forced uint8 may explain the floor that rose toward the band edges (`doc/spyserver-zeroif-design.md`, section 13.3).

Server behavior of `IQ_DIGITAL_GAIN` (SpyServer 2.0.1922; details in `doc/spyserver-protocol.md`, "Gain values"), and what it means for the results above:

- The gain is a signed whole-dB value applied to the client's samples before conversion to the stream format; default 0; no range check; no control needed. `-1` selects a per-message automatic gain (0 to 150 dB, the largest that keeps the peak at or below full scale); the applied gain is in the upper 16 bits of `MessageType`, which `SpyServerProtocol.h` already masks off (`type()`).
- uint8 clips at full scale; int16 and int24 wrap around (a sample past full scale changes sign); float is a pure multiplication. Float can therefore gain nothing in signal-to-noise ratio from the digital gain, and int24, with quantization 48 dB below int16, gains nothing at any level where int16 gains nothing. The 2026-12-09 note that int16 "clips" at 20 is corrected to "reaches full scale".
- The integer formats use first-order error feedback when rounding. This explains the RTL-SDR server's uint8 floor that rose toward the band edges (`doc/spyserver-zeroif-design.md`, section 13.3).
- Revised proposal: `dgain=auto` for uint8 only (send `-1`, divide each message by `10^(g/20)` from its header so that the AM AGC sees no level steps); a manual value only for the clipping formats; int16, int24 and float without digital gain.

**Decided by the user (2026-12-11): `dgain=` is not implemented for the time being.** The option keeps printing "WARNING: SpyServer: dgain= is not implemented; ignored".

### 2026-12-11: server D: `--realtime` with PortAudio playback (run by the user)

Remaining-test item 18 of the handoff list. The user ran, with server D named here instead of its address (an Airspy HF+ at 384000 Hz at the time, control allowed):

```
airspy-fmradion -L 8 --realtime --portaudio-prefill 20 --portaudio-prefill-adapt 40 \
  -m fm -E 36 -t spyserver -c host=<server D>,port=5555,freq=82500k -P -
```

FM broadcast at 82.5 MHz with the multipath filter (`-E 36`), PortAudio output at `-L 8` with prefill 20 and adaptive prefill 40, and the real-time thread policy. The user reported that the sound came out without issues. `freq=82500k` is accepted because the `freq` key takes a `k` suffix.

From the user's log (the serial number left out):

- Build: version 20261130-0, `dev`, commit `1e704df` with uncommitted changes. Output device: FiiO K7, `suggestedLatency` 8 ms, prefill 20 ms, adaptive prefill 40 ms.
- Source: "SpyServer: IQ rate 384000 Hz (384000 Hz / 2^0), format int16, block 2048 samples", gain index 10 set by the server, "low-IF server (base rate 384000 Hz); Fs/4 shift off", socket receive buffer 384000 bytes. IF rate 384000 Hz, audio decimation 8, multipath filter with 36 stages.
- Real-time setup: "realtime: SpyServer: policy on 1 thread(s) (source thread): constraint 5.333 ms (128000 abs), computation 2.667 ms (64000 abs), kernel values", then "realtime: kernel period 5.333 ms (128000 abs), computation 2.667 ms (64000 abs), constraint 5.333 ms (128000 abs), workgroup joined".
- Reception: stereo; IF -17.6 to -17.9 dB; ppm -0.6 after settling (-0.035 at the first status line). The run lasted about 2.4 s (444 decode blocks of 5.3 ms) and was stopped with Ctrl-C.
- Exit summary:
  - PortAudio: underflows 0 (+1 at start); ring fill max 36.2 of 42.7 ms, min 4.5 ms; device IO buffer 358 frames; prefill 20.0 ms.
  - DataBuffer queue 0, max 3, dropped blocks 0; SDR dropped samples 0.
  - Wake latency: n=223, max 65 us, none over 1 ms.
  - Backlog: 221 pulls, max age 1.5 ms; push gap max 11.0 ms, none over 3 periods.
  - Decode: 444 blocks, period 5.3 ms, mean 0.4 ms, max 3.2 ms, none over the period, 1 over the 2.7 ms computation value; "realtime policy held".
  - "SpyServer producer threads: time-constraint policy on 1, held at last check=1, lost=0, not checked=0".

So with the SpyServer source the time-constraint policy applies to its one receive thread and to the decode thread, which also joined its interval workgroup (`RealtimeThread`), and both kept their policy. The ring capacity at `-L 8` is 42.7 ms (2048 frames at 48 kHz), as predicted in section 3.2 of `doc/UNDERFLOW_RESEARCH_20261019.md`. The run was short; a longer run under load is still open.

### 2026-12-11: server D as an Airspy Mini

The user reconfigured server D as an Airspy Mini (device type "Airspy One", `MaximumSampleRate` 6000000 Hz, 11 decimation stages 0 to 10, int16, gain index 7 set by the server, control allowed) and asked for the Mini test (remaining-test item 2 of the latest list). Build: a scratch build of `427ec6e` with the warning text change of `ef9f311`. Details in `doc/spyserver-zeroif-design.md`, section 14.

- FM at 82.5 MHz: the automatic rate is 750000 Hz (stage 3, block 4096), no shift; `ifshift=on` picks 1500000 Hz with the IQ center at 82125000 Hz. Nine runs of 30 s, all stereo, 0 dropped blocks and samples; decode mean 0.7 ms (750000 Hz) and 0.8 ms (1500000 Hz) per 5.5 ms block.
- With the shift the S noise is 2.5 to 4 dB lower at 50-200 Hz and 1 to 2 dB lower at 200-1000 Hz; a control at 1500000 Hz without the shift falls between.
- IQ spectrum at 300 and 600 MHz: no spike at the IQ center; an 8 kHz comb at -168 to -216 kHz and +224 to +280 kHz (and -624 to -648 kHz at 1500000 Hz), -103 to -109 dBFS, plus a line at +36.8 kHz, all at the same offsets at both frequencies. The R2's lines at +-8 to +-40 kHz do not appear.
- No code change: Mini servers stay low IF with no shift by default.
- Follow-up runs the same day (section 14.4 of the zero-IF plan):
  - DC spike warnings: cannot appear on a Mini (low IF); `ifshift=off` in FM and AM printed none, and `ifshift=on,srate=750000` exited with the "ifshift=on needs an IQ rate of at least 768000 Hz" error. The new texts still need an RTL-SDR server.
  - `format=float`: 750000 Hz (48 Mb/s, receive buffer 1500000 bytes) and 1500000 Hz with the shift (96 Mb/s, 3000000 bytes), two runs of 30 s each, all stereo, 0 dropped blocks and samples, DataBuffer max 3.
  - AM at 300 MHz: 93750 Hz without and 187500 Hz with the shift (IQ center 299953125 Hz); audio noise spectra within 0.6 dB, IF median -87.8 and -88.9 dB.
  - A second client saw device center = IQ center (82500000 Hz, and 82125000 Hz with the shift); its window was +-2400000 Hz around the device center.

### 2026-12-11: kernel packet capture of a session (run by the user)

Remaining-test item "a kernel packet capture of the first exchange" (protocol item 15 had been done on 2026-12-09 with a `socat` relay, which shows only the TCP payload). The user ran `sudo tcpdump -i en0 -s 0 -Z "${USER}" -w <file> 'host <server D> and tcp port 5555'` and, in another terminal, airspy-fmradion in AM at 300 MHz with `-F /dev/null` for about 6 s, stopped with Ctrl-C. Server D was an Airspy HF+ at the time (384000 Hz, 7 stages, gain index 10, control allowed, protocol 2.0.1922). The build was not noted. The capture file held the server address and the device serial and was kept out of the repository; the numbers below were read from it with `tcpdump -r`.

- **TCP handshake:** round trip 0.46 ms. Client: MSS 1460, window scale 6, SACK, timestamps, ECN. Server: MSS 1460, window scale 10, ECN accepted.
- **HELLO** (27 bytes: protocol 2.0.1700 and "airspy-fmradion") in its own segment. The server answered 20.6 ms later with DEVICE_INFO (68 bytes) and CLIENT_SYNC (60 bytes, the 40-byte body with the tenth field of 1) in separate segments. CLIENT_SYNC: control 1, gain 10, device center = IQ center = 100 MHz, window 165000-1699835000 Hz.
- **Settings:** five 16-byte SET_SETTING commands, each in its own segment (`TCP_NODELAY`, `sfmbase/TcpClient.cpp`), within 0.27 ms: streaming mode IQ, IQ format int16, IQ decimation 3, IQ frequency 300000000, streaming enabled. The server answered with two CLIENT_SYNC messages within 0.3 ms; the second had the window of decimation 3 (20625 Hz from the band edges, 165000 / 8). Neither showed the new center, and no later CLIENT_SYNC came, as in the earlier relay capture.
- **First IQ message** 75 ms after STREAMING_ENABLED, 97 ms after the SYN.
- **Streaming (5.9 s):** 592 int16 messages (type 101, 1920-byte body, 480 samples = 10 ms at 48000 Hz), sequence 0 to 591 without a gap, every 10.00 ms on average and at most 10.74 ms. Each message went out as two segments (1448 + 492 bytes), not batched.
- **Receive window:** the client advertised 2059 x 64 = 128 KiB at connect and 4096 x 64 = 256 KiB after the receive buffer was set (256 KiB is the client's minimum, `min_receive_buffer`, since this rate needs less). It stayed at 4036 to 4096 units throughout, so the client kept up. The server's window was a constant 64 KiB.
- **Close:** at Ctrl-C the client sent STREAMING_ENABLED = 0 and FIN 0.13 ms later; the server acknowledged and sent its own FIN 1.5 ms later; the client acknowledged. No RST.
- The "bad cksum" marks on the client's packets come from checksum offload on the capturing Mac.

Result: no problem found. The item is done.

### 2026-12-11: server D (HF+): CW, WSPR, NBFM and weak AM

Remaining-test item "HF+ modes" (CW and WSPR; NBFM on a frequency with an active station; AM at a low level). Server D: Airspy HF+ at 384000 Hz, gain index 10, protocol 2.0.1922. Build: the scratch build of `427ec6e` with the change of `ef9f311`. Every run used int16 at 48000 Hz (decimation 3) unless noted, and no run dropped a block or sample. The frequencies with activity (147.88 MHz, 1242 and 1422 kHz, the 7.0386 MHz WSPR dial) were given by the user.

**Pitch checks on a steady carrier** (the 954 kHz AM broadcast carrier, 15 s each; the audio peak measured with 0.73 Hz resolution):

| Mode | `freq` | Expected tone | Measured |
|---|---|---|---|
| `cw` | 954000 | 500 Hz | 500 Hz |
| `wspr` | 952500 | 1500 Hz | 1500 Hz |
| `usb` | 953000 | 1000 Hz | 1000 Hz |

**CW on the air.** No keyed CW signal was found:

- 14.100 MHz (NCDXF beacons), 270 s from 00:35:19 UTC, covering the JA2IGY slot at 00:37:00: noise only (IF median -92.9 dB); the 500 Hz tone never rose over the wideband level.
- 7.0118 MHz, the strongest narrow line in the 40 m CW segment (-73 dBFS in a 10 s capture), 40 s: the audio spread over 580-650 Hz and showed no keying, so it is not a CW signal.

**WSPR on the air.** No WSPR decoder is installed, so each 2-minute slot was checked for narrow lines by averaging its audio spectrum (0.73 Hz bins) over 1400-1600 Hz:

- 20 m, dial 14.0956 MHz, slots at 00:36 and 00:38 UTC: the passband was flat; IF median -93.1 dB.
- 40 m, dial 7.0386 MHz, slots at 00:50 and 00:52 UTC: the strongest bin was 0.6 to 1 dB over the passband median, so no signal; IF median -76.1 dB.

A WSPR decoder (for example `wsprd`) on a recorded slot, or a known CW transmission, would complete these two modes. (CW on the air was done on 2026-12-12; see the next entry.)

**NBFM.** 144.66 MHz (APRS), 150 s: no burst, IF -96 to -102 dB; a scan of 144.0-145.8 MHz showed only lines spaced about 61 kHz, which look like spurs. 147.88 MHz (a railway station with FSK and voice, per the user), 150 s: a continuous signal at IF -59.6 dB (within 1 dB), ppm -0.26; the audio carried FSK tones at about 1500 and 1700 Hz, with groups of the upper tone repeating about once a second. No voice during the run.

**AM at a low level.** Two clients at once, int16 (default, with control) and float (second client), 30 s:

| Station | IF median | AF median int16 / float | Audio bands int16 against float |
|---|---|---|---|
| 1242 kHz | -61.9 dB | -14.1 / -14.1 dB | within 0.5 dB (average) and 0.5 dB (5th percentile) up to 15 kHz |
| 1422 kHz | -66.3 dB | -10.1 / -10.3 dB | within 0.2 dB (average) and 0.2 dB (5th percentile) up to 16.5 kHz |

At 1242 kHz the 15-16.5 kHz band (about -98 dBFS on average, above the AM audio band) differs by 1.9 dB in the average, but its median differs by 0.7 dB and its 5th percentile by 0 dB, so the difference comes from short events, not from a noise floor. These stations are 10 to 15 dB below 954 kHz (-52 dB). int16 loses nothing against float at these levels, as the digital gain tests predicted (receiver noise far above the int16 quantization noise).

**Two clients.** In the CW and WSPR run on 20 m (CW first, WSPR as the second client), neither client had control while both were connected; the first printed "control not allowed" when the second connected and "control allowed" again when it left. The second client's window was 13955625 to 14244375 Hz around the device center 14100000 Hz. This matches `doc/spyserver-protocol.md` ("control is lost while another client is connected").

Result: no problem found. CW and WSPR are checked only for tuning and pitch, not on real signals.

### 2026-12-12: server D (HF+): CW on the air at 28.0135 MHz

The rest of the HF+ modes item: CW on real signals. The frequency was given by the user. Server D: Airspy HF+ at 384000 Hz, gain index 10, protocol 2.0.1922; the same scratch build as the previous entry. Every run used int16 at 48000 Hz (decimation 3), and no run dropped a block or sample.

The band was busy with a contest (the ARRL 10-Meter Contest weekend). A 60 s IQ capture centered on 28.0135 MHz held at least six keyed stations at about 28 wpm within the ±24 kHz window, sending contest exchanges ("TEST", "5NN", serial numbers, "TU"). The station at the dial frequency (about +6 Hz) was a running station calling "TEST", about 26 dB over the noise when keyed (mean -96.6 against -123.0 dBFS in a 47 Hz bin). The strongest station was 961 Hz below the dial, about 29 dB above it. Call signs are left out here.

**Method.** The keying was decoded by machine, not by ear. For each 21.3 ms frame (1024-point FFT), the level of the bin at the station's tone was thresholded into key-down and key-up, and the run lengths were decoded as Morse (dit length taken from the 25th percentile of key-down runs). For IQ, the level at the station's offset was compared with a fixed threshold. For audio, the tone bin was compared with the median of the bins 120 to 240 Hz away, which are inside the CW passband.

**Runs.**

| Run | `freq` | Length | Content |
|---|---|---|---|
| CW audio | 28013500 | 125 s | the station at the dial, at a 506 Hz tone |
| IQ capture | 28013500 | 60 s | the whole window |
| CW audio | 28012540 | 65 s | the strongest station at 500 Hz; it did not transmit during this run |
| CW audio and IQ at once | 28013500 | 75 s and 65 s | airspy-fmradion first (control), the IQ capture as the second client |

**Audio against IQ.** In the simultaneous run (aligned at a 3.93 s offset), the decodes of the same transmissions agree: both read the station's call sign and "TEST" several times, and a reply with "5NN" and a serial number. The audio caught 83% of the IQ's key-down frames, and showed key-down in 5% of the IQ's key-up frames. The audio tone was at 506 to 510 Hz: the 500 Hz pitch plus the station's offset. The strongest station, 961 Hz below the dial, did not show in the audio: the CW filter rejects it.

**The CW IF AGC raises the noise between elements.** `IfSimpleAgc` in CW mode (rate 0.0006 per sample at 48000 Hz) brings the gain back by about 20 dB in 80 ms. So in each key-up gap of a 28 wpm signal (43 ms and longer) the noise rises toward the reference level, and the audio level of the tone bin changes by only 6 to 10 dB between key-down and key-up, against about 26 dB in the IQ. Against the in-band noise, the tone stands 20 to 45 dB over it when keyed and 0 to 15 dB when not. A decision threshold inside the second range (12 dB) gave false key-down in 28% of the key-up frames and an unreadable decode; at 20 dB the decode matched the IQ. A listener hears this as noise rising in the gaps. This is the existing CW AGC (`sfmbase/AmDecode.cpp`), not a SpyServer matter; it was not changed.

Result: no problem found in the SpyServer path. CW works on real signals. WSPR is still checked only for tuning and pitch.

### 2026-12-12: server D (HF+): WSPR on 10, 15, 20 and 40 m, and an FT8 check

The rest of the HF+ modes item: WSPR on real signals. Dials given by the user: 28.1246, 21.0946, 14.0956 and 7.0386 MHz. Server D: Airspy HF+ at 384000 Hz, gain index 10, protocol 2.0.1922; the same scratch build as the previous entries. Every run used int16 at 48000 Hz (decimation 3) with `-m wspr`, and no run dropped a block or sample.

**Decoder.** `wsprd` from a WSJT-X derivative on the test machine, with `-d` (deeper search) and `-f` set to the dial. Each 2-minute slot was cut from the 48000 Hz WAV at its even UTC minute (the start time taken from the file's close time minus its length) and resampled to 12000 Hz with `sox`. The procedure was checked on a synthetic WSPR signal (a type 1 message, 1500 Hz, -20 dB SNR in 2500 Hz, made by a small test generator): `wsprd` decoded the message at SNR -20 dB, DT 0.1 s, on the right frequency. Each slot was also checked by averaging its spectrum over 1400-1600 Hz (0.73 Hz bins, 174 half-overlapped frames).

| Band | Dial | Slots (UTC, 2026-12-12) | IF median | Decodes | Strongest bin over the passband median |
|---|---|---|---|---|---|
| 10 m | 28.1246 MHz | 02:36, 02:38, 02:44, 02:46 (106 s of the slot) | -113.2 / -115.8 dB | 0 | 0.9 to 1.3 dB |
| 15 m | 21.0946 MHz | 02:48, 02:50 | -105.2 dB | 0 | 0.7 to 0.8 dB |
| 20 m | 14.0956 MHz | 02:54, 02:56 | -93.1 dB | 0 | 0.8 to 1.0 dB |
| 40 m | 7.0386 MHz | 03:00, 03:02 | -74.5 dB | 0 | 0.8 to 1.1 dB |

The passband was flat in every slot: no WSPR signal reached the receiver, not even one too weak to decode. The 2026-12-11 slots (20 m at 00:36 and 00:38, 40 m at 00:50 and 00:52) also gave no decode with `wsprd`, as their spectra predicted.

**FT8 check.** To tell the receiver path from the band conditions, FT8 was recorded with `-m usb` and decoded with `jt9 -8` from the same package, in two 15 s periods per band:

| Band | Dial | IF median | Decodes | SNR |
|---|---|---|---|---|
| 40 m | 7.074 MHz | -63.5 dB | 0 | |
| 10 m | 28.074 MHz | -105.2 dB | 0 | |
| 20 m | 14.074 MHz | -82.1 dB | 4 (2 per period) | -7 to -20 dB, at 850 to 2328 Hz |

The audio from airspy-fmradion decodes in a WSJT-X decoder on real signals. Four FT8 decodes on 20 m near local noon is far below the usual activity, so the station of server D hears little on HF at this time; the 10 m CW contest stations heard earlier the same day were probably nearby.

Result: no problem found in the SpyServer path. WSPR is checked for tuning, pitch and the decoding procedure, but no WSPR signal was on the air at server D during the runs. A WSPR decode on real signals needs a better HF antenna at the server or many more slots (for example an hour on 20 or 40 m near sunrise or sunset).

### 2026-12-12: server D (HF+): FM for an hour (item 13)

Remaining-test item 13: a run of an hour or more, for stability and dropped-block counts. At the user's request: FM 82.5 MHz, automatic settings (`-c freq=82500000`), `-v -W` to a WAV file, 3720 s under `timeout -s INT`, from 14:44:20 to 15:46:20 JST, with `caffeinate -i` so that the client machine did not sleep. Server D: Airspy HF+ at 384000 Hz, gain index 10, protocol 2.0.1922. The client chose int16 at 384000 Hz (decimation 0), block 2048 samples (5.3 ms), low IF without the Fs/4 shift, socket receive buffer 384000 bytes. Build: the scratch build of `427ec6e` with the `ef9f311` change; the source code is the same at `d6ac581`.

| Check | Result |
| --- | --- |
| Blocks decoded | 697462, which is 3719.8 s at 384000 Hz; the WAV is 3719.79 s long |
| Dropped blocks, dropped samples, sequence gaps | 0, 0, none |
| Warnings after startup | none (the 5 percent rate check stayed quiet) |
| Stereo | locked from the start to the end; the pilot level was low only in the first 1.1 s, while it settled |
| ppm | median -0.59 (min -0.88, max -0.18), no drift |
| IF level | median -17.4 dB (-19.5 to -15.5 dB) |
| Decode time | mean 0.4 ms per 5.3 ms block, max 11.9 ms; 20 blocks over the block period |
| Queue (`DataBuffer`) | maximum 30 blocks, 0 at the end; backlog max age 159.8 ms |
| Wake latency | max 22.8 ms; 48 over 1 ms, 6 over 10 ms, 1 over 20 ms (348683 pulls) |
| Push gap | max 39.7 ms; 49 over 3 block periods |

- The push-gap count over 1.5 block periods (348617, nearly every push) is normal for this server: it sends int16 messages of 3840 samples (10 ms), longer than a block.
- The AF level fell below -45 dB in 273 of 29320 status lines while the pilot and IF levels stayed steady: quiet passages in the program, not reception faults.
- The queue reached its maximum of 30 blocks once, about 708 s into the run (14:56 JST). The backlog age (159.8 ms, about 30 blocks) shows that the decoder pulled no block for about 160 ms. The push gap and wake maxima did not change at that time, so the input kept arriving, and the queue drained without loss. The decode time (measured before `audio_output->write()`) stayed below 9.5 ms then. This is the same 30-block build-up as the 2026-12-09 queue check (third server), seen there once in 36 runs; the pause is outside the measured decode, so a WAV write that blocked or the decode thread not being scheduled are the candidates, and the summary cannot tell which.
- The largest push gap (39.7 ms) came about 2848 s in (15:32 JST); the largest wake latency (22.8 ms) and decode time (11.8 then 11.9 ms) about 2972 s in (15:34 JST), at the same status line, so probably one pause of the client machine. Neither caused a loss.
- The program printed "Stopping by getting signal: Interrupt" twice at the end (once in earlier runs) and exited normally.

Result: no problem found in the SpyServer path over an hour: no loss, no drift, stereo held. The one decoder pause of about 160 ms was absorbed by the queue. Timing `audio_output->write()` (an open item for the user to decide) would show whether the file write causes such pauses. Done on 2026-12-12: the exit summary has an `output write` line (count, mean, longest write with its block number, writes over the block period) and the `-v` status line a `Wr=` field; see `doc/THREAD_OPTIMIZATION_20261114.md`, section 8.3.

### 2026-12-12: server D (HF+): WSPR on 10, 15, 20, 30 and 40 m near sunset, and FT8 on 30 and 40 m

A second WSPR attempt at the user's request, near local sunset, with 30 m added. Dials: 28.1246, 21.0946, 14.0956, 10.1387 and 7.0386 MHz. Server D: Airspy HF+ at 384000 Hz, gain index 10; the same scratch build and the same procedure as the earlier WSPR entry (two 2-minute slots per band, `wsprd -d`, averaged spectrum over 1400-1600 Hz). Every run used int16 at 48000 Hz (decimation 3) with `-m wspr`; no run dropped a block or sample (queue maximum 1).

| Band | Dial | Slots (UTC, 2026-12-12) | IF median | Decodes | Strongest bin over the passband median |
|---|---|---|---|---|---|
| 10 m | 28.1246 MHz | 07:06, 07:08 | -115.9 dB | 0 | 0.7 / 0.8 dB |
| 15 m | 21.0946 MHz | 07:12, 07:14 | -108.6 dB | 0 | 1.5 / 0.9 dB |
| 20 m | 14.0956 MHz | 07:18, 07:20 | -93.1 dB | 0 | 0.9 / 1.2 dB |
| 30 m | 10.1387 MHz | 07:24, 07:26 | -86.5 dB | 0 | 0.8 / 0.7 dB |
| 40 m | 7.0386 MHz | 07:30, 07:32 | -74.8 dB | 0 | 0.9 / 0.8 dB |

The passband was flat in every slot again: no WSPR signal reached the receiver.

**FT8 check on 30 and 40 m**, right after the WSPR slots, at the user's request: `-m usb`, about 125 s per band, cut into 15 s periods at the period boundaries (start time from the WAV close time minus its length), resampled to 12000 Hz, and decoded with `jt9 -8 -p 15 -d 3`.

| Band | Dial | Periods (UTC) | IF median | Decodes | Signals (audio frequency) | SNR | DT |
|---|---|---|---|---|---|---|---|
| 30 m | 10.136 MHz | 07:36:00 to 07:37:30 (7) | -75.8 dB | 21, all in the :15 and :45 periods | about 11, 643 to 2702 Hz | +10 to -20 dB | -0.1 to 0.8 s |
| 40 m | 7.074 MHz | 07:39:00 to 07:40:30 (7) | -63.6 dB | 6, in the :00 and :30 periods | 2 (1414 and 1745 Hz), 3 times each | -6 to -18 dB | 0.1 to 0.3 s |

No block or sample was dropped. Decodes only in every other period is normal (the stations heard transmitted in one period parity). DT within 1 s confirms the period timing.

Result: no problem found in the SpyServer path. The same receive path decodes FT8 well on 30 m about 12 minutes after the empty WSPR slots on that band, so the missing WSPR decodes come from the signals at the antenna, not from airspy-fmradion. WSPR transmitters usually run under 5 W, far below typical FT8 stations, and none was strong enough at server D. A WSPR decode on real signals still needs a better HF antenna at the server or a long run after dark.

### 2026-12-12: Linux (Raspberry Pi 5): FM through server D (run by the user)

Remaining-test item 19: a Linux build and run. The user built the code on a Raspberry Pi 5 with Debian 13 (Raspberry Pi OS; kernel 6.18.65+rpt-rpi-2712, aarch64; build `305bf91` with uncommitted changes, so the SpyServer source equals the current one) and ran `airspy-fmradion -m fm -E36 -t spyserver -c host=<server D>,port=5555,freq=89700k -P 0`, with PortAudio playing to the ALSA loopback device (`hw:0,0`). The numbers below are from the user's terminal log; the server address and the device serial in it were left out.

- Startup: the same lines as on macOS: Airspy HF+, protocol 2.0.1922, IQ rate 384000 Hz (decimation 0), int16, block 2048 samples, gain index 10 set by the server, low-IF server without the Fs/4 shift, multipath filter with 36 stages.
- Socket receive buffer: "768000 bytes". The client requests 384000 bytes (250 ms of int16 at 384000 Hz). Linux doubles the requested size for its bookkeeping and reports the doubled value, so the full request was granted (and `net.core.rmem_max` on the Pi is at least 384000). Linux caps a larger request at `rmem_max`; macOS refuses it instead (`TcpClient::set_receive_buffer()`).

| | Run 1 | Run 2 |
| --- | --- | --- |
| Length | 41 blocks (0.2 s) | 15433 blocks (82.3 s) |
| Stereo | locked just after the stop | locked |
| Dropped blocks, dropped samples | 0, 0 | 0, 0 |
| Queue maximum | 3 | 4 |
| Decode time per 5.3 ms block | mean 0.6 ms, max 0.9 ms | mean 0.8 ms, max 0.9 ms, none over the period |
| Wake latency max | 15 us | 2.3 ms (7 over 1 ms) |
| Push gap max | 10.7 ms | 10.8 ms, none over 3 block periods |
| PortAudio underflows | 2 | 2 (ring maximum 37.3 of 50.0 ms) |

- Both runs had exactly 2 PortAudio underflows, also the 0.2 s run, so they happened at the start or the stop, not during playback; the log (without `-v`) does not show when.
- Decoding takes about 15 percent of real time on the Pi 5, with the multipath filter.
- An earlier run by mistake used `-t airspyhf` with the same `-c` string. It played a local HF+ on the Pi (13 s, stereo, 0 underflows, no drops); `AirspyHFSource` ignores the unknown keys `host=` and `port=` without a message. All sources, `SpyServerSource` included, ignored unknown keys this way (corrected on 2026-12-12; this sentence first said that only the local sources did). Since 2026-12-12 every source prints a warning that lists the unknown keys and the valid ones, for example `WARNING: AirspyHFSource: unknown configuration key(s) ignored: host, port (valid keys: srate, freq, hf_att)`.

Result: the SpyServer source works on Linux (aarch64): no loss, the requested socket buffer granted, decode well within real time.

### 2026-12-12: server D (HF+ at 1475000 Hz): fractional stage rates, and the automatic choice of an exact stage

The user asked what the 5.4 ppm rate truncation at 1475000 Hz (section 5.6) really does, then set server D to 1475000 Hz (HF+, 9 stages, int16) for a test.

- Stage 4 is 1475000 / 16 = 92187.5 Hz. `stage_rate()` (`MaximumSampleRate >> n`) and `Source::get_sample_rate()` are integers, so the client uses 92187 Hz. An AM run at 954 kHz with the automatic choice printed "IQ rate 92187 Hz (1475000 Hz / 2^4)" and "IF decimation: / 1.9205625" (92187 / 48000; the real ratio is 1.92057292). The client produces 48000.26 audio samples per real second, 5.4 ppm too many, and scales IF and audio frequencies down by 5.4 ppm. In 20 s the two rates predict WAV lengths 5 samples apart, less than the resampler's start-up delay, so the run cannot show it; the effect is below anything audible or relevant to WSPR or FT8 timing.
- With `decimation=3` the rate is exact: "IQ rate 184375 Hz (1475000 Hz / 2^3)", "IF decimation: / 3.84114583" (184375 / 48000 exactly). 20 s, no drops, decode mean 0.1 ms per 5.6 ms block.
- Options offered: leave it; prefer exact stages in the automatic choice; or carry the rate as a `double` through `Source::get_sample_rate()`. The user chose the second, as the safer choice, and asked to keep the documentation of the fractional rates (section 5.6, notes on the HF+ rows).
- Change: in the automatic choice, `choose_decimation()` takes the largest stage at or above the target whose rate is an integer (`MaximumSampleRate` divisible by 2^n, new `stage_rate_exact()`), and a fractional stage only when no exact one reaches the target. Explicit `srate=` and `decimation=` are unchanged. Every default in section 5.6 except the 1475 kHz 48k modes is already exact, so only that default changes: from 92187 Hz (stage 4) to 184375 Hz (stage 3), at twice the network rate (5.9 instead of 2.95 Mb/s with int16).
- Tests: srctest 134 checks (4 new: AM at 1475000 Hz gives 184375 Hz; the same with `ifshift=on`; explicit `decimation=4` still gives 92187 Hz; with `MinimumIQDecimation` 4 the automatic choice falls back to 92187 Hz) pass under ASan/UBSan. On server D, AM 954 kHz automatic: "IQ rate 184375 Hz (1475000 Hz / 2^3)", ratio 3.84114583, no drops; FM 82.5 MHz automatic: 737500 Hz (stage 1) as before, no drops.
- Follow-up at the user's request: a startup notice when the preference skips a fractional stage. `choose_decimation()` records the stage the rule would take without the preference, and `print_specific_parms()` prints it after the IQ rate line, with the server's real rate. It is not printed for an explicit `srate=` or `decimation=`, nor when no exact stage reaches the target. srctest 138 checks (4 new) pass under ASan/UBSan. On server D, AM 954 kHz: "SpyServer: decimation 4 (92187.5 Hz) skipped, its rate is not an integer; decimation=4 selects it", 10 s, no drops.

### 2026-12-12: server D (HF+ at 1475000 Hz): `ifshift=on`

The 1475 kHz `ifshift=on` cases of section 5.6, at the user's request. Server D: Airspy HF+ at 1475000 Hz, gain index 10, int16. Build: the scratch build with the code of `e69c36f`. 20 s each, `-v -W`.

| | FM 82.5 MHz | AM 954 kHz |
| --- | --- | --- |
| IQ rate | 1475000 Hz (stage 0) | 184375 Hz (stage 3) |
| IQ center | 82131250 Hz (`freq` - 368750) | 907907 Hz (`freq` - 46093) |
| Block | 8192 samples (5.6 ms) | 1024 samples (5.6 ms) |
| Network rate (int16) | 47.2 Mb/s | 5.9 Mb/s |
| Socket receive buffer | 1475000 bytes | 262144 bytes |
| Dropped blocks and samples | 0, 0 | 0, 0 |
| Queue maximum | 4 | 2 |
| Decode time | mean 0.8 ms, max 14.7 ms, 3 over the period | mean 0.1 ms, max 1.1 ms, none over |
| Result | stereo, IF -16.8 dB, ppm median -0.62 | IF -50.4 dB |

- Both stages match section 5.6. The AM run printed no skipped-stage notice: every stage at or above the 96000 Hz target is exact.
- At 184375 Hz, Fs/4 is 46093.75 Hz; the client sends `freq` - 46093 (integer), so the station is 0.75 Hz off the IQ center. The comment in `choose_decimation()` covers this (less than 1 Hz, absorbed by the demodulators); AM follows the carrier.
- FM with the shift at 1475000 Hz is the most demanding setting tested: about 14 percent of real time for decoding (three blocks over the 5.6 ms period, absorbed by the queue) and 47.2 Mb/s on the network, against 23.6 Mb/s for the default of 737500 Hz without the shift.

Result: `ifshift=on` works at 1475000 Hz as specified; no problem found.

### 2026-12-12: server D (HF+ at 512000 Hz): defaults and `ifshift=on`

The 512 kHz cases of section 5.6, at the user's request; the user set server D (Airspy HF+, gain index 10, int16) to 512000 Hz. `srate=list` offered 7 stages, 512000 Hz down to 8000 Hz (decimation 0 to 6); all are integers, so no skipped-stage notice can appear. Build: the scratch build with the code of `b4bda4b`. 20 s per run, `-v -W`.

| Case | IQ rate | Result |
| --- | --- | --- |
| FM 82.5 MHz, default | 512000 Hz (stage 0), ratio 1.33333333, low IF, no shift | stereo, IF -17.0 dB, ppm median -0.61; decode mean 0.9 ms per 8.0 ms block, max 11.8 ms (1 over the period); no drops; 16.4 Mb/s |
| AM 954 kHz, default | 64000 Hz (stage 3), ratio 1.33333333 | IF -51.4 dB; decode mean 0.3 ms per 16.0 ms block; no drops; 2.0 Mb/s |
| FM, `ifshift=on` | - | exit status 1: "SpyServer: ifshift=on needs an IQ rate of at least 768000 Hz; the IQ rate is 512000 Hz; valid rates (Hz): ..." |
| AM, `ifshift=on` | 128000 Hz (stage 2), ratio 2.66666667, IQ center 922000 Hz (`freq` - 32000, Fs/4 exact) | IF -51.0 dB; decode mean 0.2 ms per 8.0 ms block; no drops; 4.1 Mb/s |

Result: all four match section 5.6. With this entry every HF+ row of section 5.6 (1475000, 768000, 512000 and 384000 Hz) has been checked on a real server.

### 2026-12-12: server D (HF+): WSPR on 20 and 30 m after dark

A third WSPR attempt at the user's request, after dark, about three hours after the sunset entry above. Server D: Airspy HF+ at 384000 Hz, gain index 10, protocol 2.0.1922 (the user had set the base rate back from 512000 Hz). Build: the scratch build with the code of `6652afb` (the CW hang AGC; WSPR output is unchanged by it). Same procedure as the earlier WSPR entries, with three 2-minute slots per band instead of two (382 s per run). Both runs used int16 at 48000 Hz (decimation 3) with `-m wspr`; no block or sample was dropped (queue maximum 1), and decoding took 0.8 to 0.9 ms on average per 21.3 ms block.

| Band | Dial | Slots (UTC, 2026-12-12) | IF median | Decodes | Strongest bin over the passband median |
|---|---|---|---|---|---|
| 30 m | 10.1387 MHz | 10:22, 10:24, 10:26 | -86.8 dB | 0 | 0.8 / 0.7 / 1.0 dB |
| 20 m | 14.0956 MHz | 10:30, 10:32, 10:34 | -91.3 dB | 0 | 0.8 / 1.1 / 1.0 dB |

The passband was flat in every slot: no WSPR signal reached the receiver.

Result: no problem found in the SpyServer path. With the noon and sunset entries, 26 slots on five bands on 2026-12-12 (and four on 2026-12-11) have given no WSPR signal at server D's antenna, while FT8 decodes on 20, 30 and 40 m. A WSPR decode on real signals needs a better HF antenna at the server or a run of several hours (for example overnight on 30 or 40 m).
