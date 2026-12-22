[//]: # (-*- coding: utf-8 -*-)

# airspy-fmradion

* Version 20261213-0
* For macOS and Linux

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for the details.

## Known issues and changes

* Please read [CHANGES.md](CHANGES.md) before using the software.
* Refer to [doc/old-README-until-2023.md](doc/old-README-until-2023.md) for the other miscellaneous technical details.

## What is airspy-fmradion?

* **airspy-fmradion** is software-defined radio receiver (SDR) software with command-line interface.

## What does airspy-fmradion provide?

* Supported SDR frontends: Airspy R2/Mini, Airspy HF+, and RTL-SDR
* Receiving I/Q streams from an Airspy SpyServer over TCP
* Playing back from I/Q WAV files
* Monaural/stereo decoding of FM broadcasting stations
* Monaural decoding of AM stations
* Decoding NBFM/DSB/USB/LSB/CW/WSPR station audio
* Playback to soundcard through PortAudio or saving to file through libsndfile
* Command-line interface

## Usage

```sh
# Portaudio output
airspy-fmradion -t airspy -q \
    -c freq=82500k,srate=1000k,lgain=2,mgain=0,vgain=10 \
    -P -

# 16-bit signed integer WAV output (pipe is not supported)
airspy-fmradion -t airspyhf -q \
    -c freq=82500000 \
    -W output_s16_le.wav

# 32-bit float WAV output (pipe is not supported)
airspy-fmradion -m am -t airspyhf -q \
    -c freq=666k \
    -G output_f32_le.wav

# AM from a SpyServer, 32-bit float WAV output (pipe is not supported)
airspy-fmradion -m am -t spyserver -q \
    -c host=spyserver.local,port=5555,freq=666k \
    -G output_f32_le.wav
```

### airspy-fmradion requirements

* Linux / macOS
* C++20 (gcc, clang/llvm)
* [CMake](https://cmake.org/) 3.21 or later

Required libraries:

* [Airspy library](https://github.com/airspy/airspyone_host)
* [Airspy HF library](https://github.com/airspy/airspyhf)
* [RTL-SDR library](http://sdr.osmocom.org/trac/wiki/rtl-sdr)
* [libsndfile](https://github.com/libsndfile/libsndfile) 1.1 or later
* [VOLK](https://www.libvolk.org/)
* [PortAudio](http://www.portaudio.com)

The following repositories are included as git submodules:

* [r8brain-free-src](https://github.com/avaneev/r8brain-free-src), a sample rate converter designed by Aleksey Vaneev of Voxengo
* [{fmt}](https://fmt.dev/)
* [jj1bdx's fork of cmake-git-version-tracking](https://github.com/jj1bdx/cmake-git-version-tracking)

### Git branches and tags

* Official releases are tagged
* _main_ is the "production" branch with the most stable release (often ahead of the latest release though)
* _dev_ is the development branch that contains current developments that will be eventually released in the main branch
* Other branches are experimental (and presumably abandoned)

## Prerequisites

### Debian/Ubuntu Linux

```sh
sudo apt-get install cmake pkg-config \
    libusb-1.0-0-dev \
    libasound2-dev \
    libairspy-dev \
    libairspyhf-dev \
    librtlsdr-dev \
    libsndfile1-dev \
    portaudio19-dev \
    libvolk-dev
```

* `libvolk-dev` installs VOLK 3.x (Debian 13: 3.2.0; Ubuntu 24.04: 3.1.2;
  Ubuntu 26.04: 3.3.0). Older releases name the package `libvolk2-dev`
  (Debian 12: VOLK 2.5.2; Ubuntu 22.04: 2.5.1, which is not one of the
  suggested versions). Check the version against [libvolk.md](libvolk.md).

### macOS

* Install HomeBrew libraries as in the following shell script
* Use HEAD for `airspy` and `airspyhf`

```sh
brew update
brew install portaudio
brew install libsndfile
brew install rtl-sdr
brew install airspy --HEAD
brew install airspyhf --HEAD
brew install volk
```

### Install the supported libvolk

* Install libvolk as described in [libvolk.md](libvolk.md).
* Run `volk_profile` and save the configuration data for speed optimization.

### Install libsndfile 1.1 or later

* libsndfile 1.1 or later is required; CMake stops at configure time with an older version.
* If your distribution ships an older version, install libsndfile as described in [libsndfile.md](libsndfile.md).
* The WAV header check of the File Source driver follows the header parser of libsndfile 1.2.2. Other versions have not been checked against it; with them, use input files from trusted sources only.

## Installation

```sh
/bin/rm -rf build
mkdir build
git submodule update --init --recursive
cmake -S . -B build
cmake --build build --target all
```

The build uses `-Wall -Wextra`. It also uses these hardening options:

* `-fstack-protector-strong`
* `-D_FORTIFY_SOURCE=2` (for optimized builds)
* a position-independent executable (PIE)
* on Linux, the linker options `-Wl,-z,relro,-z,now`
* with `-DHARDENING_STDLIB=ON` (off by default), the standard library checks `_GLIBCXX_ASSERTIONS` (libstdc++) and `_LIBCPP_HARDENING_MODE_FAST` (libc++)

`EXTRA_FLAGS` and `EXTRA_LIBS` come last on the command lines and can remove these options (for example `-fno-stack-protector`); CMake prints a warning for the common cases. `-DSTRIP_BUILD_PATHS=ON` maps the source directory to `.` in the binary (`-ffile-prefix-map`), which removes the absolute paths that the {fmt} submodule puts into it. It is off by default; a debugger then needs a source path substitution.

To check that all submodules are at their pinned commits and have no local changes:

```sh
cmake --build build --target check_submodules
```

CMake also prints a warning at configure time when a submodule is not at its pinned commit. After pulling changes that move a submodule pin, run `git submodule update --init --recursive` again.

## Basic command options

* `-m modtype` is modulation type, one of `fm`, `nbfm`, `am`, `dsb`, `usb`, `lsb`, `cw`, `wspr` (default fm)
  * In `cw` mode the IF AGC holds its gain for 500 ms after the last sample whose power after the gain is above the reference level 1 (a key-down, or a noise peak), then raises it slowly (20 dB in about 0.5 s), so the noise stays low in key-up gaps. After a strong in-band burst, reception returns in about 0.8 s. See doc/CW\_AGC\_RESULTS\_20261212.md
* `-t devtype` is mandatory and must be `airspy` for Airspy R2 / Airspy Mini, `airspyhf` for Airspy HF+, `rtlsdr` for RTL-SDR, `filesource` for the File Source driver, and `spyserver` for an Airspy SpyServer.
* `-q` Quiet mode.
* `-v` Show output/queue/SDR drop counters on the status line (a summary is printed at exit unless `-q` is used)
* `-c config` Comma separated list of configuration options as key=value pairs or just key for switches. Depends on device type (see next paragraph). A key that the device type does not use is ignored with a warning that lists the valid keys (control characters and non-ASCII bytes in an unknown key are shown as `\xNN`).
* `-d devidx` Device index, or the exact string `list` to show the device list (default 0). Any other value that is not an integer is an error
* `-M` Disable stereo decoding
* `-R filename` Write audio data as raw `S16_LE` samples. Use filename `-` to write to stdout
* `-F filename` Write audio data as raw `FLOAT_LE` samples. Use filename `-` to write to stdout
* `-W filename` Write audio data as RF64/WAV `S16_LE` samples. Use filename `-` to write to stdout (_pipe is not supported_)
* `-G filename` Write audio data as RF64/WAV `FLOAT_LE` samples. Use filename `-` to write to stdout (_pipe is not supported_)
* `-C filename`  Write audio data to MP3 file of VBR -V 1. Use filename '-' to write to stdout. (_libsndfile must be built with LAME and mpg123 support; otherwise opening the output file fails_). Samples are limited to the range -1 to 1 before encoding, and NaN is written as 0, because the MP3 encoder of libsndfile fails on larger values
* `-P device_num` Play audio via PortAudio device index number. Use string `-` to specify the default PortAudio device
* `-L ms` Set PortAudio output suggested latency in milliseconds. Valid range: 1 to 100 (default: floored at 40 milliseconds) (`-L` is ignored unless PortAudio output (`-P`) is used). See [Output latency and the `-L` option](#output-latency-and-the--l-option) for the measured delays
* `--portaudio-prefill ms` Write ms of silence into the PortAudio output once, before the first audio block (a fixed cushion against stalls; adds ms of latency). Valid range: 0 to 100 (default: 0 = off). Clamped to the granted capacity minus one audio block (use with `-L 8` to `-L 10`; ignored unless `-P` is used)
* `--portaudio-prefill-adapt ms` On each PortAudio underflow, add 10 ms more silence until the total prefill reaches ms (never shrinks). Valid range: 0 to 100 (default: 0 = off) (ignored unless PortAudio output (`-P`) is used)
* `--realtime` (macOS only) Give the decode thread a time-constraint scheduling policy, and an interval workgroup when the output is PortAudio (`-P`), and the SDR source threads a time-constraint scheduling policy (the libusb run-loop thread of the USB devices is not covered), so that other applications, such as Web browsers, delay it less. Default: off (ignored with a warning on other platforms)
* `-T filename` Write pulse-per-second timestamps. Use filename '-' to write to stdout
* `-X` Shift pilot phase (for Quadrature Multipath Monitor) (-X is ignored under mono mode (-M))
* `-U` Set deemphasis to 75 microseconds (default: 50)
  * `-E`, `-X` and `-U` act on FM only. With another modulation type they are ignored, and a warning is printed
* `-f` Set Filter type
  * for FM: wide and default: none, medium: +-156kHz, narrow: +-121kHz
  * for AM: wide: +-9kHz, default: +-6kHz, medium: +-4.5kHz, narrow: +-3kHz
  * for NBFM: wide: +-20kHz, default: +-10kHz, medium: +-8kHz, narrow: +-6.25kHz
* `-l dB` Enable IF squelch, set the level to minus given value of dB. Valid range: 0 to 200. A larger value would make the squelch level underflow to 0, so that the squelch never closes
* `-E stages` Enable multipath filter for FM. Size this to the echo delay spread (For stable reception only: turn off if reception becomes unstable). The value is between 1 to 1024.
* `-r ppm` Set IF offset in ppm (range: greater than -1000000 and less than +1000000 ppm) (Note: this option affects output pitch and timing: *use for the output timing compensation only!*)

### Option syntax

* A long option must be written with its full name (for example `--play`, `--raw`, `--portaudio-latency`). An abbreviation such as `--pl` is rejected with an error that names the full option. The value follows as `--name value` or `--name=value`. Short options (`-P`) are not affected.
* The values of `-l`, `-r` and `-L` are read as floating-point numbers. Besides the decimal forms (`1e3`), the suffixes `k`, `M` and `G` (1k = 1000, 1M = 1000000, 1G = 1000000000) and hexadecimal floating-point numbers (`0x1p3`) are accepted. For example, `-r 10k` is 10000 ppm. NaN and Inf are rejected.
* In the `-c` configuration, the integer values of `freq` and `srate` (all device types) and of the SpyServer `blklen` accept the suffix `k` (1k = 1000; lowercase, integers only: `82500k` is 82500000, but `1.5k` is an error).

### Exit status and termination

* The exit status is 0 after a normal end (end of the input file, or one termination signal) and 1 after any error: a failed configuration, a source that fails or stops while running, or a failed write to the audio output (for example, a full disk or a closed pipe) or a failed close of it. After a write error the message `ERROR: AudioOutput: ...` is printed.
* A write error is detected for all output formats, including MP3 (`-C`), which libsndfile would otherwise truncate silently. A failed write to the timestamp file (`-T`) is reported at the end of the run and also gives exit status 1.
* The output file is opened after the source has been configured. A failed configuration therefore does not truncate an existing output file.
* SIGPIPE is ignored. A pipe whose reader has closed gives a write error and exit status 1.
* The first SIGINT, SIGQUIT or SIGTERM stops the program normally: the output is closed and the summary is printed. A second termination signal that arrives at least 1 second after the first one exits at once (status 128 plus the signal number: 130 for SIGINT, 143 for SIGTERM) without closing the output. Use it only when the first signal did not end the program, for example when a write to a stalled output pipe or an audio device blocks. A second signal within 1 second of the first one is ignored, so that a double Ctrl-C does not skip the closing of the output. The MP3 tail and the last blocks may be missing after an exit without cleanup.

## Timestamp file format

* For FM: `pps_index sample_index unix_time if_level`
* For the other modes: `block unix_time if_level`
* if\_level is in dB

## Output audio specification

* Output maximum level is nominally -6dB (0.5) but may increase up to 0dB (1.0)
* Output audio sample rate is fixed to 48000Hz

### FM multipath filter

* A blind constant-modulus (CMA) multipath filter with an improved proportionate NLMS (IPNLMS) per-tap step size can be enabled after IF AGC
* IF sample stages is defined by `-E` options
* Each stage adds 4 taps spanning 10.4 microseconds, allocated 3:1 before/after the reference point
* **Size `-E` to the echo delay spread. More stages is not safer.** Taps beyond the delay spread carry no signal, add gradient noise, and slow the per-tap adaptation rate. Measured against a synthesized channel with a 3 microsecond echo, `-E200` decodes 6.9 dB *worse* than switching the filter off, while the optimum for that channel is around `-E12`; for an 8 microsecond echo the optimum moves up to `-E36`. On shallow echoes the filter is a net loss at any setting
* Start low and raise `-E` only while it keeps helping
* Practical upper limit of `-E` value: 200
* Practical `-E` value for CPU load: up to 50 for Raspberry Pi 4, approx. 100 for a modern computer
* See doc/MULTIPATH\_FILTER\_DESIGN\_20260724.md for the design notes and measurements

### Output latency and the `-L` option

Measured end-to-end, from the antenna to the analog output of a FiiO K7
USB DAC, against an analog FM radio receiving the same broadcast (macOS
26.5, Mac mini 2023, Airspy HF+, FM stereo with `-E 100`):

| `-L` | Granted by CoreAudio | Measured delay |
|---|---|---|
| 3 | 13.7 ms | 34 to 46 ms, never settles |
| 5 | 26.3 ms | 37 ms |
| 10 | 52.7 ms | 54 ms |
| 20 | 105.3 ms | 92 ms |
| 30 | 200.7 ms | 133 ms |
| 40 (default) | 210.7 ms | 151 ms |

* The output stage is nearly the whole delay. The Airspy HF+ and the entire decode chain contribute only 6 to 7 milliseconds, and the USB DAC itself at most 1.3 milliseconds
* **`-L 10` is the recommended low-latency setting**: about a third of the default delay, while keeping a usable buffer margin. `-L 5` reaches 37 milliseconds but runs with almost no margin and can drop out under host load
* **Do not use `-L 3` or below.** The delay never settles and grows by about 1 millisecond per second
* The delay also creeps upward by roughly 13 milliseconds per hour, because nothing disciplines the SDR sample clock against the DAC clock
* These figures are host-specific and were taken with one run per setting; treat them as a ladder, not as absolute constants
* See doc/LATENCY\_MEASUREMENT\_20260725.md for the method and the measurements, and doc/LATENCY\_CHECK\_20260719.md for the output stage alone

## Airspy R2 / Mini configuration options

* `freq=<int>` Desired tune frequency in Hz. Valid range from 1M to 1.8G. (default 100M: `100000000`)
* `srate=<int>` Device sample rate. `list` lists valid values and exits. (default `10000000`). Valid values depend on the Airspy firmware. Airspy firmware and library must support dynamic sample rate query.
* `lgain=<x>` LNA gain in dB. Valid values are: `0, 1, 2, 3, 4, 5, 6, 7, 8 ,9 ,10, 11 12, 13, 14, list`. `list` lists valid values and exits. (default `8`)
* `mgain=<x>` Mixer gain in dB. Valid values are: `0, 1, 2, 3, 4, 5, 6, 7, 8 ,9 ,10, 11 12, 13, 14, 15, list`. `list` lists valid values and exits. (default `8`)
* `vgain=<x>` VGA gain in dB. Valid values are: `0, 1, 2, 3, 4, 5, 6, 7, 8 ,9 ,10, 11 12, 13, 14, 15, list`. `list` lists valid values and exits. (default `0`)
* `antbias` Turn on the antenna bias for remote LNA (default off)
* `lagc` Turn on the LNA AGC (default off)
* `magc` Turn on the mixer AGC (default off)

## Airspy HF+ configuration options

* `freq=<int>` Desired tune frequency in Hz. Valid range from 0 to 31M, and from 60M to 240M. (default 100M: `100000000`)
* `srate=<int>` Device sample rate. `list` lists valid values and exits. (default `384000`, or `768000` if `384000` is unavailable). Valid values depend on the Airspy HF firmware. Airspy HF firmware and library must support dynamic sample rate query.
* `hf_att=<int>` HF attenuation level and AGC control.
  * 0: enable AGC, no attenuation
  * 1 - 8: disable AGC, apply attenuation of value * 6dB

## RTL*SDR configuration options

* `freq=<int>` Desired tune frequency in Hz. Accepted range from 10M to 2.2G.
(default 100M: `100000000`)
* `gain=<x>` (default `auto`)
  * `auto` Selects gain automatically
  * `list` Lists available gains and exit
  * `<float>` gain in dB. Possible gains in dB are: `0.0, 0.9, 1.4, 2.7, 3.7,
7.7, 8.7, 12.5, 14.4, 15.7, 16.6, 19.7, 20.7, 22.9, 25.4, 28.0, 29.7, 32.8, 33.8
, 36.4, 37.2, 38.6, 40.2, 42.1, 43.4, 43.9, 44.5, 48.0, 49.6`
* `srate=<int>` Device sample rate. valid values in the [900001, 3200000] range. (default `1152000`)
* `blklen=<int>` Block length in I/Q samples (default `16384`). The value is limited to the range 4096 to 65536 and rounded down to a multiple of 4096; a message is printed when it is adjusted
* `agc` Activates device AGC (default off)
* `antbias` Turn on the antenna bias for remote LNA (default off)

## File Source driver configuration options

* `freq=<int>` Frequency of radio station in Hz.
* `srate=<int>` IF sample rate in Hz.
* `filename=<string>` Source file name. The file must be a regular file (not a pipe or a device). Without `raw`, it must be a WAV (RIFF/RIFX `WAVE`, including WAVE_FORMAT_EXTENSIBLE) or Wave64 file; other containers are rejected before libsndfile parses them. A WAV file must have two channels (I and Q). Before libsndfile opens the file, its chunks are checked: the format must be PCM or IEEE float, and a header layout that libsndfile 1.2.2 could parse differently, or that makes it loop forever, is rejected (for example a chunk with an odd size or a non-printable ID before the `fmt ` chunk, a `LIST` chunk with a sub-chunk larger than the rest of the chunk, or, in a Wave64 file, a chunk after the data chunk). Supported encodings: `FLOAT`, `S24_LE`, `S16_LE`, `S8` (`PCM_S8`), `U8`. Input files are parsed by libsndfile; use only files from trusted sources.
* `zero_offset` Set if the source file is in zero offset, which requires Fs/4 IF shifting.
* `blklen=<int>` Set block length in samples.
* `raw` Set if the file is raw binary.
* `format=<string>` Set the file format for the raw binary file. Supported formats: `U8_LE`, `S8_LE`, `S16_LE`, `S24_LE`, `FLOAT`

## SpyServer configuration options

`-t spyserver` receives an I/Q stream from an [Airspy SpyServer](https://airspy.com/download/) over TCP. The server can run an Airspy R2/Mini, an Airspy HF+, or an RTL-SDR. airspy-fmradion requests the I/Q stream only (no FFT or audio stream from the server) and decodes it locally.

* `host=<string>` Server host name, IPv4 address, or IPv6 address (default `127.0.0.1`)
* `port=<int>` Server TCP port (default `5555`)
* `freq=<int>` Frequency of the radio station in Hz (default 100M: `100000000`; a `k` suffix means 1000). It must be inside the I/Q center frequency range that the server reports.
* `srate=<int>` I/Q sample rate in Hz (a `k` suffix means 1000). It must be one of the rates the server offers: its maximum rate divided by a power of two. `list` lists the valid rates and exits. Default: the lowest offered rate at or above the demodulator rate (384 kHz for FM, 48 kHz for the other modes), or at or above twice the demodulator rate when the Fs/4 shift is on (see `ifshift`), among the rates that are whole numbers. A rate with a fraction, such as 92187.5 Hz from an Airspy HF+ server at 1.475 MHz divided by 16, is used only if no whole-number rate qualifies, because airspy-fmradion handles the rate as a whole number (92187 Hz, 5.4 ppm off); when such a rate is skipped, a startup line names it. If the server offers no such rate, the highest allowed rate is used with a warning. A rate below the demodulator rate is accepted with a warning; FM stereo and RDS quality degrade below 384 kHz.
* `decimation=<int>` Decimation stage, instead of `srate` (the rate is the maximum rate divided by 2 to the power of this value)
* `format=<string>` I/Q sample format: `auto`, `float`, `int24`, `int16`, or `uint8` (default `auto`: the format the server forces, if any; otherwise `uint8` for RTL-SDR and `int16` for the others). A format given here is requested unless the server forces another one.
* `gain=<int>` Gain index, from 0 to the maximum index of the device. Sent only if the server allows control; otherwise ignored with a warning. Not sent if not given.
* `blklen=<int>` Block length in samples, from 1024 to 65536; a `k` suffix means 1000 (default: the largest power of two not above 1/100 of the I/Q rate, within that range; 5 to 10 milliseconds of data at FM rates)
* `timeout=<int>` Timeout in milliseconds for the connection, the handshake, and receiving data (default `5000`)
* `dgain=<int>` Reserved for the server's digital gain (`IQ_DIGITAL_GAIN`). The key is accepted but not implemented: it is ignored with a warning and nothing is sent to the server.
* `ifshift=<string>` Fs/4 shift against the DC spike of zero-IF devices: `auto`, `on`, or `off` (default `auto`). With the shift, airspy-fmradion requests the I/Q center frequency `freq` minus 1/4 of the I/Q rate and shifts the stream back by the same amount, as it does for a local RTL-SDR, so the device's DC spike is moved out of the demodulator band. `auto` turns the shift on for zero-IF servers other than Airspy HF+: RTL-SDR servers, and servers of other device types at a maximum rate of 768 kHz or higher. Airspy R2 and Mini servers sample a real IF and an Airspy HF+ below 768 kHz uses a low IF, so they get no shift. An Airspy HF+ at 768 kHz or higher is zero IF, but libairspyhf removes its DC spike, so `auto` leaves the shift off there too (see the note on the startup tone below). The shift needs an I/Q rate of at least twice the demodulator rate (768 kHz for FM, 96 kHz for the other modes); with a lower rate (for example, a lower `srate`) `auto` turns it off with a warning, and `on` is an error. `on` forces the shift on any server; `off` disables it.

Notes:

* **Bandwidth.** The I/Q stream needs a network link that carries the rate of the table below. The Fs/4 shift doubles the default I/Q rate; for example, an RTL-SDR server at 2.4 MHz streams 1.2 MHz instead of 600 kHz for FM. An Airspy HF+ server at 768 kHz streams 384 kHz for FM by default, and 768 kHz with `ifshift=on`. `ifshift=off` restores the lower rate. With `format=auto`, an Airspy server streams `int16`. `format=float` doubles that rate and needs a wired network. On Wi-Fi or a slow link where `int16` loses data, use `format=uint8`. Lost data shows as sequence gaps (`SpyServer: IQ messages lost`) and as `SDR dropped samples` in the exit summary. The dynamic range of `uint8` is about 48 dB; it is adequate for NBFM, for AM, and for RTL-SDR servers.
* **Control.** If the server does not allow control, airspy-fmradion cannot change the gain, and the frequency must be inside the range around the device center frequency set by the server or by another client. If the server allows control and another client moves the frequency during reception, airspy-fmradion requests its own frequency again, up to 3 times in a row, and then warns and continues.
* **DC spike.** On a zero-IF server (see `ifshift`), a warning is printed when the device center frequency is within 5 kHz of the station frequency, because the device's DC spike, unless the server removes it, may then be inside the audio passband. If the server allows control, it tunes the device center to the requested I/Q center frequency; with the Fs/4 shift this is 1/4 of the I/Q rate away from the station, so no warning is printed. Without the shift the warning is printed at startup. Without control, the device center is set by the server or another client, and the warning depends on where it is. Low-IF servers (Airspy R2, Mini, and HF+ below 768 kHz) and Airspy HF+ servers at any rate get no warning.
* **Startup tone (Airspy HF+).** On an Airspy HF+ server at 768 kHz or higher without the Fs/4 shift (the default), AM can start with a 5 kHz tone of 0.13 to 0.2 s, at startup and after the server retunes. It comes from the DC removal of libairspyhf, which needs that long to settle after a retune. FM is not affected. `ifshift=on` moves it out of the audio, at twice the network rate.
* **Errors.** If the server closes the connection, sends no data for `timeout` milliseconds, or sends no I/Q samples for `timeout` milliseconds (while it still sends other messages), airspy-fmradion prints the reason and exits with status 1. It does not reconnect. Each message must arrive completely within `timeout` milliseconds, so a server that sends a message very slowly also gives this error. The first SIGINT or SIGTERM also ends the wait for the connection and for the handshake within about 100 ms; it does not interrupt the host name lookup. Messages caused by the server are limited to 5 lines per second, followed by a line with the number of suppressed messages, and the `DataBuffer: queue overflow` line to one per second.
* **Security.** The SpyServer protocol has no authentication and no encryption. Use it only on a trusted network, or through a tunnel such as SSH.

Bandwidth of the I/Q stream, without the message headers and the TCP/IP overhead (about 1 to 3 percent more):

| Format | Bytes per I/Q sample | 400 kHz (RTL-SDR, 3.2 MHz / 8) | 625 kHz (Airspy R2, 10 MHz / 16) | 737.5 kHz (Airspy HF+, 1.475 MHz / 2) |
| --- | --- | --- | --- | --- |
| `uint8` | 2 | 6.4 Mbit/s | 10.0 Mbit/s | 11.8 Mbit/s |
| `int16` | 4 | 12.8 Mbit/s | 20.0 Mbit/s | 23.6 Mbit/s |
| `int24` | 6 | 19.2 Mbit/s | 30.0 Mbit/s | 35.4 Mbit/s |
| `float` | 8 | 25.6 Mbit/s | 40.0 Mbit/s | 47.2 Mbit/s |

For AM and the other 48 kHz modes the rates are much lower; for example, an Airspy HF+ server at 92.1875 kHz (1.475 MHz / 16) needs 2.95 Mbit/s in `int16` and 5.9 Mbit/s in `float`.

Example:

```sh
# FM from a SpyServer on the local network, 16-bit signed integer WAV output
airspy-fmradion -t spyserver -q \
    -c host=192.168.1.10,port=5555,freq=82500000 \
    -W output_s16_le.wav
```

## Authors and contributors

* Joris van Rantwijk, primary author of SoftFM
* Edouard Griffiths, F4EXB, primary author of NGSoftFM (no longer involving in maintaining NGSoftFM)
* Kenji Rikitake, JJ1BDX, maintainer/developer/experimenter
* András Retzler, HA7ILM, for the former AF/IF AGC code in [csdr](https://github.com/simonyiszk/csdr)
* Youssef Touil, Airspy Founder, aka Twitter [@lambdaprog](https://twitter.com/lambdaprog/), for the intriguing exchange of Airspy product design details and the technical support
* [Iowa Hills Software](http://iowahills.com), for their FIR and IIR filter design tools
* [Brian Beezley, K6STI](https://k6sti.neocities.org/), for his comprehensive Web site of FM broadcasting reception expertise and the idea of [Quadrature Multipath Monitor](https://k6sti.neocities.org/qmm)
* [Ryuji Suzuki](https://github.com/rsuzuki0), for reviewing the FM multipath filter coefficients and suggesting putting more weight on picking up more previous samples from the reference point than the samples after
* [Teruhiko Hayashi, JA2SVZ](http://fpga.world.coocan.jp/FM/), the creator of FM FPGA Tuner popular in Japan, for reviewing the measurement results of FM broadcast reception of airspy-fmradion, and various constructive suggestions
* [Takehiro Sekine](https://github.com/bstalk), for suggesting using GNU Radio's [VOLK](https://www.libvolk.org/) for faster calculation, and implementing Filesource device driver
* [Takeru Ohta](https://github.com/sile), for his [Rust implementation](https://github.com/sile/dagc) of [Tisserand-Berviller AGC algorithm](https://hal.univ-lorraine.fr/hal-01397371/document)
* [Cameron Desrochers](https://github.com/cameron314), for his [readerwriterqueue](https://github.com/cameron314/readerwriterqueue) implementation of a single-producer-single-consumer lock-free queue for C++
* [Clayton Smith](https://github.com/argilo), for [a bugfix pull request to airspy-fmradion to find an uninitialized variable](https://github.com/jj1bdx/airspy-fmradion/pull/43) and his help during [bug tracking in VOLK](https://github.com/gnuradio/volk/pull/695).
* [Andrew Hardin](https://github.com/andrew-hardin), for [cmake-git-version-tracking](https://github.com/andrew-hardin/cmake-git-version-tracking.git)

## License

* As a whole package: GPLv3 (and later). See [LICENSE](LICENSE).
* Each source code file might state a GPLv3-compatible license.

## Usage of AI

* Claude Code is used to verify and fix the vulnerabilities of the code, and to improve the overall SDR design.
* Past bugfixes include GitHub Copilot suggestions.

[End of README.md]
