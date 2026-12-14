// airspyhf-fmradion
// Software decoder for FM broadcast radio with Airspy HF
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

#include <cstdlib>
#include <cstring>
#include <exception>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <memory>
#include <thread>
#include <unistd.h>

#include "AirspyHFSource.h"
#include "ConfigParser.h"
#include "StderrLog.h"
#include "Utility.h"

// #define DEBUG_AIRSPYHFSOURCE 1

std::atomic<AirspyHFSource *> AirspyHFSource::m_this{nullptr};

// Open Airspy HF device.
AirspyHFSource::AirspyHFSource(int dev_index)
    : m_dev(0), m_sampleRate(0), m_frequency(0), m_running(false),
      m_thread(nullptr) {
  // Get library version number first.
  airspyhf_lib_version(&m_libv);
#ifdef DEBUG_AIRSPYHFSOURCE
  fmt::println(stderr, "AirspyHF Library Version: {}.{}.{}",
               m_libv.major_version, m_libv.minor_version, m_libv.revision);
#endif

  // Scan all devices, return how many are attached.
  m_ndev = airspyhf_list_devices(0, 0);
  if (m_ndev <= 0) {
    m_error = "No Airspy HF device found";
    m_dev = 0;
    m_this = this;
    return;
  }

  // List all available devices.
  m_serials.resize(static_cast<std::size_t>(m_ndev));
  if (m_ndev != airspyhf_list_devices(m_serials.data(), m_ndev)) {
    m_error = "Failed to obtain Airspy HF device serial numbers";
    m_dev = 0;
    m_this = this;
    return;
  }

  if (dev_index < 0 ||
      static_cast<std::size_t>(dev_index) >= m_serials.size()) {
    m_error = "Device index out of range after re-enumeration";
    m_dev = 0;
    m_this = this;
    return;
  }

  // Open the matched device.
  airspyhf_error rc =
      (airspyhf_error)airspyhf_open_sn(&m_dev, m_serials[dev_index]);
  if (rc != AIRSPYHF_SUCCESS) {
    m_error = fmt::format(
        "Failed to open Airspy HF device for the first time at device index {}",
        dev_index);
    m_dev = 0;
  }

  if (m_dev) {
    uint32_t nbSampleRates = 0;
    std::vector<uint32_t> sampleRates;

    airspyhf_error qrc =
        (airspyhf_error)airspyhf_get_samplerates(m_dev, &nbSampleRates, 0);
    if (qrc != AIRSPYHF_SUCCESS || nbSampleRates == 0) {
      m_error = "Failed to query Airspy HF device sample-rate count";
      airspyhf_close(m_dev);
      m_dev = 0;
    } else {
      sampleRates.resize(nbSampleRates);
      qrc = (airspyhf_error)airspyhf_get_samplerates(m_dev, sampleRates.data(),
                                                     nbSampleRates);
      if (qrc != AIRSPYHF_SUCCESS) {
        m_error = "Failed to query Airspy HF device sample-rate list";
        airspyhf_close(m_dev);
        m_dev = 0;
      } else {
#ifdef DEBUG_AIRSPYHFSOURCE
        fmt::println(stderr, "nbSampleRates = {}", nbSampleRates);
        fmt::println(stderr, "sampleRates[0] = {}", sampleRates[0]);
#endif
        for (uint32_t i = 0; i < nbSampleRates; i++) {
          m_srates.push_back(sampleRates[i]);
        }
      }
    }

    m_sratesStr = fmt::format("{}", fmt::join(m_srates, ", "));
  }

  m_this = this;
}

AirspyHFSource::~AirspyHFSource() {
#ifdef DEBUG_AIRSPYHFSOURCE
  fmt::println(stderr, "AirspyHFSource::~AirspyHFSource()");
#endif
  // Join the source thread before the device is closed; idempotent.
  stop();
  if (m_dev) {
    airspyhf_close(m_dev);
  }
  m_this = nullptr;
}

void AirspyHFSource::get_device_names(std::vector<std::string> &devices) {
  int ndev;
  std::vector<uint64_t> serials;

  // Scan all devices, return how many are attached.
  ndev = airspyhf_list_devices(0, 0);
#ifdef DEBUG_AIRSPYHFSOURCE
  fmt::println(stderr, "AirspyHFSource::get_device_names: "
                       "try to get available device numbers");
#endif
  if (ndev <= 0) {
    fmt::println(stderr,
                 "AirspyHFSource::get_device_names: no available device");
    return;
  }
  // List all available devices.
  serials.resize(static_cast<std::size_t>(ndev));
  if (ndev != airspyhf_list_devices(serials.data(), ndev)) {
    fmt::println(stderr, "AirspyHFSource::get_device_names: "
                         "unable to obtain device list");
  } else {
    // Use obtained info during AirspyHFSource object construction.
    for (int i = 0; i < ndev; i++) {
      std::string devname_ostr = fmt::format("Serial {:08x}", serials[i]);
      devices.push_back(devname_ostr);
    }
#ifdef DEBUG_AIRSPYHFSOURCE
    fmt::println(stderr,
                 "AirspyHFSource::get_device_names: "
                 "enumerated {} device(s)",
                 ndev);
#endif
  }
}

std::uint32_t AirspyHFSource::get_sample_rate() const { return m_sampleRate; }

std::uint32_t AirspyHFSource::get_frequency() const { return m_frequency; }

bool AirspyHFSource::is_low_if() const { return m_low_if; }

void AirspyHFSource::print_specific_parms() const {}

bool AirspyHFSource::configure(int sampleRateIndex, uint8_t hfAttLevel,
                               uint32_t frequency) {
  airspyhf_error rc;

  if (!m_dev) {
    return false;
  }

  // Defensive bounds check: all current callers pass a validated index,
  // but do not trust the caller.
  if (sampleRateIndex < 0 ||
      static_cast<std::size_t>(sampleRateIndex) >= m_srates.size()) {
    m_error = "Invalid sample rate index";
    return false;
  }

  uint32_t sampleRate = m_srates[sampleRateIndex];

  rc = (airspyhf_error)airspyhf_set_samplerate(m_dev, sampleRate);

  if (rc != AIRSPYHF_SUCCESS) {
    m_error =
        fmt::format("Could not set center sample rate to {} Hz", sampleRate);
    return false;
  } else {
    m_sampleRate = sampleRate;
  }

  int low_if = airspyhf_is_low_if(m_dev);
  if (low_if != 0) {
    m_low_if = true;
  } else {
    m_low_if = false;
  }

  // Shift down frequency by Fs/4 if NOT using low_if
  if (m_low_if) {
    m_frequency = frequency;
  } else {
    const double shift = 0.25 * static_cast<double>(m_sampleRate);
    const double tuned = static_cast<double>(frequency) - shift;
    if (tuned < 0.0 || tuned > static_cast<double>(UINT32_MAX)) {
      m_error = "Invalid (computed) tuner frequency after Fs/4 shift";
      return false;
    }
    m_frequency = static_cast<uint32_t>(tuned);
  }

  rc = (airspyhf_error)airspyhf_set_freq(m_dev,
                                         static_cast<uint32_t>(m_frequency));

  if (rc != AIRSPYHF_SUCCESS) {
    m_error =
        fmt::format("Could not set center frequency to {} Hz", m_frequency);
    return false;
  }

  if (hfAttLevel > 0) {

    rc = (airspyhf_error)airspyhf_set_hf_agc(m_dev, 0);

    if (rc != AIRSPYHF_SUCCESS) {
      m_error = "Could not turn off HF AGC";
      return false;
    }

    rc = (airspyhf_error)airspyhf_set_hf_att(m_dev, hfAttLevel);

    if (rc != AIRSPYHF_SUCCESS) {
      m_error = fmt::format("Could not set HF attenuation level to {} dB",
                            hfAttLevel);
      return false;
    }

  } else {

    rc = (airspyhf_error)airspyhf_set_hf_agc(m_dev, 1);

    if (rc != AIRSPYHF_SUCCESS) {
      m_error = "Could not turn on HF AGC";
      return false;
    }

    rc = (airspyhf_error)airspyhf_set_hf_att(m_dev, 0);

    if (rc != AIRSPYHF_SUCCESS) {
      m_error = "Could not set HF attenuation level to zero dB";
      return false;
    }
  }

  return true;
}

int32_t AirspyHFSource::check_sampleRateIndex(uint32_t sampleRate) {
  for (std::size_t i = 0; i < m_srates.size(); i++) {
    if (m_srates[i] == sampleRate) {
      return static_cast<int32_t>(i);
    }
  }
  // Unable to find
  return -1;
}

bool AirspyHFSource::configure(const std::string &configurationStr) {
  int sampleRateIndex;
  uint32_t frequency = 100000000;
  uint8_t hfAttLevel = 0;
  ConfigParser cp;
  ConfigParser::map_type m;

  cp.parse_config_string(configurationStr, m);
  cp.warn_unknown_keys(m, "AirspyHFSource", {"srate", "freq", "hf_att"});
  if (m.find("srate") != m.end()) {
#ifdef DEBUG_AIRSPYHFSOURCE
    fmt::println(stderr, "AirspyHFSource::configure: srate: {}", m["srate"]);
#endif
    if (strcasecmp(m["srate"].c_str(), "list") == 0) {
      m_error = "Available sample rates (Hz): " + m_sratesStr;
      return false;
    }

    int samplerate = 0;
    bool samplerate_ok =
        Utility::parse_int(m["srate"].c_str(), samplerate, true);
    m_sampleRate = static_cast<uint32_t>(samplerate);
    sampleRateIndex = check_sampleRateIndex(m_sampleRate);
    if (sampleRateIndex == -1 || !samplerate_ok) {
      m_error = "Invalid sample rate";
      m_sampleRate = 0;
      return false;
    }
  } else {
    // Setting default sampling rate if "srate" does not exist.
    // For efficient FM broadcast reception, 384ksps is the best.
    // But since the Firmware 6.0.0, Airspy HF+ dropped 384ksps support.
    // 768ksps still remains, so 768ksps should be the second choice.
    m_sampleRate = 384000;
    sampleRateIndex = check_sampleRateIndex(m_sampleRate);
    if (sampleRateIndex == -1) {
      m_sampleRate = 768000;
      sampleRateIndex = check_sampleRateIndex(m_sampleRate);
      if (sampleRateIndex == -1) {
        m_error = "Unable to set sample rate in AirspyHFSource::configure";
        m_sampleRate = 0;
        return false;
      }
    }
  }

  if (m.find("freq") != m.end()) {
#ifdef DEBUG_AIRSPYHFSOURCE
    fmt::println(stderr, "AirspyHFSource::configure: freq: {}", m["freq"]);
#endif

    int freq = 0;
    bool freq_ok = Utility::parse_int(m["freq"].c_str(), freq, true);
    frequency = static_cast<uint32_t>(freq);

    if (!freq_ok || (frequency < 1000) ||
        ((frequency > 31000000) && (frequency < 60000000)) ||
        (frequency > 260000000)) {
      m_error = "Invalid frequency";
      return false;
    }
  }

  if (m.find("hf_att") != m.end()) {
#ifdef DEBUG_AIRSPYHFSOURCE
    fmt::println(stderr, "AirspyHFSource::configure: hf_att: {}", m["hf_att"]);
#endif

    int attlevel = 0;
    bool attlevel_ok = Utility::parse_int(m["hf_att"].c_str(), attlevel);
    // Validate the parsed int before narrowing to uint8_t so that
    // out-of-range values (e.g. 256) cannot wrap around the check.
    if (!attlevel_ok || (attlevel < 0) || (attlevel > 8)) {
      m_error = "Invalid HF att level";
      return false;
    }
    hfAttLevel = static_cast<uint8_t>(attlevel);
  }

  m_confFreq = frequency;
  return configure(sampleRateIndex, hfAttLevel, frequency);
}

bool AirspyHFSource::start(DataBuffer<IQSample> *buf,
                           std::atomic_bool *stop_flag) {
  m_buf = buf;
  m_stop_flag = stop_flag;

  if (m_thread == 0) {
#ifdef DEBUG_AIRSPYHFSOURCE
    fmt::println(stderr, "AirspyHFSource::start: starting");
#endif
    m_running = true;
    // --realtime: period of one library block (airspyhf_get_output_size()).
    const double rate = static_cast<double>(m_sampleRate);
    make_producer("Airspy HF", (m_dev && rate > 0.0)
                                   ? airspyhf_get_output_size(m_dev) / rate
                                   : 0.0);
    try {
      m_thread = std::make_unique<std::thread>(run, m_dev, m_stop_flag);
    } catch (const std::exception &e) {
      m_running = false;
      m_error = fmt::format(
          "AirspyHFSource: cannot start the source thread: {}", e.what());
      return false;
    }
    return true;
  } else {
    fmt::println(stderr, "AirspyHFSource::start: error");
    m_error = "Source thread already started";
    return false;
  }
}

void AirspyHFSource::run(airspyhf_device *dev, std::atomic_bool *stop_flag) {
#ifdef DEBUG_AIRSPYHFSOURCE
  fmt::println(stderr, "AirspyHFSource::run");
#endif
  AirspyHFSource *self = m_this.load();
  ProducerPolicy *policy = self ? self->m_producer.get() : nullptr;

  // --realtime: airspyhf_start() creates exactly two threads (consumer and
  // transfer) before it returns; give them the policy.
  ProducerPolicy::ThreadSet before =
      policy ? ProducerPolicy::snapshot() : ProducerPolicy::ThreadSet();
  airspyhf_error rc = (airspyhf_error)airspyhf_start(dev, rx_callback, nullptr);
  if (policy && rc == AIRSPYHF_SUCCESS) {
    ProducerPolicy::ThreadSet after = ProducerPolicy::snapshot();
    policy->apply_new(before, after, 2);
  }
  if (policy) {
    policy->mark_ready(); // also when the start call failed
  }

  // A stop request comes from the caller's stop flag or from stop(). A local
  // class instead of a lambda, so that the type has a name; it has the same
  // access to the private members as run().
  struct StopCheck {
    const std::atomic_bool *flag;
    AirspyHFSource *self;
    bool operator()() const {
      return flag->load() ||
             (self && (self->m_stop_request.load() || self->thread_failed()));
    }
  };
  const StopCheck stop_requested{stop_flag, self};

  if (rc == AIRSPYHF_SUCCESS) {
    while (!stop_requested() && (airspyhf_is_streaming(dev) == true)) {
      Utility::millisleep(100);
      if (policy) {
        policy->tick();
      }
    }
    // Streaming ended without a request: the device was lost or stalled.
    const bool lost = !stop_requested();
    if (policy) {
      policy->check(); // the library threads are still running
    }

    // Only this thread stops streaming; stop() requests it and joins.
    const airspyhf_error stop_rc = (airspyhf_error)airspyhf_stop(dev);
    if (stop_rc != AIRSPYHF_SUCCESS) {
      StderrLog::println("AirspyHFSource::run: Cannot stop Airspy HF Rx: {}",
                         fmt::underlying(stop_rc));
    }
    if (lost && self) {
      self->fail_from_thread("Airspy HF: the device stopped streaming");
    }
  } else {
    StderrLog::println("AirspyHFSource::run: Cannot start Airspy HF Rx: {}",
                       fmt::underlying(rc));
    if (self) {
      self->fail_from_thread(
          fmt::format("Airspy HF: cannot start Rx: {}", fmt::underlying(rc)));
    }
  }

  // Wake a consumer blocked in DataBuffer::pull(), so that the main loop ends.
  if (self && self->m_buf) {
    self->m_buf->push_end();
  }
}

bool AirspyHFSource::stop() {
#ifdef DEBUG_AIRSPYHFSOURCE
  fmt::println(stderr, "AirspyHFSource::stop");
#endif
  // Idempotent: only act when the source thread has not been joined yet, so
  // the destructor can call stop() unconditionally.
  if (m_thread) {
    // Make the run() loop fall through even if the caller did not set
    // *m_stop_flag, so join() cannot deadlock. run() alone calls
    // airspyhf_stop().
    m_stop_request.store(true);
    if (m_producer) {
      m_producer->check(); // last check; run() ends the library threads later
    }
    m_thread->join();
    m_thread.reset();
    collect_thread_error();
  }
  return true;
}

int AirspyHFSource::rx_callback(airspyhf_transfer_t *transfer) {
  AirspyHFSource *self = m_this.load();
  // The library reports the number of complex samples as an int. Do not trust
  // it: a negative value would become a huge size_t, and a huge value would
  // make the callback allocate without bound. A transfer of no samples is
  // ignored.
  const int sample_count = transfer->sample_count;
  if (sample_count < 0 || sample_count > max_transfer_samples) {
    if (self) {
      self->fail_from_thread(fmt::format(
          "Airspy HF: invalid sample count {} in a transfer", sample_count));
    }
    return 0;
  }
  // interleaved I/Q samples
  const std::size_t len = static_cast<std::size_t>(sample_count) * 2;
  if (self && len > 0) {
    if (self->m_producer) {
      self->m_producer->on_callback();
    }
    // Accumulate the device-reported dropped samples (never reported before).
    self->m_dropped_samples.fetch_add(transfer->dropped_samples,
                                      std::memory_order_relaxed);
    // No exception may cross the C library frames. Record the failure; run()
    // sees it and ends the stream.
    try {
      self->callback((float *)transfer->samples, len);
    } catch (const std::exception &e) {
      self->fail_from_thread(
          fmt::format("exception in the rx callback: {}", e.what()));
    } catch (...) {
      self->fail_from_thread("unknown exception in the rx callback");
    }
  }

  return 0;
}

void AirspyHFSource::callback(const float *buf, std::size_t len) {
  IQSampleVector iqsamples;

  iqsamples.resize(len / 2);

  // buf holds len / 2 interleaved float I/Q pairs, the same layout as
  // std::complex<float>, which may be accessed as an array of two floats.
  std::memcpy(reinterpret_cast<float *>(iqsamples.data()), buf,
              (len / 2) * 2 * sizeof(float));

  if (m_buf) {
    m_buf->push(std::move(iqsamples));
  }
}
