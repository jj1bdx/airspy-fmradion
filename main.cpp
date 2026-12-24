// airspy-fmradion - Software decoder for FM broadcast radio with RTL-SDR
//
// Copyright (C) 2013, Joris van Rantwijk.
// Copyright (C) 2015 Edouard Griffiths, F4EXB
// Copyright (C) 2018-2026 Kenji Rikitake, JJ1BDX
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, see http://www.gnu.org/licenses/gpl-2.0.html

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <fmt/format.h>
#include <getopt.h>
#include <memory>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <pthread.h>
#include <pthread/qos.h>
#endif // __APPLE__

#include "AirspyHFSource.h"
#include "AirspySource.h"
#include "AmDecode.h"
#include "AudioOutput.h"
#include "DataBuffer.h"
#include "DecodeStats.h"
#include "FileSource.h"
#include "FilterParameters.h"
#include "FineTuner.h"
#include "FmDecode.h"
#include "FourthConverterIQ.h"
#include "MovingAverage.h"
#include "NbfmDecode.h"
#include "RealtimeThread.h"
#include "RtlSdrSource.h"
#include "SoftFM.h"
#include "SpyServerSource.h"
#include "StatusPrinter.h"
#include "Utility.h"
#include "git.h"

// define this for enabling coefficient monitor functions
// #define COEFF_MONITOR 1

#define AIRSPY_FMRADION_VERSION "20261213-0"

// Flag to set graceful termination
// in process_signals()
static std::atomic_bool stop_flag(false);

// Number of termination signals received; a later one forces an exit.
static std::atomic<int> signal_count(0);

// Time of the first termination signal (CLOCK_MONOTONIC, nanoseconds).
// Written and read by the signal thread only.
static std::int64_t first_signal_ns = 0;

// A termination signal that arrives sooner than this after the first one is
// ignored, so a double Ctrl-C does not skip the normal cleanup of the output.
static constexpr std::int64_t second_signal_grace_ns = 1000000000;

// Return CLOCK_MONOTONIC in nanoseconds (async-signal-safe).
static std::int64_t monotonic_ns() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

static void usage() {
  std::string usage_string =
      "Usage: airspy-fmradion [options]\n"
      "  -m modtype     Modulation type:\n"
      "                   - fm (default)\n"
      "                   - nbfm\n"
      "                   - am\n"
      "                   - dsb\n"
      "                   - usb\n"
      "                   - lsb\n"
      "                   - cw (zeroed-in pitch: 500Hz)\n"
      "                   - wspr (USB 1500Hz +- 100Hz)\n"
      "  -t devtype     Device type:\n"
      "                   - rtlsdr: RTL-SDR devices\n"
      "                   - airspy: Airspy R2\n"
      "                   - airspyhf: Airspy HF+\n"
      "                   - filesource: File Source\n"
      "                   - spyserver: Airspy SpyServer (IQ over TCP)\n"
      "  -q             Quiet mode\n"
      "  -v             Show output/queue/SDR drop counters on the status "
      "line\n"
      "                 (a summary is printed at exit unless -q is used)\n"
      "  -c config      Comma separated key=value configuration pairs or just "
      "key for switches\n"
      "                 See below for valid values per device type\n"
      "  -d devidx      Device index, 'list' to show device list (default 0)\n"
      "                 any other value that is not an integer is an error\n"
      "  -M             Disable stereo decoding\n"
      "  -R filename    Write audio data as raw S16_LE samples\n"
      "                 use filename '-' to write to stdout\n"
      "  -F filename    Write audio data as raw FLOAT_LE samples\n"
      "                 use filename '-' to write to stdout\n"
      "  -W filename    Write audio data to RF64/WAV S16_LE file\n"
      "                 use filename '-' to write to stdout\n"
      "                 (Pipe is not supported)\n"
      "  -G filename    Write audio data to RF64/WAV FLOAT_LE file\n"
      "                 use filename '-' to write to stdout\n"
      "                 (Pipe is not supported)\n"
      "  -C filename    Write audio data to MP3 file\n"
      "                 of VBR -V 1\n"
      "                 use filename '-' to write to stdout\n"
      "  -P device_num  Play audio via PortAudio device index number\n"
      "                 use string '-' to specify the default PortAudio "
      "device\n"
      "  -L ms          Set PortAudio output suggested latency in "
      "milliseconds\n"
      "                 valid range: 1 to 100\n"
      "                 (default: floored at 40 milliseconds)\n"
      "                 (-L is ignored unless PortAudio output (-P) is "
      "used)\n"
      "  --portaudio-prefill ms\n"
      "                 Write ms of silence into the PortAudio output once,\n"
      "                 before the first audio block (a fixed cushion\n"
      "                 against stalls; adds ms of latency)\n"
      "                 valid range: 0 to 100 (default: 0 = off)\n"
      "                 clamped to the granted capacity minus one audio "
      "block\n"
      "                 (use with -L 8 to -L 10; ignored unless -P is used)\n"
      "  --portaudio-prefill-adapt ms\n"
      "                 On each PortAudio underflow, add 10 ms more silence\n"
      "                 until the total prefill reaches ms (never shrinks)\n"
      "                 valid range: 0 to 100 (default: 0 = off)\n"
      "                 (ignored unless PortAudio output (-P) is used)\n"
      "  --realtime     Give the decode thread a time-constraint scheduling\n"
      "                 policy, and an interval workgroup with PortAudio\n"
      "                 output (-P), and the SDR source threads a\n"
      "                 time-constraint policy (macOS only;\n"
      "                 ignored on other platforms)\n"
      "  -T filename    Write pulse-per-second timestamps\n"
      "                 use filename '-' to write to stdout\n"
      "  -X             Shift pilot phase (for Quadrature Multipath Monitor)\n"
      "                 (-X is ignored under mono mode (-M) and for\n"
      "                 modulation types other than fm)\n"
      "  -U             Set deemphasis to 75 microseconds (default: 50)\n"
      "                 (ignored for modulation types other than fm)\n"
      "  -f filtername  Filter type:\n"
      "                 For FM:\n"
      "                   - wide: same as default\n"
      "                   - default: none after conversion\n"
      "                   - medium:  +-156kHz\n"
      "                   - narrow:  +-121kHz\n"
      "                 For AM:\n"
      "                   - wide: +-9kHz\n"
      "                   - default: +-6kHz\n"
      "                   - medium:  +-4.5kHz\n"
      "                   - narrow:  +-3kHz\n"
      "                 For NBFM:\n"
      "                   - wide: +-20kHz, with +-17kHz deviation\n"
      "                   - default: +-10kHz\n"
      "                   - medium:  +-8kHz\n"
      "                   - narrow:  +-6.25kHz\n"
      "  -l dB          Set IF squelch level to minus given value of dB\n"
      "                 (range: 0 to 200)\n"
      "  -E stages      Enable multipath filter for FM (ignored for other\n"
      "                 modulation types)\n"
      "                 Size this to the echo delay spread\n"
      "                 (For stable reception only:\n"
      "                  turn off if reception becomes unstable)\n"
      "                 The value is between 1 to 1024\n"
      "  -r ppm         Set IF offset in ppm (range: within +-1000000ppm,\n"
      "                 exclusive)\n"
      "                 (This option affects output pitch and timing:\n"
      "                  use for the output timing compensation only!)\n"
      "\n"
      "Long options (--name) must be written in full; abbreviations are\n"
      "rejected. The values of -l, -r and -L accept the suffixes k, M and G\n"
      "(1k = 1000) and hexadecimal floating-point numbers.\n"
      "A second SIGINT, SIGQUIT or SIGTERM sent at least 1 s after the first\n"
      "one exits at once without closing the output; a second signal within\n"
      "1 s is ignored.\n"
      "\n"
      "Configuration options for RTL-SDR devices\n"
      "  freq=<int>     Frequency of radio station in Hz (default 100000000)\n"
      "                 valid values: 10M to 2.2G (working range depends on "
      "device)\n"
      "  srate=<int>    IF sample rate in Hz (default 1152000)\n"
      "                 (valid ranges: [900001, 3200000]))\n"
      "  gain=<float>   Set LNA gain in dB, or 'auto',\n"
      "                 or 'list' to just get a list of valid values (default "
      "auto)\n"
      "  blklen=<int>   Block length in IQ samples (default 16384);\n"
      "                 rounded down to a multiple of 4096, range 4096 to "
      "65536\n"
      "  agc            Enable RTL AGC mode (default disabled)\n"
      "  antbias        Enable antenna bias (default disabled)\n"
      "\n"
      "Configuration options for Airspy devices:\n"
      "  freq=<int>     Frequency of radio station in Hz (default 100000000)\n"
      "                 valid values: 24M to 1.8G\n"
      "  srate=<int>    IF sample rate in Hz. Depends on Airspy firmware and "
      "libairspy support\n"
      "                 Airspy firmware and library must support dynamic "
      "sample rate query. (default 10000000)\n"
      "  lgain=<int>    LNA gain in dB. 'list' to just get a list of valid "
      "values: (default 8)\n"
      "  mgain=<int>    Mixer gain in dB. 'list' to just get a list of valid "
      "values: (default 8)\n"
      "  vgain=<int>    VGA gain in dB. 'list' to just get a list of valid "
      "values: (default 8)\n"
      "  antbias        Enable antenna bias (default disabled)\n"
      "  lagc           Enable LNA AGC (default disabled)\n"
      "  magc           Enable mixer AGC (default disabled)\n"
      "\n"
      "Configuration options for Airspy HF devices:\n"
      "  freq=<int>     Frequency of radio station in Hz (default 100000000)\n"
      "                 valid values: 1k to 31M, and 60M to 260M\n"
      "  srate=<int>    IF sample rate in Hz.\n"
      "                 Depends on Airspy HF firmware and libairspyhf support\n"
      "                 Airspy HF firmware and library must support dynamic\n"
      "                 sample rate query.\n"
      "                 (default 384000, or 768000 if 384000 is unavailable)\n"
      "  hf_att=<int>   HF attenuation level and AGC control\n"
      "                 0: enable AGC, no attenuation\n"
      "                 1 ~ 8: disable AGC, apply attenuation of value * 6dB\n"
      "\n"
      "Configuration options for FileSource devices:\n"
      "  freq=<int>        Frequency of radio station in Hz\n"
      "  srate=<int>       IF sample rate in Hz.\n"
      "  filename=<string> Source file name.\n"
      "                    WAV encodings: FLOAT, S24_LE, S16_LE, S8, U8\n"
      "                    A WAV file must have two channels (I and Q).\n"
      "  zero_offset       Set if the source file is in zero offset,\n"
      "                    which requires Fs/4 IF shifting.\n"
      "  blklen=<int>      Set block length in samples.\n"
      "  raw               Set if the file is raw binary.\n"
      "  format=<string>   Set the file format for the raw binary file.\n"
      "                    (formats: U8_LE, S8_LE, S16_LE, S24_LE, FLOAT)\n"
      "\n"
      "Configuration options for SpyServer (IQ over TCP):\n"
      "  host=<string>     Server host name or IP address (default 127.0.0.1)\n"
      "  port=<int>        Server TCP port (default 5555)\n"
      "  freq=<int>        Frequency of radio station in Hz (default "
      "100000000)\n"
      "                    (a k suffix means 1000: 100000k)\n"
      "  srate=<int>       IQ sample rate in Hz; must be a rate the server\n"
      "                    offers ('list' to show them). Default: the lowest\n"
      "                    offered rate at or above the demodulator rate\n"
      "                    (384k for FM, 48k for the other modes), or\n"
      "                    twice that with the Fs/4 shift\n"
      "                    (a k suffix means 1000: 384k)\n"
      "  decimation=<int>  Decimation stage, instead of srate\n"
      "  format=<string>   IQ format: auto, float, int24, int16, uint8\n"
      "                    (default auto: int16, or uint8 for RTL-SDR)\n"
      "  gain=<int>        Gain index; sent only if the server allows "
      "control\n"
      "  blklen=<int>      Block length in samples (1024 to 65536; a k suffix\n"
      "                    means 1000)\n"
      "  timeout=<int>     Connect, handshake and receive timeout in ms\n"
      "                    (default 5000)\n"
      "  ifshift=<string>  Fs/4 shift against the DC spike: auto, on, off\n"
      "                    (default auto: on for RTL-SDR and other zero-IF\n"
      "                    servers at 768k and higher; off for Airspy HF+,\n"
      "                    R2 and Mini)\n"
      "\n";

  fmt::print(stderr, "{}", usage_string);
}

static void badarg(const char *label) {
  usage();
  fmt::println(stderr, "ERROR: Invalid argument for {}", label);
  exit(1);
}

// Return true if the libsndfile at run time can write MP3 (MPEG).
// sf_format_check() accepts MPEG even when libsndfile was built without
// LAME/mpg123, so enumerate the major formats instead.
static bool sndfile_has_mp3_support() {
  int count = 0;
  if (sf_command(nullptr, SFC_GET_FORMAT_MAJOR_COUNT, &count, sizeof(count)) !=
      0) {
    return false;
  }
  for (int i = 0; i < count; ++i) {
    SF_FORMAT_INFO info{};
    info.format = i;
    if (sf_command(nullptr, SFC_GET_FORMAT_MAJOR, &info, sizeof(info)) == 0 &&
        info.format == SF_FORMAT_MPEG) {
      return true;
    }
  }
  return false;
}

// Return the demodulator input rate in Hz for a modulation type. The IF
// resampler converts the source IQ stream to this rate, and is bypassed when
// the source rate already equals it.
static double demodulator_target_rate(ModType modtype) {
  switch (modtype) {
  case ModType::FM:
    return FmDecoder::sample_rate_if;
  case ModType::NBFM:
    return NbfmDecoder::internal_rate_pcm;
  case ModType::AM:
  case ModType::DSB:
  case ModType::USB:
  case ModType::LSB:
  case ModType::CW:
  case ModType::WSPR:
    return AmDecoder::internal_rate_pcm;
  }
  return 0.0; // unreachable
}

static bool get_device(std::vector<std::string> &devnames, DevType devtype,
                       std::unique_ptr<Source> &up_srcsdr, int devidx) {
  // Get device names.
  switch (devtype) {
  case DevType::RTLSDR:
    RtlSdrSource::get_device_names(devnames);
    break;
  case DevType::Airspy:
    AirspySource::get_device_names(devnames);
    break;
  case DevType::AirspyHF:
    AirspyHFSource::get_device_names(devnames);
    break;
  case DevType::FileSource:
    FileSource::get_device_names(devnames);
    break;
  case DevType::SpyServer:
    SpyServerSource::get_device_names(devnames);
    break;
  }

  if (devidx < 0 || (unsigned int)devidx >= devnames.size()) {
    if (devidx != -1) {
      fmt::println(stderr, "ERROR: invalid device index {}", devidx);
    }

    fmt::println(stderr, "Found {} devices:", (unsigned int)devnames.size());

    for (unsigned int i = 0; i < devnames.size(); i++) {
      fmt::println(stderr, "{:2}: {}", i, devnames[i]);
    }

    return false;
  }

  fmt::println(stderr, "using device {}: {}", devidx, devnames[devidx]);

  // Open receiver devices.
  switch (devtype) {
  case DevType::RTLSDR:
    up_srcsdr = std::make_unique<RtlSdrSource>(devidx);
    break;
  case DevType::Airspy:
    up_srcsdr = std::make_unique<AirspySource>(devidx);
    break;
  case DevType::AirspyHF:
    up_srcsdr = std::make_unique<AirspyHFSource>(devidx);
    break;
  case DevType::FileSource:
    up_srcsdr = std::make_unique<FileSource>(devidx);
    break;
  case DevType::SpyServer:
    up_srcsdr = std::make_unique<SpyServerSource>(devidx);
    break;
  }

  return true;
}

// Signal masks to let these signals handled by a dedicated thread.
static sigset_t old_signalmask, signalmask;

// Signal handling thread code, started from main().
// See APUE 3rd Figure 12.16.
static void *process_signals(void *arg) {
  (void)arg;
  int err, signum;
#ifdef __APPLE__
  // This thread only waits for signals; keep it off the high-QoS cores.
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#endif // __APPLE__
  for (;;) {
    // wait for a signal
    err = sigwait(&signalmask, &signum);
    if (err != 0) {
      fmt::println(stderr, "ERROR: sigwait failed, ({})", strerror(err));
      exit(1);
    }
    switch (signum) {
    case SIGINT:
    case SIGQUIT:
    case SIGTERM:
      stop_flag.store(true);
      if (signal_count.fetch_add(1) >= 1) {
        // A signal within the grace period of the first one is ignored
        // without a message: the normal shutdown is still running.
        if (monotonic_ns() - first_signal_ns < second_signal_grace_ns) {
          break;
        }
        // The first signal did not end the program: something blocks that
        // stop_flag cannot interrupt. Exit at once; destructors do not run,
        // so an output file may lack its final header update or encoder tail.
        static const char msg[] =
            "\nSecond termination signal: exiting without cleanup\n";
        (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(128 + signum);
      }
      first_signal_ns = monotonic_ns();
      psignal(signum, "\nStopping by getting signal");
      break;
    default:
      psignal(signum, "\nERROR: unexpected signal");
      exit(1);
    }
  }
}

// Long-only option codes (no short option letter).
enum { OPT_PA_PREFILL = 0x100, OPT_PA_PREFILL_ADAPT, OPT_REALTIME };

// Print the one-line exit summary of the loss/underrun counters.
static void print_summary(const AudioOutput &output,
                          const DataBuffer<IQSample> &buffer,
                          const Source &source, const DecodeStats &decode) {
  fmt::print(stderr, "Summary: ");
  const AudioOutput::Telemetry t = output.telemetry();
  if (t.capacity_frames >= 0 && t.min_free_frames >= 0) {
    fmt::print(stderr, "PortAudio underflows={}", t.underflows);
    if (t.startup_underflows > 0) {
      fmt::print(stderr, " (+{} at start)", t.startup_underflows);
    }
    fmt::print(stderr, " max ring fill={:.1f}/{:.1f}ms; ",
               AudioOutput::frames_to_ms(t.capacity_frames - t.min_free_frames,
                                         t.sample_rate),
               AudioOutput::frames_to_ms(t.capacity_frames, t.sample_rate));
    if (t.max_pre_free_frames >= 0) {
      fmt::print(stderr, "min ring fill={:.1f}ms; ",
                 AudioOutput::frames_to_ms(
                     t.capacity_frames - t.max_pre_free_frames, t.sample_rate));
    }
    if (t.device_buffer_start_frames >= 0) {
      fmt::print(stderr, "device IO buffer={} frames; ",
                 t.device_buffer_start_frames);
      if (t.device_buffer_frames >= 0 &&
          t.device_buffer_frames != t.device_buffer_start_frames) {
        fmt::print(stderr, "(now {}) ", t.device_buffer_frames);
      }
    }
    if (t.prefill_frames > 0) {
      fmt::print(stderr, "prefill={:.1f}ms; ",
                 AudioOutput::frames_to_ms(t.prefill_frames, t.sample_rate));
    }
  }
  fmt::println(stderr,
               "DataBuffer queue={} max={} dropped blocks={}; "
               "SDR dropped samples={}",
               buffer.queue_size(), buffer.max_queue_size(),
               buffer.dropped_blocks(), source.dropped_samples());

  // Timing: the wake latency is push to pull return for blocks that arrived
  // while the decode thread was waiting; the backlog age is the same for
  // blocks that were already queued.
  const DataBufferStats b = buffer.stats();
  const DecodeStats::Snapshot d = decode.snapshot();
  fmt::print(stderr, "Summary: wake latency n={} max={}", b.wake_count,
             format_ns(b.wake_max_ns));
  for (std::size_t i = 0; i < b.wake_over.size(); i++) {
    fmt::print(stderr, " >{}ms={}", DataBufferStats::wake_thresholds_ms[i],
               b.wake_over[i]);
  }
  fmt::print(stderr, "; histogram [us):");
  for (std::size_t i = 0; i < b.wake_hist.size(); i++) {
    if (b.wake_hist[i] == 0) {
      continue;
    }
    const std::uint64_t lo = (i == 0) ? 0 : (1ULL << (i - 1));
    if (i + 1 == b.wake_hist.size()) {
      fmt::print(stderr, " {}+:{}", lo, b.wake_hist[i]);
    } else {
      fmt::print(stderr, " {}-{}:{}", lo, 1ULL << i, b.wake_hist[i]);
    }
  }
  fmt::println(stderr, "");
  fmt::println(stderr,
               "Summary: backlog pulls={} max age={}; push gap max={} "
               ">1.5x period={} >3x period={}",
               b.backlog_count, format_ns(b.backlog_max_ns),
               format_ns(b.gap_max_ns), b.gap_over_1_5, b.gap_over_3);
  if (d.blocks > 0) {
    fmt::print(stderr,
               "Summary: decode blocks={} period={} mean={} max={} "
               ">period={}",
               d.blocks, format_ns(d.period_ns),
               format_ns(d.total_ns / d.blocks), format_ns(d.max_ns),
               d.over_period);
    if (d.computation_ns > 0) {
      fmt::print(stderr, " >computation({})={}; realtime policy {}",
                 format_ns(d.computation_ns), d.over_computation,
                 d.policy_lost ? fmt::format("LOST (noticed at block {})",
                                             d.policy_lost_block)
                               : std::string("held"));
    }
    fmt::println(stderr, "");
  }
  if (d.writes > 0) {
    fmt::println(stderr,
                 "Summary: output write n={} mean={} max={} (block {}) "
                 ">period={}",
                 d.writes, format_ns(d.write_total_ns / d.writes),
                 format_ns(d.write_max_ns), d.write_max_block,
                 d.write_over_period);
  }
}

// Main program.

// The source buffer and the source are owned by main(), which stops the source
// when this function throws.
static int run(int argc, char **argv, DataBuffer<IQSample> &source_buffer,
               std::unique_ptr<Source> &up_srcsdr) {
#ifdef __APPLE__
  // Before any thread exists, so threads created later inherit the QoS class.
  if (const int qos_err =
          pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0)) {
    fmt::println(stderr, "WARNING: can not set thread QoS ({})",
                 strerror(qos_err));
  }
#endif // __APPLE__

  int devidx = 0;
  int pcmrate = FmDecoder::sample_rate_pcm;
  bool stereo = true;
  OutputMode outmode = OutputMode::RAW_INT16;
  std::string filename("-");
  int portaudiodev = -1;
  // Sentinel: no -L/--portaudio-latency given, use PortAudio's
  // platform-default suggestedLatency (computed inside PortAudioOutput).
  double portaudio_latency_ms = -1.0;
  // PortAudio prefill (--portaudio-prefill) and its adaptive cap
  // (--portaudio-prefill-adapt) in milliseconds; 0 = off.
  double portaudio_prefill_ms = 0.0;
  double portaudio_prefill_adapt_ms = 0.0;
  // Real-time scheduling of the decode thread (--realtime); macOS only.
  bool realtime = false;
  bool quietmode = false;
  bool verbosemode = false;
  std::string ppsfilename;
  FILE *ppsfile = nullptr;
  bool enable_squelch = false;
  double squelch_level_db = 150.0;
  bool pilot_shift = false;
  bool deemphasis_na = false;
  int multipathfilter_stages = 0;
  bool ifrate_offset_enable = false;
  double ifrate_offset_ppm = 0;
  std::string config_str;
  std::string devtype_str;
  DevType devtype;
  std::string modtype_str("fm");
  ModType modtype = ModType::FM;
  std::string filtertype_str("default");
  FilterType filtertype = FilterType::Default;
  std::vector<std::string> devnames;
  int err;
  pthread_t sigmask_thread_id;

  // Perform signal mask on SIGINT, SIGQUIT, and SIGTERM.
  // See APUE 3rd Figure 12.16.
  sigemptyset(&signalmask);
  sigaddset(&signalmask, SIGINT);
  sigaddset(&signalmask, SIGQUIT);
  sigaddset(&signalmask, SIGTERM);
  if ((err = pthread_sigmask(SIG_BLOCK, &signalmask, &old_signalmask)) != 0) {
    fmt::println(stderr, "ERROR: can not mask signals ({})", strerror(err));
    exit(1);
  }
  // Start thread to catch the masked signals.
  err = pthread_create(&sigmask_thread_id, NULL, process_signals, 0);
  if (err != 0) {
    fmt::println(stderr,
                 "ERROR: unable to create pthread of process_signals({})",
                 strerror(err));
    exit(1);
  }

  // Print starting messages.
  fmt::println(stderr, "airspy-fmradion Version {}", AIRSPY_FMRADION_VERSION);
  fmt::print(stderr, "Software FM/AM radio for ");
  fmt::println(stderr, "Airspy R2, Airspy HF+, and RTL-SDR");
  if (git::IsPopulated()) {
    fmt::print(stderr, "Git Commit SHA1: {:.{}}", git::CommitSHA1().data(),
               static_cast<int>(git::CommitSHA1().length()));
    if (git::AnyUncommittedChanges()) {
      fmt::print(stderr, " with uncommitted changes");
    }
    fmt::println(stderr, "");
    fmt::println(stderr, "Git branch: {:.{}}", git::Branch().data(),
                 static_cast<int>(git::Branch().length()));
  } else {
    fmt::println(stderr, "Git commit unknown");
  }
  fmt::println(stderr, "VOLK Version = {}.{}.{}", VOLK_VERSION_MAJOR,
               VOLK_VERSION_MINOR, VOLK_VERSION_MAINT);

  const struct option longopts[] = {
      {"modtype", required_argument, nullptr, 'm'},
      {"devtype", required_argument, nullptr, 't'},
      {"quiet", no_argument, nullptr, 'q'},
      {"verbose", no_argument, nullptr, 'v'},
      {"config", required_argument, nullptr, 'c'},
      {"dev", required_argument, nullptr, 'd'},
      {"mono", no_argument, nullptr, 'M'},
      {"raw", required_argument, nullptr, 'R'},
      {"float", required_argument, nullptr, 'F'},
      {"wav", required_argument, nullptr, 'W'},
      {"wavfloat", required_argument, nullptr, 'G'},
      {"play", required_argument, nullptr, 'P'},
      {"portaudio-latency", required_argument, nullptr, 'L'},
      {"portaudio-prefill", required_argument, nullptr, OPT_PA_PREFILL},
      {"portaudio-prefill-adapt", required_argument, nullptr,
       OPT_PA_PREFILL_ADAPT},
      {"realtime", no_argument, nullptr, OPT_REALTIME},
      {"pps", required_argument, nullptr, 'T'},
      {"pilotshift", no_argument, nullptr, 'X'},
      {"usa", no_argument, nullptr, 'U'},
      {"filtertype", required_argument, nullptr, 'f'},
      {"squelch", required_argument, nullptr, 'l'},
      {"multipathfilter", required_argument, nullptr, 'E'},
      {"ifrateppm", required_argument, nullptr, 'r'},
      {"mp3fmaudio", required_argument, nullptr, 'C'},
      {nullptr, no_argument, nullptr, 0}};

  int c, longindex;

  const char *optstring = "m:t:c:d:MR:F:W:G:f:l:P:L:T:qvXUE:r:C:";

  for (;;) {
    const int arg_index = optind;
    c = getopt_long(argc, argv, optstring, longopts, &longindex);
    if (c < 0) {
      break;
    }
    // getopt_long() accepts any unambiguous prefix of a long option name
    // (--pl for --play). Require the full name.
    if (c != '?' && arg_index < argc &&
        strncmp(argv[arg_index], "--", 2) == 0 && argv[arg_index][2] != '\0') {
      const char *given = argv[arg_index] + 2;
      const char *full = longopts[longindex].name;
      const size_t full_length = strlen(full);
      if (strncmp(given, full, full_length) != 0 ||
          (given[full_length] != '\0' && given[full_length] != '=')) {
        fmt::println(stderr,
                     "ERROR: '{}' is not accepted; use the full option name "
                     "'--{}'",
                     argv[arg_index], full);
        exit(1);
      }
    }
    switch (c) {
    case 'm':
      modtype_str.assign(optarg);
      break;
    case 't':
      devtype_str.assign(optarg);
      break;
    case 'c':
      config_str.assign(optarg);
      break;
    case 'd':
      // 'list' shows the device list; anything else must be a number.
      if (strcmp(optarg, "list") == 0) {
        devidx = -1;
      } else if (!Utility::parse_int(optarg, devidx)) {
        badarg("-d");
      }
      break;
    case 'M':
      stereo = false;
      break;
    case 'R':
      outmode = OutputMode::RAW_INT16;
      filename = optarg;
      break;
    case 'F':
      outmode = OutputMode::RAW_FLOAT32;
      filename = optarg;
      break;
    case 'W':
      outmode = OutputMode::WAV_INT16;
      filename = optarg;
      break;
    case 'G':
      outmode = OutputMode::WAV_FLOAT32;
      filename = optarg;
      break;
    case 'f':
      filtertype_str.assign(optarg);
      break;
    case 'l':
      // 0 to 200 dB: beyond that, 10^(-dB/20) underflows toward 0 and the
      // squelch would never close.
      if (!Utility::parse_dbl(optarg, squelch_level_db) ||
          squelch_level_db < 0 || squelch_level_db > 200.0) {
        badarg("-l");
      }
      enable_squelch = true;
      break;
    case 'P':
      outmode = OutputMode::PORTAUDIO;
      if (0 == strcmp(optarg, "-")) {
        portaudiodev = -1;
      } else if (!Utility::parse_int(optarg, portaudiodev) ||
                 portaudiodev < 0) {
        badarg("-P");
      }
      break;
    case 'L':
      if (!Utility::parse_dbl(optarg, portaudio_latency_ms) ||
          portaudio_latency_ms < 1.0 || portaudio_latency_ms > 100.0) {
        badarg("-L");
      }
      break;
    case OPT_PA_PREFILL:
      if (!Utility::parse_dbl(optarg, portaudio_prefill_ms) ||
          portaudio_prefill_ms < 0.0 || portaudio_prefill_ms > 100.0) {
        badarg("--portaudio-prefill");
      }
      break;
    case OPT_PA_PREFILL_ADAPT:
      if (!Utility::parse_dbl(optarg, portaudio_prefill_adapt_ms) ||
          portaudio_prefill_adapt_ms < 0.0 ||
          portaudio_prefill_adapt_ms > 100.0) {
        badarg("--portaudio-prefill-adapt");
      }
      break;
    case OPT_REALTIME:
      realtime = true;
      break;
    case 'T':
      ppsfilename = optarg;
      break;
    case 'q':
      quietmode = true;
      break;
    case 'v':
      verbosemode = true;
      break;
    case 'X':
      pilot_shift = true;
      break;
    case 'U':
      deemphasis_na = true;
      break;
    case 'E':
      if (!Utility::parse_int(optarg, multipathfilter_stages) ||
          multipathfilter_stages < 1 || multipathfilter_stages > 1024) {
        badarg("-E");
      }
      break;
    case 'r':
      ifrate_offset_enable = true;
      // Reject the degenerate endpoints: -1000000 ppm would multiply
      // the IF rate by exactly zero.
      if (!Utility::parse_dbl(optarg, ifrate_offset_ppm) ||
          std::fabs(ifrate_offset_ppm) >= 1000000.0) {
        badarg("-r");
      }
      break;
    case 'C':
      outmode = OutputMode::MP3_FMAUDIO;
      filename = optarg;
      break;
    default:
      usage();
      fmt::println(stderr, "ERROR: Invalid command line options");
      exit(1);
    }
  }

  if (optind < argc) {
    usage();
    fmt::println(stderr, "ERROR: Unexpected command line options");
    exit(1);
  }

  double squelch_level;
  if (enable_squelch) {
    squelch_level = pow(10.0, -(squelch_level_db / 20.0));
  } else {
    squelch_level = 0;
  }

  if (strcasecmp(devtype_str.c_str(), "rtlsdr") == 0) {
    devtype = DevType::RTLSDR;
  } else if (strcasecmp(devtype_str.c_str(), "airspy") == 0) {
    devtype = DevType::Airspy;
  } else if (strcasecmp(devtype_str.c_str(), "airspyhf") == 0) {
    devtype = DevType::AirspyHF;
  } else if (strcasecmp(devtype_str.c_str(), "filesource") == 0) {
    devtype = DevType::FileSource;
  } else if (strcasecmp(devtype_str.c_str(), "spyserver") == 0) {
    devtype = DevType::SpyServer;
  } else {
    fmt::println(
        stderr,
        "ERROR: wrong device type (-t option) must be one of the following:");
    fmt::println(stderr,
                 "        rtlsdr, airspy, airspyhf, filesource, spyserver");
    exit(1);
  }

  if (strcasecmp(modtype_str.c_str(), "fm") == 0) {
    modtype = ModType::FM;
  } else if (strcasecmp(modtype_str.c_str(), "nbfm") == 0) {
    modtype = ModType::NBFM;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "am") == 0) {
    modtype = ModType::AM;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "dsb") == 0) {
    modtype = ModType::DSB;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "usb") == 0) {
    modtype = ModType::USB;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "lsb") == 0) {
    modtype = ModType::LSB;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "cw") == 0) {
    modtype = ModType::CW;
    stereo = false;
  } else if (strcasecmp(modtype_str.c_str(), "wspr") == 0) {
    modtype = ModType::WSPR;
    stereo = false;
  } else {
    fmt::println(stderr, "Modulation type string unsupported");
    exit(1);
  }

  if (strcasecmp(filtertype_str.c_str(), "default") == 0) {
    filtertype = FilterType::Default;
  } else if (strcasecmp(filtertype_str.c_str(), "medium") == 0) {
    filtertype = FilterType::Medium;
  } else if (strcasecmp(filtertype_str.c_str(), "narrow") == 0) {
    filtertype = FilterType::Narrow;
  } else if (strcasecmp(filtertype_str.c_str(), "wide") == 0) {
    filtertype = FilterType::Wide;
  } else {
    fmt::println(stderr, "Filter type string unsupported");
    exit(1);
  }

  // -E, -X and -U act on FM only.
  if (modtype != ModType::FM) {
    if (multipathfilter_stages > 0) {
      fmt::println(stderr, "WARNING: -E is ignored unless the modulation "
                           "type is fm");
    }
    if (pilot_shift) {
      fmt::println(stderr, "WARNING: -X is ignored unless the modulation "
                           "type is fm");
    }
    if (deemphasis_na) {
      fmt::println(stderr, "WARNING: -U is ignored unless the modulation "
                           "type is fm");
    }
  }

  if (!get_device(devnames, devtype, up_srcsdr, devidx)) {
    exit(1);
  }

  if (!(*up_srcsdr)) {
    fmt::println(stderr, "ERROR source: {}", up_srcsdr->error());
    exit(1);
  }

  // Tell the source the demodulator input rate; a source may use it to choose
  // a default sample rate in configure().
  const double target_rate = demodulator_target_rate(modtype);
  up_srcsdr->set_target_rate(target_rate);
  // The first termination signal sets stop_flag; a source that waits for a
  // connection or a handshake in configure() checks it and gives up.
  up_srcsdr->set_cancel_flag(&stop_flag);

  // Configure device and start streaming.
  if (!up_srcsdr->configure(config_str)) {
    fmt::println(stderr, "ERROR: configuration: {}", up_srcsdr->error());
    exit(1);
  }

  const double freq = up_srcsdr->get_configured_frequency();
  fmt::print(stderr, "tuned for {:.7g} [MHz]", freq * 1.0e-6);
  const double tuner_freq = up_srcsdr->get_frequency();
  if (std::fabs(tuner_freq - freq) > 1.0) {
    fmt::print(stderr, ", device tuned for {:.7g} [MHz]", tuner_freq * 1.0e-6);
  }
  fmt::println(stderr, "");

  double ifrate = up_srcsdr->get_sample_rate();
  // Rate of the arriving blocks, before the ppm adjustment below.
  const double source_rate = ifrate;

  unsigned int if_blocksize;

  const bool enable_fs_fourth_downconverter = !(up_srcsdr->is_low_if());

  bool enable_downsampling = true;
  double if_decimation_ratio = 1.0;

  // Configure blocksize.
  switch (devtype) {
  case DevType::Airspy:
    if_blocksize = 65536;
    break;
  case DevType::AirspyHF:
    // Common settings.
    if_blocksize = 2048;
    break;
  case DevType::RTLSDR:
    if_blocksize = 16384;
    break;
  case DevType::FileSource:
    if_blocksize = 2048;
    break;
  case DevType::SpyServer:
    // Sets only the status refresh interval; the source derives its own
    // block length from the IQ rate.
    if_blocksize = 2048;
    break;
  }

  // Status refresh rate.
  // TODO: ~0.1sec / display (should be tuned)
  const unsigned int stat_rate =
      std::max(1u, (unsigned int)((double)ifrate / (double)if_blocksize / 9.0));
  fmt::println(stderr, "stat_rate = {}", stat_rate);

  // IF rate compensation if requested.
  if (ifrate_offset_enable) {
    ifrate *= 1.0 + (ifrate_offset_ppm / 1000000.0);
  }
  // The resamplers require strictly positive sample rates.
  if (!(ifrate > 0)) {
    fmt::println(stderr, "ERROR: IF sample rate must be positive: {:.9g} [Hz]",
                 ifrate);
    exit(1);
  }

  // Configure if_decimation_ratio.
  if_decimation_ratio = ifrate / target_rate;

  // Show decoding modulation type.
  fmt::println(stderr, "Decoding modulation type: {}", modtype_str);
  if (enable_squelch) {
    fmt::println(stderr, "IF Squelch level: {:.9g} [dB]",
                 20 * log10(squelch_level));
  }

  const double demodulator_rate = ifrate / if_decimation_ratio;
  const double total_decimation_ratio = ifrate / pcmrate;
  const double audio_decimation_ratio = demodulator_rate / pcmrate;

  // Guard the IF resampler against extreme upsampling ratios (e.g. -r): r8brain
  // buffer sizes scale with the ratio and its int lengths overflow; 64x is far
  // above any legitimate use. See doc/FIXES_CLAUDE_20260610.md (X2).
  constexpr double max_if_upsampling_ratio = 64.0;
  if (demodulator_rate / ifrate > max_if_upsampling_ratio) {
    fmt::println(stderr,
                 "ERROR: IF sample rate {:.9g} [Hz] is too low for "
                 "demodulator rate {:.9g} [Hz]",
                 ifrate, demodulator_rate);
    exit(1);
  }

  // Display ifrate compensation if applicable.
  if (ifrate_offset_enable) {
    fmt::println(stderr, "IF sample rate shifted by: {:.9g} [ppm]",
                 ifrate_offset_ppm);
  }

  // Display filter configuration.
  fmt::print(stderr, "IF sample rate: {:.9g} [Hz], ", ifrate);
  fmt::println(stderr, "IF decimation: / {:.9g}", if_decimation_ratio);
  fmt::print(stderr, "Demodulator rate: {:.8g} [Hz], ", demodulator_rate);
  fmt::println(stderr, "audio decimation: / {:.9g}", audio_decimation_ratio);

  up_srcsdr->print_specific_parms();

  // Open the PPS file and the audio output only now, after the source is
  // configured and the rates are checked: a failed configuration must not
  // truncate an existing output file.
  // Open PPS file.
  if (!ppsfilename.empty()) {
    if (ppsfilename == "-") {
      fmt::println(stderr, "writing pulse-per-second markers to stdout");
      ppsfile = stdout;
    } else {
      fmt::println(stderr, "writing pulse-per-second markers to '{}'",
                   ppsfilename);
      int pps_fd =
          open(ppsfilename.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
      if (pps_fd < 0) {
        fmt::println(stderr, "ERROR: can not open '{}' ({})", ppsfilename,
                     strerror(errno));
        exit(1);
      }
      ppsfile = fdopen(pps_fd, "w");
      if (ppsfile == nullptr) {
        fmt::println(stderr, "ERROR: can not open '{}' ({})", ppsfilename,
                     strerror(errno));
        exit(1);
      }
    }

    switch (modtype) {
    case ModType::FM:
      fmt::println(ppsfile, "# pps_index sample_index unix_time if_level");
      break;
    case ModType::NBFM:
    case ModType::AM:
    case ModType::DSB:
    case ModType::USB:
    case ModType::LSB:
    case ModType::CW:
    case ModType::WSPR:
      fmt::println(ppsfile, "# block unix_time if_level");
      break;
    }
    fflush(ppsfile);
  }

  // Prepare output writer.
  std::unique_ptr<AudioOutput> audio_output;

  // Convert the user-supplied PortAudio latency from milliseconds (-L)
  // to seconds (PaTime); -1.0 means "unset", signaling PortAudioOutput
  // to fall back to its platform-default-plus-floor logic.
  PaTime portaudio_suggested_latency =
      (portaudio_latency_ms >= 0.0) ? (portaudio_latency_ms / 1000.0) : -1.0;

  // Set output device first, then print the configuration to stderr.
  switch (outmode) {
  case OutputMode::RAW_INT16:
    audio_output = std::make_unique<SndfileOutput>(
        filename, pcmrate, stereo,
        SF_FORMAT_RAW | SF_FORMAT_PCM_16 | SF_ENDIAN_LITTLE);
    fmt::println(
        stderr,
        "writing raw 16-bit integer little-endian audio samples to '{}'",
        filename);
    break;
  case OutputMode::RAW_FLOAT32:
    audio_output = std::make_unique<SndfileOutput>(
        filename, pcmrate, stereo,
        SF_FORMAT_RAW | SF_FORMAT_FLOAT | SF_ENDIAN_LITTLE);
    fmt::println(stderr,
                 "writing raw 32-bit float little-endian audio samples to '{}'",
                 filename);
    break;
  case OutputMode::WAV_INT16:
    audio_output = std::make_unique<SndfileOutput>(
        filename, pcmrate, stereo,
        SF_FORMAT_RF64 | SF_FORMAT_PCM_16 | SF_ENDIAN_LITTLE);
    fmt::println(stderr, "writing RF64/WAV int16 audio samples to '{}'",
                 filename);
    break;
  case OutputMode::WAV_FLOAT32:
    audio_output = std::make_unique<SndfileOutput>(
        filename, pcmrate, stereo,
        SF_FORMAT_RF64 | SF_FORMAT_FLOAT | SF_ENDIAN_LITTLE);
    fmt::println(stderr, "writing RF64/WAV float32 audio samples to '{}'",
                 filename);
    break;
  case OutputMode::PORTAUDIO:
    audio_output = std::make_unique<PortAudioOutput>(
        portaudiodev, pcmrate, stereo, portaudio_suggested_latency,
        portaudio_prefill_ms, portaudio_prefill_adapt_ms);
    if (!(*audio_output)) {
      // The device name is empty here; the error is reported after the switch.
      break;
    }
    if (portaudiodev == -1) {
      fmt::print(stderr, "playing audio to PortAudio default device: ");
    } else {
      fmt::print(stderr,
                 "playing audio to PortAudio device {}: ", portaudiodev);
    }
    fmt::println(stderr, "name '{}'", audio_output->get_device_name());
    if (portaudio_prefill_ms > 0) {
      fmt::println(stderr, "PortAudio prefill: {} [ms]", portaudio_prefill_ms);
    }
    if (portaudio_prefill_adapt_ms > 0) {
      fmt::println(stderr, "PortAudio prefill adapt: {} [ms]",
                   portaudio_prefill_adapt_ms);
      if (portaudio_prefill_adapt_ms <= portaudio_prefill_ms) {
        fmt::println(stderr, "WARNING: --portaudio-prefill-adapt is not above "
                             "--portaudio-prefill; no silence will be added on "
                             "underflow");
      }
    }
    break;
  case OutputMode::MP3_FMAUDIO:
    if (!sndfile_has_mp3_support()) {
      fmt::println(stderr,
                   "ERROR: -C requires MP3 (MPEG Layer III) support, which {} "
                   "lacks; rebuild libsndfile with LAME and mpg123",
                   sf_version_string());
      exit(1);
    }
    audio_output = std::make_unique<SndfileOutput>(
        filename, pcmrate, stereo, SF_FORMAT_MPEG | SF_FORMAT_MPEG_LAYER_III);
    fmt::println(stderr, "writing MP3 FM-broadcast audio samples to '{}'",
                 filename);
    break;
  }

  if (!(*audio_output)) {
    fmt::println(stderr, "ERROR: AudioOutput: {}", audio_output->error());
    exit(1);
  }

  // Start reading from device in separate thread.
  up_srcsdr->set_realtime(realtime, quietmode);
  up_srcsdr->set_status_line(!quietmode);
  if (up_srcsdr->start(&source_buffer, &stop_flag)) {
    // --realtime: no thread may be created until the source has applied
    // its policy; a failed start is handled below.
    up_srcsdr->wait_realtime_ready();
  }

  // Reported by GitHub @bstalk: (!up_srcadr) doesn't work for gcc of Debian.
  if (!(*up_srcsdr)) {
    // stop() joins the source thread and collects its error message; without
    // it error() is empty and the thread would still be joinable at exit.
    up_srcsdr->stop();
    fmt::println(stderr, "ERROR: source: {}", up_srcsdr->error());
    audio_output->output_close();
    exit(1);
  }

  // Prevent aliasing at very low output sample rates.
  double deemphasis = deemphasis_na ? FmDecoder::deemphasis_time_na
                                    : FmDecoder::deemphasis_time_eu;

  // Prepare Fs/4 downconverter.
  FourthConverterIQ fourth_downconverter(false);

  IfResampler if_resampler(ifrate,          // input_rate
                           demodulator_rate // output_rate
  );
  enable_downsampling = (ifrate != demodulator_rate);

  IQSampleCoeff amfilter_coeff;
  bool fmfilter_enable;
  IQSampleCoeff fmfilter_coeff;
  IQSampleCoeff nbfmfilter_coeff;

  switch (filtertype) {
  case FilterType::Default:
    amfilter_coeff = FilterParameters::jj1bdx_am_48khz_default;
    fmfilter_enable = false;
    fmfilter_coeff = FilterParameters::delay_3taps_only_iq;
    nbfmfilter_coeff = FilterParameters::jj1bdx_nbfm_48khz_default;
    break;
  case FilterType::Medium:
    amfilter_coeff = FilterParameters::jj1bdx_am_48khz_medium;
    fmfilter_enable = true;
    fmfilter_coeff = FilterParameters::jj1bdx_fm_384kHz_medium;
    nbfmfilter_coeff = FilterParameters::jj1bdx_nbfm_48khz_medium;
    break;
  case FilterType::Narrow:
    amfilter_coeff = FilterParameters::jj1bdx_am_48khz_narrow;
    fmfilter_enable = true;
    fmfilter_coeff = FilterParameters::jj1bdx_fm_384kHz_narrow;
    nbfmfilter_coeff = FilterParameters::jj1bdx_nbfm_48khz_narrow;
    break;
  case FilterType::Wide:
    amfilter_coeff = FilterParameters::jj1bdx_am_48khz_wide;
    fmfilter_enable = false;
    fmfilter_coeff = FilterParameters::delay_3taps_only_iq;
    nbfmfilter_coeff = FilterParameters::jj1bdx_nbfm_48khz_wide;
    break;
  }

  // Prepare AM decoder.
  AmDecoder am(amfilter_coeff, // amfilter_coeff
               modtype         // mode
  );

  // Prepare FM decoder.
  FmDecoder fm(fmfilter_enable, // fmfilter_enable
               fmfilter_coeff,  // fmfilter_coeff
               stereo,          // stereo
               deemphasis,      // deemphasis,
               pilot_shift,     // pilot_shift
               static_cast<unsigned int>(multipathfilter_stages)
               // multipath_stages
  );

  // Prepare narrow band FM decoder.
  NbfmDecoder nbfm(nbfmfilter_coeff,            // nbfmfilter_coeff
                   NbfmDecoder::freq_dev_normal // freq_dev
  );

  // Initialize moving average object for FM ppm monitoring.
  switch (modtype) {
  case ModType::FM:
  case ModType::NBFM:
    fmt::print(stderr, "audio sample rate: {} [Hz],", pcmrate);
    fmt::println(stderr, " audio bandwidth: {} [Hz]",
                 (unsigned int)FmDecoder::bandwidth_pcm);
    fmt::println(stderr, "audio totally decimated from IF by: {:.9g}",
                 total_decimation_ratio);
    break;
  case ModType::AM:
  case ModType::DSB:
  case ModType::USB:
  case ModType::LSB:
  case ModType::CW:
  case ModType::WSPR:
    fmt::println(stderr, "AM demodulator deemphasis: {:.9g} [µs]",
                 AmDecoder::deemphasis_time);
    break;
  }
  if (modtype == ModType::FM) {
    fmt::println(stderr, "FM demodulator deemphasis: {:.9g} [µs]", deemphasis);
    if (multipathfilter_stages > 0) {
      fmt::println(stderr, "FM IF multipath filter enabled, stages: {}",
                   multipathfilter_stages);
    }
  }
  fmt::println(stderr, "Filter type: {}", filtertype_str);

  // Initialize moving average object for FM ppm monitoring.
  const unsigned int ppm_average_stages = 100;
  MovingAverage<float> ppm_average(ppm_average_stages, 0.0f);

  // Initialize moving average object for FM stereo pilot level monitoring.
  const unsigned int pilot_level_average_stages = 10;
  MovingAverage<float> pilot_level_average(pilot_level_average_stages, 0.0f);

  // Lowest FM stereo pilot coherence since the last status update.
  double pilot_coherence_min = 1.0;

  // Set when a write to the audio output fails during the run.
  bool output_failed = false;

  float audio_level = 0;
  double block_time = Utility::get_time();

  float if_level = 0;

  PilotState pilot_status = PilotState::NotDetected;

  // Status line and stereo messages are printed by a separate thread
  // (not started in quiet mode).
  DecodeStats decode_stats;
  std::unique_ptr<StatusPrinter> up_printer;
  if (!quietmode) {
    up_printer = std::make_unique<StatusPrinter>(
        modtype, verbosemode, audio_output.get(), &source_buffer,
        up_srcsdr.get(), &decode_stats);
  }
  StatusSnapshot status_snapshot;
  bool status_pending = false;

  // Real-time scheduling of this (decode) thread (--realtime). It starts at
  // the first block, because the block period comes from the size of that
  // block. A failure leaves the thread as it was.
  std::unique_ptr<RealtimeThread> up_realtime;
  bool first_block = true;
  bool policy_lost = false;

  // Loop buffers, declared once so they keep their allocations across
  // blocks (see doc/MAIN_CPP_SWAP_20260924.md).
  IQSampleVector if_shifted_samples;
  IQSampleVector if_samples;
  SampleVector audiosamples;

  ///////////////////////////////////////
  // NOTE: main processing loop from here
  ///////////////////////////////////////
  for (uint64_t block = 0; !stop_flag.load(); block++) {

    // If the end has been reached at the source buffer,
    // exit the main processing loop.
    if (source_buffer.pull_end_reached()) {
      stop_flag.store(true);
      break;
    }

    // Pull next block from source buffer.
    // It returns an empty vector also when stop_flag becomes set, so that a
    // stalled source cannot block SIGINT/SIGTERM handling.
    IQSampleVector iqsamples = source_buffer.pull(stop_flag);

    IQSampleVector if_downsampled_samples;

    // If no IF data is sent,
    // go back and wait again
    if (iqsamples.empty()) {
      // go to the end of the for loop
      continue;
    }

    // The block period is the duration of the first block at the source
    // rate. Blocks of the sources have a fixed length (a shorter last block
    // of a file does not matter). The source rate is the device rate, not
    // the ppm-adjusted ifrate.
    if (first_block) {
      first_block = false;
      const double period_sec =
          static_cast<double>(iqsamples.size()) / source_rate;
      source_buffer.set_nominal_period_ns(
          static_cast<std::uint64_t>(period_sec * 1.0e9));
      if (realtime) {
        // The workgroup is joined only for PortAudio output.
        up_realtime = std::make_unique<RealtimeThread>(
            period_sec, outmode == OutputMode::PORTAUDIO, quietmode);
        if (!up_realtime->start()) {
          up_realtime.reset();
        }
      }
      decode_stats.set_thresholds(
          static_cast<std::uint64_t>(period_sec * 1.0e9),
          up_realtime ? up_realtime->computation_ns() : 0);
    }

    // Decode time starts here, as for the workgroup interval.
    const std::chrono::steady_clock::time_point decode_start =
        std::chrono::steady_clock::now();

    // Workgroup interval of the decode work (PortAudio output only); ends
    // before the output write, which may wait for the output ring and is not
    // computation.
    RealtimeThread::Cycle cycle(up_realtime.get());

    double prev_block_time = block_time;
    block_time = Utility::get_time();

    // Fine tuning is not needed
    // so long as the stability of the receiver device is
    // within the range of +- 1ppm (~100Hz or less).

    if (enable_fs_fourth_downconverter) {
      // Fs/4 downconvering is required
      // to avoid frequency zero offset
      // because Airspy HF+ and RTL-SDR are Zero IF receivers
      fourth_downconverter.process(iqsamples, if_shifted_samples);
    } else {
      if_shifted_samples = std::move(iqsamples);
    }

    // Downsample IF for the decoder.
    if (enable_downsampling) {
      if_resampler.process(if_shifted_samples, if_samples);
    } else {
      if_samples = std::move(if_shifted_samples);
    }

    // Downsample IF for the decoder.
    const size_t if_samples_size = if_samples.size();
    const bool if_exists = if_samples_size > 0;
    double if_rms = 0.0;

    if (!if_exists) {
      // go to the end of the for loop
      continue;
    }

    // Valid data exists in if_samples
    // from here in the for loop

    // Guard against division by zero when the tuner frequency is unknown
    // (e.g. filesource with freq=0).
    if (tuner_freq > 0.0) {
      if (modtype == ModType::FM) {
        // the minus factor is to show the ppm correction
        // to make and not the one which has already been made
        ppm_average.feed(
            static_cast<float>((fm.get_tuning_offset() / tuner_freq) * -1.0e6));
      } else if (modtype == ModType::NBFM) {
        ppm_average.feed(static_cast<float>(
            (nbfm.get_tuning_offset() / tuner_freq) * -1.0e6));
      }
    }

    // Add 1e-9 to log10() to prevent generating NaN
    const float if_level_db = static_cast<float>(20 * log10(if_level + 1e-9));

    // Decode signal from if_samples.
    switch (modtype) {
    case ModType::FM:
      // Decode FM signal.
      fm.process(if_samples, audiosamples);
      if_rms = fm.get_if_rms();
      break;
    case ModType::NBFM:
      // Decode narrow band FM signal.
      nbfm.process(if_samples, audiosamples);
      if_rms = nbfm.get_if_rms();
      break;
    case ModType::AM:
    case ModType::DSB:
    case ModType::USB:
    case ModType::LSB:
    case ModType::CW:
    case ModType::WSPR:
      // Decode AM/DSB/USB/LSB/CW signals.
      am.process(if_samples, audiosamples);
      if_rms = am.get_if_rms();
      break;
    }
    // Measure (unsigned int)the average IF level.
    // One NaN or Inf block must not leave the level non-finite for the rest of
    // the run.
    if (std::isfinite(if_rms)) {
      if_level = static_cast<float>(0.75 * if_level + 0.25 * if_rms);
    }

    const size_t audiosamples_size = audiosamples.size();
    const bool audio_exists = audiosamples_size > 0;

    if (!audio_exists) {
      // go to the end of the for loop
      continue;
    }

    // Valid audio data exists in audiosamples
    // from here in the for loop

    // Measure audio level
    float audio_mean, audio_rms;
    Utility::samples_mean_rms(audiosamples, audio_mean, audio_rms);
    audio_level = static_cast<float>(0.95 * audio_level + 0.05 * audio_rms);

    // Set nominal audio volume (-6dB) when IF squelch is open,
    // set to zero volume if the squelch is closed.
    Utility::adjust_gain(audiosamples, if_rms >= squelch_level ? 0.5f : 0.0f);
    decode_stats.record(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - decode_start)
            .count()));
    cycle.finish();
    // Report a lost policy through the status printer and the summary.
    if (up_realtime && !policy_lost && !up_realtime->policy_held()) {
      policy_lost = true;
      decode_stats.mark_policy_lost(block);
    }
    // Write samples to output, timed apart from the decode: a file write or
    // a full PortAudio ring blocks here, outside the decode time.
    // Treat a write failure as fatal and exit the main loop cleanly.
    const std::chrono::steady_clock::time_point write_start =
        std::chrono::steady_clock::now();
    const bool written = audio_output->write(audiosamples);
    decode_stats.record_write(
        static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - write_start)
                .count()),
        block);
    if (!written) {
      fmt::println(stderr, "\nERROR: AudioOutput: {}", audio_output->error());
      output_failed = true;
      stop_flag.store(true);
      break;
    }

    // Publish status values for the printer thread if not in quiet mode.
    if (up_printer) {
      // Read the pilot coherence every block, so that a dip between two
      // status updates is not missed.
      if (modtype == ModType::FM) {
        pilot_coherence_min =
            std::min(pilot_coherence_min, fm.get_pilot_coherence());
      }
      if ((block % stat_rate) == 0) {
        // Stereo detection display
        // Use a state machine here
        if (modtype == ModType::FM) {
          const float pilot_level = static_cast<float>(fm.get_pilot_level());
          pilot_level_average.feed(pilot_level);
          const bool stereo_status = fm.stereo_detected();
          switch (pilot_status) {
          case PilotState::NotDetected:
            if (stereo_status) {
              status_snapshot.stereo_events++;
              pilot_status = PilotState::Detected;
              pilot_level_average.fill(0.0f);
            }
            break;
          case PilotState::Detected:
            if (!stereo_status) {
              status_snapshot.stereo_events++;
              pilot_status = PilotState::NotDetected;
            }
            break;
          }
        }
        // Collect per-block statistics.
        // Add 1e-9 to log10() to prevent generating NaN
        status_snapshot.block = block;
        status_snapshot.if_db = if_level_db;
        status_snapshot.af_db =
            static_cast<float>(20 * log10(audio_level + 1e-9) + 3.01);

        switch (modtype) {
        case ModType::FM:
          status_snapshot.ppm = ppm_average.average();
          status_snapshot.pilot = pilot_level_average.average();
          status_snapshot.pilot_coherence =
              static_cast<float>(pilot_coherence_min);
          pilot_coherence_min = 1.0;
          break;
        case ModType::NBFM:
          status_snapshot.ppm = ppm_average.average();
          break;
        case ModType::AM:
        case ModType::DSB:
        case ModType::USB:
        case ModType::LSB:
        case ModType::CW:
        case ModType::WSPR:
          // Statistics without ppm offset.
          // Add 1e-9 to log10() to prevent generating NaN
          status_snapshot.agc_db = static_cast<float>(
              20 * log10(am.get_if_agc_current_gain() + 1e-9));
          break;
        }
        status_pending = true;
      }
      // Never wait for the printer: retry on the next block if it is busy.
      if (status_pending && up_printer->try_publish(status_snapshot)) {
        status_pending = false;
      }
    }

#ifdef COEFF_MONITOR
    // Outside the quiet-mode branch on purpose: this is a debug dump with its
    // own cadence and its own guards, not part of the per-block status
    // display, and -q must not silence it.
    if ((modtype == ModType::FM) && (multipathfilter_stages > 0) &&
        (block % (stat_rate * 10)) == 0) {
      double mf_error = fm.get_multipath_error();
      const MfCoeffVector &mf_coeff = fm.get_multipath_coefficients();
      fmt::print(stderr, "block,{},mf_error,{:.9f},mf_coeff,", block, mf_error);
      for (unsigned int i = 0; i < mf_coeff.size(); i++) {
        MfCoeff val = mf_coeff[i];
        fmt::print(stderr, "{},{:.9f},{:.9f},", i, val.real(), val.imag());
      }
      fmt::print(stderr, "\n");
      fflush(stderr);
    }
#endif

    // Write PPS markers.
    if (ppsfile != nullptr) {
      switch (modtype) {
      case ModType::FM:
        for (const PilotPhaseLock::PpsEvent &ev : fm.get_pps_events()) {
          double ts = prev_block_time;
          ts += ev.block_position * (block_time - prev_block_time);
          fmt::println(ppsfile, "{:>8} {:>14} {:18.6f} {:+9.3f}", ev.pps_index,
                       ev.sample_index, ts, if_level_db);
          fflush(ppsfile);
          // Erase the marked event.
          fm.erase_first_pps_event();
        }
        break;
      case ModType::NBFM:
      case ModType::AM:
      case ModType::DSB:
      case ModType::USB:
      case ModType::LSB:
      case ModType::CW:
      case ModType::WSPR:
        if ((block % (stat_rate * 10)) == 0) {
          fmt::println(ppsfile, "{:11} {:18.6f} {:+9.3f}", block,
                       prev_block_time, if_level_db);
          fflush(ppsfile);
        }
        break;
      }
    }
    /////////////////////////////////////////
    // NOTE: end of main processing loop here
    /////////////////////////////////////////
  }

  // Exit and cleanup
  if (up_realtime) {
    up_realtime->stop();
  }
  // Join the printer before anything else is written to stderr.
  if (up_printer) {
    if (status_pending) {
      up_printer->publish(status_snapshot);
    }
    up_printer->stop();
  }
  fmt::println(stderr, "");

  // Close audio output. A failed close (for example, a full disk while the
  // final header is written) is reported and also gives exit status 1. A write
  // error during the run has already been reported and cleared by error(), and
  // output_failed was set then.
  audio_output->output_close();
  const std::string close_error = audio_output->error();
  if (!close_error.empty()) {
    output_failed = true;
    fmt::println(stderr, "ERROR: AudioOutput: {}", close_error);
  }
  // Close the PPS output file if opened (and not stdout). A write error on it
  // (for example, a full disk) is reported and also gives exit status 1.
  if (ppsfile != nullptr) {
    bool pps_failed = (fflush(ppsfile) != 0);
    pps_failed = (ferror(ppsfile) != 0) || pps_failed;
    if ((ppsfile != stdout) && (fclose(ppsfile) != 0)) {
      pps_failed = true;
    }
    ppsfile = nullptr;
    if (pps_failed) {
      output_failed = true;
      fmt::println(stderr, "ERROR: cannot write the timestamp file '{}'",
                   ppsfilename);
    }
  }
  // Terminate receiver thread.
  up_srcsdr->stop();
  // A source that failed while streaming (for example, a SpyServer that
  // closed the connection, or an RTL-SDR read error) reports why here;
  // stop() has joined the source thread, so error() is safe to read.
  const bool source_failed = !(*up_srcsdr);
  if (source_failed) {
    fmt::println(stderr, "ERROR: source: {}", up_srcsdr->error());
  }

  if (!quietmode) {
    print_summary(*audio_output, source_buffer, *up_srcsdr, decode_stats);
    const std::string producer_line = up_srcsdr->producer_policy_summary();
    if (!producer_line.empty()) {
      fmt::println(stderr, "{}", producer_line);
    }
  } else if (policy_lost) {
    fmt::println(stderr,
                 "WARNING: --realtime: decode thread lost its time-constraint "
                 "policy");
  }
  fmt::println(stderr, "airspy-fmradion terminated");

  // Destructors of the source driver and other objects
  // will perform the proper cleanup.
  return (source_failed || output_failed) ? 1 : 0;
}

// Report an exception without throwing again: the exception may come from a
// write to a closed stderr.
static void report_exception(const char *what) {
  (void)fputs("ERROR: exception: ", stderr);
  (void)fputs(what, stderr);
  (void)fputs("\n", stderr);
}

int main(int argc, char **argv) {
  // A write to a closed pipe must give an EPIPE error, which the output
  // reports, and not end the process silently. Ignored before any thread
  // exists.
  signal(SIGPIPE, SIG_IGN);

  // Declared before the source: the source thread pushes into it, so it must
  // outlive the source (locals are destroyed in reverse order).
  DataBuffer<IQSample> source_buffer;
  // The source is moved into the thread (unique_ptr); to share it with the main
  // thread, use shared_ptr without move.
  std::unique_ptr<Source> up_srcsdr;

  try {
    return run(argc, argv, source_buffer, up_srcsdr);
  } catch (const std::exception &e) {
    report_exception(e.what());
  } catch (...) {
    report_exception("unknown exception");
  }
  // Stop the source thread before the objects are destroyed.
  stop_flag.store(true);
  if (up_srcsdr) {
    try {
      up_srcsdr->stop();
    } catch (...) {
    }
  }
  return 1;
}

// end
