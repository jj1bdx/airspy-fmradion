// airspy-fmradion
// Software decoder for FM broadcast radio with Airspy
//
// Copyright (C) 2026 Kenji Rikitake, JJ1BDX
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

#ifndef INCLUDE_SPYSERVERPROTOCOL_H
#define INCLUDE_SPYSERVERPROTOCOL_H

// The subset of the Airspy SpyServer protocol that an IQ-only client needs:
// constants, command encoders, message parsers and IQ sample converters.
//
// All header and control-message fields are little-endian 32-bit unsigned
// integers (IQ message bodies carry 8-, 16- or 24-bit integers or floats;
// see convert_iq()). Fields are read and written at explicit byte offsets,
// independent of the host byte order and of struct packing.
//
// Reference for the constants and the field order (protocol facts; no code
// is copied from it): the SDR++ header
// source_modules/spyserver_source/src/spyserver_protocol.h
// https://github.com/AlexandreRouma/SDRPlusPlus

#include <algorithm>
#include <array>
#include <bit>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

#include "SoftFM.h"

namespace spyserver {

static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4,
              "IQ float messages carry IEEE 754 single-precision values");

// Protocol version 2.0.1700: major in bits 31-24, minor in bits 23-16,
// build in bits 15-0.
inline constexpr std::uint32_t protocol_version =
    (2u << 24) | (0u << 16) | 1700u;

// Sizes in bytes.
inline constexpr std::size_t command_header_size = 8;
inline constexpr std::size_t setting_command_size = command_header_size + 8;
inline constexpr std::size_t message_header_size = 20;
inline constexpr std::size_t device_info_size = 48;
inline constexpr std::size_t client_sync_size = 36;
inline constexpr std::size_t max_command_body_size = 256;
inline constexpr std::size_t max_message_body_size = 1u << 20;

// Client name sent in HELLO.
inline constexpr std::string_view client_name = "airspy-fmradion";

enum class Command : std::uint32_t {
  Hello = 0,
  SetSetting = 2,
  Ping = 3,
};

enum class Setting : std::uint32_t {
  StreamingMode = 0,
  StreamingEnabled = 1,
  Gain = 2,
  IqFormat = 100,
  IqFrequency = 101,
  IqDecimation = 102,
  IqDigitalGain = 103,
};

// Stream types; also the values of the StreamingMode setting.
enum class StreamType : std::uint32_t {
  Status = 0,
  Iq = 1,
  Af = 2,
  Fft = 4,
};

// Values of the IqFormat setting and of DeviceInfo::forced_iq_format.
enum class StreamFormat : std::uint32_t {
  Invalid = 0,
  Uint8 = 1,
  Int16 = 2,
  Int24 = 3,
  Float = 4,
  Dint4 = 5,
};

// Message types (the low 16 bits of the MessageType header field).
enum class MessageType : std::uint32_t {
  DeviceInfo = 0,
  ClientSync = 1,
  Pong = 2,
  ReadSetting = 3,
  IqUint8 = 100,
  IqInt16 = 101,
  IqInt24 = 102,
  IqFloat = 103,
};

enum class DeviceType : std::uint32_t {
  Invalid = 0,
  AirspyOne = 1, // Airspy R2 and Mini
  AirspyHF = 2,
  RtlSdr = 3,
};

// Read a little-endian 32-bit value.
inline std::uint32_t load_le32(const std::uint8_t *p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

// Read a little-endian signed 24-bit value. Place the 24 bits at the top of a
// 32-bit word and shift back down, which sign extends (arithmetic shift is
// defined in C++20).
inline std::int32_t load_le24_signed(const std::uint8_t *p) {
  const std::uint32_t u = static_cast<std::uint32_t>(p[0]) |
                          (static_cast<std::uint32_t>(p[1]) << 8) |
                          (static_cast<std::uint32_t>(p[2]) << 16);
  return static_cast<std::int32_t>(u << 8) >> 8;
}

// Write a little-endian 32-bit value.
inline void store_le32(std::uint8_t *p, std::uint32_t v) {
  p[0] = static_cast<std::uint8_t>(v);
  p[1] = static_cast<std::uint8_t>(v >> 8);
  p[2] = static_cast<std::uint8_t>(v >> 16);
  p[3] = static_cast<std::uint8_t>(v >> 24);
}

// Encode a HELLO command: the header, the protocol version, then the name
// bytes without a terminating NUL. The name is truncated so that the body
// fits in max_command_body_size.
inline std::vector<std::uint8_t>
encode_hello(std::string_view name = client_name) {
  const std::size_t name_size =
      std::min(name.size(), max_command_body_size - 4);
  const std::size_t body_size = 4 + name_size;
  std::vector<std::uint8_t> out(command_header_size + body_size);
  store_le32(out.data(), static_cast<std::uint32_t>(Command::Hello));
  store_le32(out.data() + 4, static_cast<std::uint32_t>(body_size));
  store_le32(out.data() + 8, protocol_version);
  std::copy_n(name.data(), name_size, out.data() + 12);
  return out;
}

// Encode a SET_SETTING command (16 bytes).
inline std::array<std::uint8_t, setting_command_size>
encode_setting(Setting setting, std::uint32_t value) {
  std::array<std::uint8_t, setting_command_size> out{};
  store_le32(out.data(), static_cast<std::uint32_t>(Command::SetSetting));
  store_le32(out.data() + 4, 8);
  store_le32(out.data() + 8, static_cast<std::uint32_t>(setting));
  store_le32(out.data() + 12, value);
  return out;
}

// Server message header (20 bytes).
struct MessageHeader {
  std::uint32_t protocol_id = 0;
  std::uint32_t message_type = 0; // upper 16 bits are flags
  std::uint32_t stream_type = 0;
  std::uint32_t sequence_number = 0;
  std::uint32_t body_size = 0;

  // The message type without the flag bits.
  std::uint32_t type() const { return message_type & 0xffffu; }
};

// Parse a message header. p must point to message_header_size (20) readable
// bytes.
inline MessageHeader parse_header(const std::uint8_t *p) {
  MessageHeader h;
  h.protocol_id = load_le32(p);
  h.message_type = load_le32(p + 4);
  h.stream_type = load_le32(p + 8);
  h.sequence_number = load_le32(p + 12);
  h.body_size = load_le32(p + 16);
  return h;
}

// Return true if the body size in a header is within max_message_body_size.
// A larger body is a protocol error.
inline bool body_size_ok(const MessageHeader &h) {
  return h.body_size <= max_message_body_size;
}

// Return true if a server protocol ID has the same major and minor version
// as protocol_version. The build number is not compared.
inline bool protocol_compatible(std::uint32_t protocol_id) {
  return (protocol_id >> 16) == (protocol_version >> 16);
}

// DEVICE_INFO body.
struct DeviceInfo {
  std::uint32_t device_type = 0;
  std::uint32_t device_serial = 0;
  std::uint32_t maximum_sample_rate = 0;
  std::uint32_t maximum_bandwidth = 0;
  std::uint32_t decimation_stage_count = 0;
  std::uint32_t gain_stage_count = 0;
  std::uint32_t maximum_gain_index = 0;
  std::uint32_t minimum_frequency = 0;
  std::uint32_t maximum_frequency = 0;
  std::uint32_t resolution = 0;
  std::uint32_t minimum_iq_decimation = 0;
  std::uint32_t forced_iq_format = 0;
};

// Parse a DEVICE_INFO body. Returns false if size is less than
// device_info_size; extra trailing bytes are ignored.
inline bool parse_device_info(const std::uint8_t *body, std::size_t size,
                              DeviceInfo &info) {
  if (size < device_info_size) {
    return false;
  }
  info.device_type = load_le32(body);
  info.device_serial = load_le32(body + 4);
  info.maximum_sample_rate = load_le32(body + 8);
  info.maximum_bandwidth = load_le32(body + 12);
  info.decimation_stage_count = load_le32(body + 16);
  info.gain_stage_count = load_le32(body + 20);
  info.maximum_gain_index = load_le32(body + 24);
  info.minimum_frequency = load_le32(body + 28);
  info.maximum_frequency = load_le32(body + 32);
  info.resolution = load_le32(body + 36);
  info.minimum_iq_decimation = load_le32(body + 40);
  info.forced_iq_format = load_le32(body + 44);
  return true;
}

// CLIENT_SYNC body.
struct ClientSync {
  std::uint32_t can_control = 0;
  std::uint32_t gain = 0;
  std::uint32_t device_center_frequency = 0;
  std::uint32_t iq_center_frequency = 0;
  std::uint32_t fft_center_frequency = 0;
  std::uint32_t minimum_iq_center_frequency = 0;
  std::uint32_t maximum_iq_center_frequency = 0;
  std::uint32_t minimum_fft_center_frequency = 0;
  std::uint32_t maximum_fft_center_frequency = 0;
};

// Parse a CLIENT_SYNC body. Returns false if size is less than
// client_sync_size; extra trailing bytes are ignored.
inline bool parse_client_sync(const std::uint8_t *body, std::size_t size,
                              ClientSync &sync) {
  if (size < client_sync_size) {
    return false;
  }
  sync.can_control = load_le32(body);
  sync.gain = load_le32(body + 4);
  sync.device_center_frequency = load_le32(body + 8);
  sync.iq_center_frequency = load_le32(body + 12);
  sync.fft_center_frequency = load_le32(body + 16);
  sync.minimum_iq_center_frequency = load_le32(body + 20);
  sync.maximum_iq_center_frequency = load_le32(body + 24);
  sync.minimum_fft_center_frequency = load_le32(body + 28);
  sync.maximum_fft_center_frequency = load_le32(body + 32);
  return true;
}

// Return the IQ message type that carries samples of a stream format value
// (a StreamFormat, as sent in IqFormat or received in
// DeviceInfo::forced_iq_format). Returns 0 for a value that is not an IQ
// sample format: Invalid, Dint4 or out of range. 0 is never an IQ message
// type, so it serves as "none".
inline std::uint32_t iq_message_type(std::uint32_t format) {
  switch (format) {
  case static_cast<std::uint32_t>(StreamFormat::Uint8):
    return static_cast<std::uint32_t>(MessageType::IqUint8);
  case static_cast<std::uint32_t>(StreamFormat::Int16):
    return static_cast<std::uint32_t>(MessageType::IqInt16);
  case static_cast<std::uint32_t>(StreamFormat::Int24):
    return static_cast<std::uint32_t>(MessageType::IqInt24);
  case static_cast<std::uint32_t>(StreamFormat::Float):
    return static_cast<std::uint32_t>(MessageType::IqFloat);
  default:
    return 0;
  }
}

// Return the number of bytes of one complex sample (an I, Q pair) in an IQ
// message type (the value of MessageHeader::type()), or 0 if the type is not
// an IQ message.
inline std::size_t iq_sample_size(std::uint32_t type) {
  switch (type) {
  case static_cast<std::uint32_t>(MessageType::IqUint8):
    return 2;
  case static_cast<std::uint32_t>(MessageType::IqInt16):
    return 4;
  case static_cast<std::uint32_t>(MessageType::IqInt24):
    return 6;
  case static_cast<std::uint32_t>(MessageType::IqFloat):
    return 8;
  default:
    return 0;
  }
}

// Return true if type is an IQ message type and size is a whole number of
// samples. A body that fails this check is a protocol error.
inline bool iq_body_valid(std::uint32_t type, std::size_t size) {
  const std::size_t sample_size = iq_sample_size(type);
  return sample_size != 0 && size % sample_size == 0;
}

// Convert the body of an IQ message to samples with a full scale of +-1.0,
// writing them to out. type is MessageHeader::type(). out must hold
// size / iq_sample_size(type) elements. Returns the number of samples
// written, size / iq_sample_size(type); trailing bytes that do not make a
// whole sample are ignored (check iq_body_valid() first). Returns 0 if type
// is not an IQ message. To convert part of a body, pass
// body + k * iq_sample_size(type) and a smaller size.
//
// Scales: uint8 is offset binary, (v - 128) / 128, as in RtlSdrSource;
// int16 is v / 32768; int24 is v / 8388608 (sign extended from bit 23);
// float is used as is. The int16, int24 and float scales are assumptions to
// verify with a real server.
inline std::size_t convert_iq(std::uint32_t type, const std::uint8_t *body,
                              std::size_t size, IQSample *out) {
  const std::size_t sample_size = iq_sample_size(type);
  if (sample_size == 0) {
    return 0;
  }
  const std::size_t count = size / sample_size;
  using T = IQSample::value_type;
  switch (type) {
  case static_cast<std::uint32_t>(MessageType::IqUint8): {
    constexpr T scale = T(1) / T(128);
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint8_t *p = body + 2 * i;
      out[i] = IQSample(static_cast<T>(static_cast<int>(p[0]) - 128) * scale,
                        static_cast<T>(static_cast<int>(p[1]) - 128) * scale);
    }
    break;
  }
  case static_cast<std::uint32_t>(MessageType::IqInt16): {
    constexpr T scale = T(1) / T(32768);
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint8_t *p = body + 4 * i;
      const std::int16_t re = static_cast<std::int16_t>(
          static_cast<std::uint16_t>(p[0] | (p[1] << 8)));
      const std::int16_t im = static_cast<std::int16_t>(
          static_cast<std::uint16_t>(p[2] | (p[3] << 8)));
      out[i] = IQSample(re * scale, im * scale);
    }
    break;
  }
  case static_cast<std::uint32_t>(MessageType::IqInt24): {
    constexpr T scale = T(1) / T(8388608);
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint8_t *p = body + 6 * i;
      out[i] = IQSample(static_cast<T>(load_le24_signed(p)) * scale,
                        static_cast<T>(load_le24_signed(p + 3)) * scale);
    }
    break;
  }
  case static_cast<std::uint32_t>(MessageType::IqFloat): {
    for (std::size_t i = 0; i < count; ++i) {
      const std::uint8_t *p = body + 8 * i;
      out[i] = IQSample(std::bit_cast<float>(load_le32(p)),
                        std::bit_cast<float>(load_le32(p + 4)));
    }
    break;
  }
  default:
    return 0;
  }
  return count;
}

// Names for messages.

inline const char *stream_format_name(std::uint32_t format) {
  switch (format) {
  case static_cast<std::uint32_t>(StreamFormat::Uint8):
    return "uint8";
  case static_cast<std::uint32_t>(StreamFormat::Int16):
    return "int16";
  case static_cast<std::uint32_t>(StreamFormat::Int24):
    return "int24";
  case static_cast<std::uint32_t>(StreamFormat::Float):
    return "float";
  case static_cast<std::uint32_t>(StreamFormat::Dint4):
    return "dint4";
  default:
    return "invalid";
  }
}

inline const char *device_type_name(std::uint32_t device_type) {
  switch (device_type) {
  case static_cast<std::uint32_t>(DeviceType::AirspyOne):
    return "Airspy One";
  case static_cast<std::uint32_t>(DeviceType::AirspyHF):
    return "Airspy HF+";
  case static_cast<std::uint32_t>(DeviceType::RtlSdr):
    return "RTL-SDR";
  default:
    return "unknown";
  }
}

} // namespace spyserver

#endif // INCLUDE_SPYSERVERPROTOCOL_H
