// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2015 Edouard Griffiths, F4EXB
// Copyright (C) 2019-2026 Kenji Rikitake, JJ1BDX
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fmt/format.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#include <pa_mac_core.h>
#endif // __APPLE__

#include "AudioOutput.h"
#include "SoftFM.h"
#include "sndfile.h"

#ifdef __APPLE__
// Return the IO buffer size in frames of an output device, or -1 on failure.
static long mac_device_buffer_frames(AudioDeviceID device) {
  const AudioObjectPropertyAddress address = {
      kAudioDevicePropertyBufferFrameSize, kAudioDevicePropertyScopeOutput,
      kAudioObjectPropertyElementMain};
  UInt32 frames = 0;
  UInt32 size = sizeof(frames);
  if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size,
                                 &frames) != noErr) {
    return -1;
  }
  return static_cast<long>(frames);
}

// Blocking ring size of PortAudio 19.7.0: computeRingBufferSize() in
// pa_mac_core_utilities.c. Mirrors library internals; recheck on upgrade.
static long mac_ring_frames(double latency_sec, double rate,
                            long device_frames) {
  const long size = std::max(
      {static_cast<long>(latency_sec * rate * 2 + 0.5), 3 * device_frames, 4L});
  return static_cast<long>(std::bit_ceil(static_cast<unsigned long>(size)));
}
#endif // __APPLE__

// class SndfileOutput

// libsndfile virtual I/O on a file descriptor. Every write error is recorded in
// the FdSink, so the caller sees it for all formats. libsndfile's MP3 encoder
// ignores a failed or short write, and the file would be truncated silently.
namespace {

// Convert milliseconds to frames at rate, truncated toward zero.
long ms_to_frames(double ms, unsigned int rate) {
  return static_cast<long>(ms * rate / 1000.0);
}

// Return the file size of a regular file, or 0.
sf_count_t vio_get_filelen(void *user) {
  const SndfileOutput::FdSink *sink =
      static_cast<SndfileOutput::FdSink *>(user);
  struct stat st;
  if (fstat(sink->fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    return 0;
  }
  return static_cast<sf_count_t>(st.st_size);
}

sf_count_t vio_seek(sf_count_t offset, int whence, void *user) {
  const SndfileOutput::FdSink *sink =
      static_cast<SndfileOutput::FdSink *>(user);
  return static_cast<sf_count_t>(
      lseek(sink->fd, static_cast<off_t>(offset), whence));
}

sf_count_t vio_read(void *ptr, sf_count_t count, void *user) {
  const SndfileOutput::FdSink *sink =
      static_cast<SndfileOutput::FdSink *>(user);
  for (;;) {
    const ssize_t n = ::read(sink->fd, ptr, static_cast<size_t>(count));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return (n < 0) ? 0 : static_cast<sf_count_t>(n);
  }
}

// Write all of the data. On an error, record the first one and return the
// number of bytes written.
sf_count_t vio_write(const void *ptr, sf_count_t count, void *user) {
  SndfileOutput::FdSink *sink = static_cast<SndfileOutput::FdSink *>(user);
  if (sink->failed) {
    return 0;
  }
  const char *p = static_cast<const char *>(ptr);
  sf_count_t done = 0;
  while (done < count) {
    const ssize_t n =
        ::write(sink->fd, p + done, static_cast<size_t>(count - done));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      sink->failed = true;
      sink->error = strerror(errno);
      break;
    }
    if (n == 0) {
      sink->failed = true;
      sink->error = "no data written";
      break;
    }
    done += n;
  }
  return done;
}

sf_count_t vio_tell(void *user) {
  const SndfileOutput::FdSink *sink =
      static_cast<SndfileOutput::FdSink *>(user);
  return static_cast<sf_count_t>(lseek(sink->fd, 0, SEEK_CUR));
}

SF_VIRTUAL_IO fd_virtual_io = {vio_get_filelen, vio_seek, vio_read, vio_write,
                               vio_tell};

} // namespace

// Constructor
SndfileOutput::SndfileOutput(const std::string &filename,
                             unsigned int samplerate, bool stereo, int format)
    : numberOfChannels(stereo ? 2 : 1), sampleRate(samplerate) {

  if (filename == "-") {
    m_fd = STDOUT_FILENO;
  } else {
    m_fd = open(filename.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (m_fd < 0) {
      m_error =
          fmt::format("can not open '{}' ({})", filename, strerror(errno));
      m_zombie = true;
      return;
    }
  }

  m_sndfile_sfinfo.format = format;
  m_sndfile_sfinfo.samplerate = sampleRate;
  m_sndfile_sfinfo.channels = numberOfChannels;

  if (!sf_format_check(&m_sndfile_sfinfo)) {
    m_error = fmt::format("SF_INFO for file '{}' is invalid", filename);
    m_zombie = true;
    if (m_fd != STDOUT_FILENO && m_fd >= 0) {
      ::close(m_fd);
    }
    m_fd = -1;
    return;
  }

  m_sink.fd = m_fd;
  m_virtual = (lseek(m_fd, 0, SEEK_CUR) != -1);
  if (m_virtual) {
    // A file: libsndfile writes through the callbacks above, which catch every
    // write error.
    m_sndfile =
        sf_open_virtual(&fd_virtual_io, SFM_WRITE, &m_sndfile_sfinfo, &m_sink);
  } else {
    // A pipe or a terminal: libsndfile must know that the descriptor is not
    // seekable (it rejects WAV, and does not write the MP3 Xing frame), which
    // it learns only from sf_open_fd(). Write errors on a pipe are an EPIPE,
    // which a short sf_write_float() count reports for raw and WAV output.
    m_sndfile = sf_open_fd(m_fd, SFM_WRITE, &m_sndfile_sfinfo, SF_TRUE);
  }
  if (m_sndfile == nullptr) {
    m_error =
        fmt::format("can not open '{}' ({})", filename, sf_strerror(nullptr));
    m_zombie = true;
    // sf_open_fd() with close_desc = SF_TRUE has already closed the descriptor
    // on failure; closing it again could close an unrelated descriptor.
    if (m_virtual && m_fd != STDOUT_FILENO) {
      ::close(m_fd);
    }
    m_fd = -1;
    return;
  }

  // Saturate instead of wrapping when samples beyond [-1, 1] are written as
  // integers (the libsndfile default is to wrap, which inverts the polarity of
  // a peak). Float and MP3 output are not affected. The command returns the
  // new setting, not an error code.
  sf_command(m_sndfile, SFC_SET_CLIPPING, NULL, SF_TRUE);

  const int filetype = m_sndfile_sfinfo.format & SF_FORMAT_TYPEMASK;

  // For RF64 file, downgrade to WAV if filesize is smaller than 4GB
  if (filetype == SF_FORMAT_RF64) {
    if (SF_TRUE !=
        sf_command(m_sndfile, SFC_RF64_AUTO_DOWNGRADE, NULL, SF_TRUE)) {
      m_error = fmt::format(
          "unable to set SFC_RF64_AUTO_DOWNGRADE to SF_TRUE on '{}' ({})",
          filename, sf_strerror(m_sndfile));
      add_error_log_info(m_sndfile);
      return;
    }
  }

  // For filetypes with header, header is updated for every sf_write() calls
  if ((filetype == SF_FORMAT_RF64) || (filetype == SF_FORMAT_WAV)) {
    if (SF_TRUE !=
        sf_command(m_sndfile, SFC_SET_UPDATE_HEADER_AUTO, NULL, SF_TRUE)) {
      m_error = fmt::format(
          "unable to set SFC_SET_UPDATE_HEADER_AUTO to SF_TRUE on '{}' ({})",
          filename, sf_strerror(m_sndfile));
      add_error_log_info(m_sndfile);
      return;
    }
  }

  // Set MP3 parameters here
  if (filetype == SF_FORMAT_MPEG) {
    m_is_mp3 = true;
    fmt::println(stderr, "Set MP3 parameters");
    // Set MP3 default format parameters to:
    // Variable bitrate mode, compression level = 0.1
    int constant_mode = SF_BITRATE_MODE_VARIABLE;
    double compression_level = 0.1;
    // NOTE: you need to set SFC_SET_COMPRESSION_LEVEL *BEFORE*
    // executing SFC_SET_BITRATE_MODE.
    if (SF_TRUE != sf_command(m_sndfile, SFC_SET_COMPRESSION_LEVEL,
                              &compression_level, sizeof(double))) {
      m_error =
          fmt::format("unable to set SFC_SET_COMPRESSION_LEVEL on '{}' ({})",
                      filename, sf_strerror(m_sndfile));
      add_error_log_info(m_sndfile);
      return;
    }
    if (SF_TRUE != sf_command(m_sndfile, SFC_SET_BITRATE_MODE, &constant_mode,
                              sizeof(int))) {
      m_error = fmt::format("unable to set SFC_SET_BITRATE_MODE on '{}' ({})",
                            filename, sf_strerror(m_sndfile));
      add_error_log_info(m_sndfile);
      return;
    }
  }

  m_device_name = "SndfileOutput";
}

// Output closing method.
void SndfileOutput::output_close() {
  // Nothing special to handle m_zombie..
  // Done writing the file
  if (m_sndfile) {
    const int err = sf_close(m_sndfile);
    m_sndfile = nullptr;
    if (m_sink.failed && !m_sink_error_reported) {
      m_error = fmt::format("write failed ({})", m_sink.error);
    } else if (err != 0) {
      m_error = fmt::format("sf_close failed ({})", sf_error_number(err));
    }
  }
  // sf_open_virtual() does not close the descriptor; sf_close() closes one
  // opened by sf_open_fd(). Standard output stays open. A failed close() can
  // report a delayed write error.
  if (m_virtual && m_fd >= 0 && m_fd != STDOUT_FILENO) {
    if (::close(m_fd) != 0 && m_error.empty()) {
      m_error = fmt::format("close failed ({})", strerror(errno));
    }
  }
  m_fd = -1;
  // Set closed flag to prevent multiple closing
  m_closed = true;
}

// Destructor.
SndfileOutput::~SndfileOutput() {
  // close output if not yet closed
  if (!m_closed) {
    SndfileOutput::output_close();
  }
}

// Write audio data.
bool SndfileOutput::write(const SampleVector &samples) {
  // Fail if zombied.
  if (m_zombie) {
    return false;
  }

  // libsndfile's MP3 encoder ignores a failed write, and on a pipe the
  // virtual I/O callbacks are not used. Check whether the reader of the pipe
  // has gone away (POLLHUP on macOS, POLLERR on Linux).
  if (m_is_mp3 && !m_virtual) {
    struct pollfd pfd = {m_fd, POLLOUT, 0};
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLERR | POLLHUP)) != 0) {
      m_error = "write failed (Broken pipe)";
      return false;
    }
  }

  const sf_count_t size = samples.size();
  const float *data = samples.data();
  if (m_is_mp3) {
    // The MP3 encoder of libsndfile fails on a sample of 10000 or more, NaN
    // or Inf. Limit the samples to [-1, 1]; NaN becomes 0.
    m_clipbuf.resize(samples.size());
    std::transform(
        samples.begin(), samples.end(), m_clipbuf.begin(), [](float v) {
          return (v >= -1.0f && v <= 1.0f)
                     ? v
                     : ((v > 1.0f) ? 1.0f : ((v < -1.0f) ? -1.0f : 0.0f));
        });
    data = m_clipbuf.data();
  }
  // Write samples to file with items.
  sf_count_t k = sf_write_float(m_sndfile, data, size);
  if (m_sink.failed) {
    // The descriptor failed, possibly in an earlier call that libsndfile
    // buffered (MP3).
    m_sink_error_reported = true;
    m_error = fmt::format("write failed ({})", m_sink.error);
    return false;
  }
  if (k != size) {
    m_error = fmt::format("write failed ({})", sf_strerror(m_sndfile));
    return false;
  }
  return true;
}

// Add sndfile log info to m_error and set m_zombie flag
void SndfileOutput::add_error_log_info(SNDFILE *sf) {
  const int max_length = 8192;
  char buffer[max_length];

  const int length = sf_command(sf, SFC_GET_LOG_INFO, buffer, max_length);
  if (length <= 0) {
    m_error.append("\n=== SFC_GET_LOG_INFO returned no data\n");
    m_zombie = true;
    return;
  }
  const std::string logmsg(buffer, static_cast<std::size_t>(length));

  m_error.append("\n=== SFC_GET_LOG_INFO output:\n");
  m_error.append(logmsg);
  m_error.append("\n=== End of SFC_GET_LOG_INFO output\n");
  m_zombie = true;
}
// Class PortAudioOutput

// Construct PortAudio output stream.
PortAudioOutput::PortAudioOutput(const PaDeviceIndex device_index,
                                 unsigned int samplerate, bool stereo,
                                 PaTime suggested_latency_sec,
                                 double prefill_ms, double adapt_max_ms)
    : m_prefill_ms(prefill_ms), m_adapt_max_ms(adapt_max_ms) {
  m_nchannels = stereo ? 2 : 1;

  m_paerror = Pa_Initialize();
  if (m_paerror != paNoError) {
    // Pa_Terminate() is not called after a failed Pa_Initialize().
    add_paerror("Pa_Initialize()", false);
    return;
  }

  if (device_index == -1) {
    m_outputparams.device = Pa_GetDefaultOutputDevice();
  } else {
    const PaDeviceIndex index = static_cast<PaDeviceIndex>(device_index);
    if (index < 0 || index >= Pa_GetDeviceCount()) {
      add_paerror("Device number out of range");
      return;
    }
    m_outputparams.device = index;
  }
  if (m_outputparams.device == paNoDevice) {
    add_paerror("No default output device");
    return;
  }
  m_device_name = Pa_GetDeviceInfo(m_outputparams.device)->name;

  m_outputparams.channelCount = m_nchannels;
  m_outputparams.sampleFormat = paFloat32;
  if (suggested_latency_sec >= 0.0) {
    // User-specified latency (-L): used verbatim, bypassing the floor
    // minimum_latency_default below; main.cpp range-checks it to [1, 100] ms.
    m_outputparams.suggestedLatency = suggested_latency_sec;
  } else {
    m_outputparams.suggestedLatency =
        Pa_GetDeviceInfo(m_outputparams.device)->defaultHighOutputLatency;
    m_outputparams.hostApiSpecificStreamInfo = NULL;
    // Guarantee minimum latency.
    if (m_outputparams.suggestedLatency < minimum_latency_default) {
      m_outputparams.suggestedLatency = minimum_latency_default;
    }
  }

  fmt::println(stderr, "suggestedLatency = {} [ms]",
               m_outputparams.suggestedLatency * 1000);

  m_paerror =
      Pa_OpenStream(&m_stream,
                    NULL, // no input
                    &m_outputparams, samplerate, paFramesPerBufferUnspecified,
                    paClipOff, // no clipping
                    NULL,      // no callback, blocking API
                    NULL       // no callback userData
      );
  if (m_paerror != paNoError) {
    add_paerror("Pa_OpenStream()");
    return;
  }

#ifdef __APPLE__
  // Read the device IO buffer size now, as PortAudio did when sizing its ring.
  const PaHostApiInfo *api =
      Pa_GetHostApiInfo(Pa_GetDeviceInfo(m_outputparams.device)->hostApi);
  if (api != nullptr && api->type == paCoreAudio) {
    m_mac_device = PaMacCore_GetStreamOutputDevice(m_stream);
    m_device_buffer_start_frames = mac_device_buffer_frames(m_mac_device);
  }
#endif // __APPLE__

  m_paerror = Pa_StartStream(m_stream);
  if (m_paerror != paNoError) {
    add_paerror("Pa_StartStream()");
    return;
  }

  // Ring capacity estimate: reported output latency times the sample rate,
  // which overstates the ring by the device buffer and fixed latency.
  m_samplerate = samplerate;
  long capacity = -1;
  const PaStreamInfo *info = Pa_GetStreamInfo(m_stream);
  if (info != nullptr) {
    capacity = static_cast<long>(info->outputLatency * samplerate);
  }
#ifdef __APPLE__
  if (m_device_buffer_start_frames > 0) {
    capacity = mac_ring_frames(m_outputparams.suggestedLatency, samplerate,
                               m_device_buffer_start_frames);
  }
#endif // __APPLE__
  m_capacity_frames.store(capacity, std::memory_order_relaxed);
}

// Output closing method.
void PortAudioOutput::output_close() {
  // Make closing idempotent.
  if (m_closed) {
    return;
  }
  // Set closed flag first so the destructor cannot re-enter this method
  // even when an error path returns early below.
  m_closed = true;
  // If the object is a zombie, add_paerror() has already called
  // Pa_Terminate(); calling any further PortAudio API is undefined.
  // Also skip closing if the stream was never opened.
  if (m_zombie || (m_stream == nullptr)) {
    return;
  }
  m_paerror = Pa_StopStream(m_stream);
  if (m_paerror != paNoError) {
    add_paerror("Pa_StopStream()");
    return;
  }
  m_paerror = Pa_CloseStream(m_stream);
  if (m_paerror != paNoError) {
    add_paerror("Pa_CloseStream()");
    return;
  }
  Pa_Terminate();
}

// Destructor.
PortAudioOutput::~PortAudioOutput() {
  // close output if not yet closed
  if (!m_closed) {
    PortAudioOutput::output_close();
  }
}

// Write audio data.
bool PortAudioOutput::write(const SampleVector &samples) {
  if (m_zombie) {
    return false;
  }

  const unsigned long sample_size = samples.size();

  // Prefill goes right before the first block, not at stream start: the
  // source may take long to deliver it, and the ring would drain meanwhile.
  const long block_frames = static_cast<long>(sample_size / m_nchannels);
  m_max_block_frames = std::max(m_max_block_frames, block_frames);
  const bool first_block = !m_primed;
  if (first_block) {
    if (!prime(block_frames)) {
      return false;
    }
  }

  m_floatbuf.resize(sample_size);

  // Copy float samples to the PortAudio buffer, limited to [-1, 1]. paClipOff
  // disables the PortAudio clipper, and a device can wrap instead of saturate.
  // A NaN passes through the comparisons unchanged.
  std::transform(
      samples.data(), samples.data() + sample_size, m_floatbuf.data(),
      [](float v) { return (v > 1.0f) ? 1.0f : ((v < -1.0f) ? -1.0f : v); });

  // Free space just before a write is the ring's highest, i.e. its trough.
  if (!first_block) {
    const long pre_avail = Pa_GetStreamWriteAvailable(m_stream);
    if (pre_avail >= 0) {
      raise_capacity(pre_avail);
      if (pre_avail > m_max_pre_free_frames.load(std::memory_order_relaxed)) {
        m_max_pre_free_frames.store(pre_avail, std::memory_order_relaxed);
      }
    }
  }

  m_paerror =
      Pa_WriteStream(m_stream, m_floatbuf.data(), sample_size / m_nchannels);
  if (m_paerror == paNoError || m_paerror == paOutputUnderflowed) {
    // Underflow is benign for the stream but is counted.
    const bool underflowed = (m_paerror == paOutputUnderflowed);
    if (underflowed) {
      (first_block ? m_startup_underflows : m_underflows)
          .fetch_add(1, std::memory_order_relaxed);
    }
    // Free space right after a write is the ring's lowest, i.e. its fullest.
    const long avail = Pa_GetStreamWriteAvailable(m_stream);
    if (avail >= 0) {
      raise_capacity(avail);
      m_last_free_frames.store(avail, std::memory_order_relaxed);
      const long prev = m_min_free_frames.load(std::memory_order_relaxed);
      if (prev < 0 || avail < prev) {
        m_min_free_frames.store(avail, std::memory_order_relaxed);
      }
    }
    // The start-up underflow of the first block is not a stall.
    if (underflowed && !first_block && m_adapt_cap_frames > 0) {
      return adapt();
    }
    return true;
  } else {
    add_paerror("Pa_WriteStream()");
  }
  return false;
}

// Free space cannot exceed the ring size, so a larger observed value raises
// the estimate. telemetry() keeps the reported fill >= 0.
void PortAudioOutput::raise_capacity(long avail) {
  const long cap = m_capacity_frames.load(std::memory_order_relaxed);
  if (cap >= 0 && avail > cap) {
    m_capacity_frames.store(avail, std::memory_order_relaxed);
  }
}

// Write silence_frames of silence.
bool PortAudioOutput::write_silence(long silence_frames, bool startup) {
  const std::vector<float> silence(
      static_cast<std::size_t>(silence_frames) * m_nchannels, 0.0f);
  m_paerror = Pa_WriteStream(m_stream, silence.data(),
                             static_cast<unsigned long>(silence_frames));
  if (m_paerror == paOutputUnderflowed) {
    (startup ? m_startup_underflows : m_underflows)
        .fetch_add(1, std::memory_order_relaxed);
  } else if (m_paerror != paNoError) {
    add_paerror("Pa_WriteStream()");
    return false;
  }
  return true;
}

// Apply the prefill once, before the first audio block.
bool PortAudioOutput::prime(long block_frames) {
  m_primed = true;
  if (m_prefill_ms <= 0.0 && m_adapt_max_ms <= 0.0) {
    return true;
  }
  const long capacity = m_capacity_frames.load(std::memory_order_relaxed);
  if (capacity < 0 || m_samplerate == 0) {
    fmt::println(stderr, "WARNING: PortAudio ring capacity unknown, "
                         "prefill disabled");
    m_adapt_cap_frames = 0;
    return true;
  }
  // The prefill plus one block must fit in the ring; otherwise the blocking
  // write would only wait for the device to drain it, i.e. stall.
  const long limit = capacity - block_frames;
  long frames = ms_to_frames(m_prefill_ms, m_samplerate);
  long cap = ms_to_frames(m_adapt_max_ms, m_samplerate);
  const bool prefill_clamped = m_prefill_ms > 0.0 && frames > limit;
  const bool adapt_clamped = m_adapt_max_ms > 0.0 && cap > limit;
  if (prefill_clamped || adapt_clamped) {
    const char *names =
        !adapt_clamped ? "--portaudio-prefill"
        : !prefill_clamped
            ? "--portaudio-prefill-adapt"
            : "--portaudio-prefill and --portaudio-prefill-adapt";
    fmt::println(stderr,
                 "WARNING: PortAudio {} clamped to ring capacity "
                 "{:.1f} ms minus one block {:.1f} ms = {:.1f} ms",
                 names, AudioOutput::frames_to_ms(capacity, m_samplerate),
                 AudioOutput::frames_to_ms(block_frames, m_samplerate),
                 AudioOutput::frames_to_ms(std::max(limit, 0L), m_samplerate));
  }
  frames = std::clamp(frames, 0L, std::max(limit, 0L));
  m_adapt_cap_frames = std::clamp(cap, 0L, std::max(limit, 0L));
  if (frames > 0) {
    if (!write_silence(frames, true)) {
      return false;
    }
    m_prefill_total_frames.store(frames, std::memory_order_relaxed);
  }
  return true;
}

// Adaptive prefill step, called after an underflow was reported.
bool PortAudioOutput::adapt() {
  const long total = m_prefill_total_frames.load(std::memory_order_relaxed);
  // Keep one (largest seen) block of room, like prime().
  const long cap = std::min(m_adapt_cap_frames,
                            m_capacity_frames.load(std::memory_order_relaxed) -
                                m_max_block_frames);
  const long step = static_cast<long>(adapt_step_ms * m_samplerate / 1000.0);
  const long add = std::min(step, cap - total);
  if (add <= 0) {
    return true;
  }
  // Never block: the ring must have room for the quantum.
  if (Pa_GetStreamWriteAvailable(m_stream) < add) {
    return true;
  }
  if (!write_silence(add, false)) {
    return false;
  }
  m_prefill_total_frames.store(total + add, std::memory_order_relaxed);
  return true;
}

// Return the output counters.
AudioOutput::Telemetry PortAudioOutput::telemetry() const {
  Telemetry t;
  t.underflows = m_underflows.load(std::memory_order_relaxed);
  t.startup_underflows = m_startup_underflows.load(std::memory_order_relaxed);
  t.min_free_frames = m_min_free_frames.load(std::memory_order_relaxed);
  t.max_pre_free_frames = m_max_pre_free_frames.load(std::memory_order_relaxed);
  t.last_free_frames = m_last_free_frames.load(std::memory_order_relaxed);
  // The relaxed loads may see a new free value with the old capacity.
  t.capacity_frames = m_capacity_frames.load(std::memory_order_relaxed);
  if (t.capacity_frames >= 0) {
    t.capacity_frames = std::max({t.capacity_frames, t.min_free_frames,
                                  t.last_free_frames, t.max_pre_free_frames});
  }
  t.prefill_frames = m_prefill_total_frames.load(std::memory_order_relaxed);
  t.sample_rate = m_samplerate;
  t.device_buffer_start_frames = m_device_buffer_start_frames;
#ifdef __APPLE__
  // Read here (the printer thread), never on the decode thread per block.
  if (m_mac_device != 0) {
    t.device_buffer_frames = mac_device_buffer_frames(m_mac_device);
  }
#endif // __APPLE__
  return t;
}

// Terminate PortAudio (unless terminate is false), add the PortAudio error
// string to m_error and set the m_zombie flag.
void PortAudioOutput::add_paerror(const std::string &premsg, bool terminate) {
  if (terminate) {
    Pa_Terminate();
  }
  // m_paerror is paNoError when the failure is not a PortAudio call (for
  // example a device number out of range): print no stale "Success".
  if (m_paerror == paNoError) {
    m_error.append(fmt::format("{}: PortAudio error", premsg));
  } else {
    m_error.append(fmt::format("{}: PortAudio error: (number: {} message: {})",
                               premsg, m_paerror, Pa_GetErrorText(m_paerror)));
  }
  m_zombie = true;
}

// end
