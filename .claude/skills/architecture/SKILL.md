---
name: architecture
description: Architecture of airspy-fmradion — signal flow from SDR source to audio output, key type aliases, the Source abstraction, and the FM decoder pipeline. Use when reading or modifying the DSP chain, sources, decoders, buffers, or audio output.
---

# Architecture

## Signal flow

```
SDR hardware / file / SpyServer (TCP)
    ↓
Source subclass (AirspySource / AirspyHFSource / RtlSdrSource / FileSource /
                 SpyServerSource)
    ↓  [separate thread, pushes IQSampleVector]
DataBuffer<IQSample>  ← thread-safe queue with condition variable
    ↓  [main thread pulls]
FourthConverterIQ     ← Fs/4 downconversion for zero-IF devices (Airspy HF+, RTL-SDR,
                        SpyServer with the Fs/4 shift)
    ↓
IfResampler           ← r8brain-based rational resampler to decoder's target rate
    ↓
FmDecoder / AmDecoder / NbfmDecoder
    ↓  [SampleVector at 48 kHz]
AudioOutput (SndfileOutput or PortAudioOutput)
```

## Key type aliases (include/SoftFM.h)

| Alias | Underlying type | Use |
|---|---|---|
| `IQSample` | `std::complex<float>` | Raw IF samples |
| `IQSampleVector` | `std::vector<IQSample>` | Block of IF samples |
| `IQSampleDecoded` | `float` | Phase-discriminated baseband sample |
| `IQSampleDecodedVector` | `std::vector<float>` | Block of baseband samples |
| `Sample` | `float` | Audio sample |
| `SampleVector` | `std::vector<Sample>` | Audio block |
| `IQSampleCoeff` | `std::vector<float>` | FIR filter coefficients for IQ path |
| `SampleCoeff` | `std::vector<float>` | FIR filter coefficients for audio path |
| `DoubleVector` | `std::vector<double>` | r8brain resampler input buffers |

Enums also live in `SoftFM.h`: `FilterType`, `DevType`, `ModType`,
`OutputMode`, `PilotState`.

## Source abstraction

All SDR frontends implement the abstract `Source` interface
(`include/Source.h`):

- `set_target_rate(double)` — called by `main()` before `configure()` with
  the rate the demodulator needs (384 kHz for FM, 48 kHz otherwise); a
  source may use it to choose its rate. `main()` computes
  `if_decimation_ratio = ifrate / target_rate`.
- `configure(string)` — parse key=value config string and open device
- `start(DataBuffer<IQSample>*, atomic_bool*)` — begin streaming in a
  background thread
- `stop()` / `is_low_if()` / `get_sample_rate()` / `get_frequency()`

Low-IF sources (Airspy R2/Mini output real low-IF, not zero-IF) skip the
`FourthConverterIQ` step — controlled by `is_low_if()`. `SpyServerSource`
returns `!m_fs4_shift`: true unless the Fs/4 shift is on. The `ifshift=`
key (`auto`, `on`, `off`) selects the shift; `auto` turns it on for zero-IF
servers other than Airspy HF+ (see `auto_shift_server()`), if the I/Q rate
is at least twice the demodulator rate.

## SpyServer source

- `include/TcpClient.h`, `sfmbase/TcpClient.cpp` — POSIX TCP client:
  non-blocking socket polled in 100 ms slices, `read_exact()` with an idle
  timeout, an optional deadline and a cancel flag, `write_all()` serialized
  by a mutex, sticky `shutdown()`. No SIGPIPE.
- `include/SpyServerProtocol.h` — protocol constants and little-endian
  codecs (namespace `spyserver`): HELLO, SET_SETTING, message header,
  DEVICE_INFO, CLIENT_SYNC (36 bytes or more; protocol 2.0.1922 sends 40),
  I/Q conversion for uint8, int16, int24 and float.
- `SpyServerSource::configure()` connects, performs the handshake, checks
  the request against the server's limits, chooses the decimation and the
  format, and sends every setting except STREAMING_ENABLED.
  `start()` enables streaming and starts a receive thread that reblocks
  into fixed-length `IQSampleVector`s, counts sequence gaps, and follows
  CLIENT_SYNC. On a server close, an idle timeout or a protocol error the
  thread calls `push_end()`; `stop()` joins it and moves the message into
  `error()`, which `main()` prints after `stop()` (exit status 1).

## FM decoder pipeline (sfmbase/FmDecode.cpp)

Inside `FmDecoder::process()`:

1. Optional IQ bandpass filter (`LowPassFilterFirIQ`)
2. IF AGC (`IfSimpleAgc`)
3. Optional multipath filter (`MultipathFilter` — normalized LMS, enabled
   with `-E`)
4. Phase discriminator → baseband
5. Audio resampler (r8brain via `AudioResampler`)
6. Pilot PLL for stereo detection (`PilotPhaseLock`, also generates PPS
   events)
7. Stereo L−R demodulation, de-emphasis, DC blocking
