#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <wledimuudp/motion_features.hpp>

namespace wledimuudp::firmware {

// Serial acquisition only; never transmitted as WLED UDP.
// WIMU[4], timestamp LE64, 6 LE binary32 values, sequence LE32,
// valid byte, version=1 byte, CRC16-CCITT LE16 over first 42 bytes.
inline constexpr std::size_t kSensorTracePacketSize = 44U;
using SensorTracePacket = std::array<std::uint8_t, kSensorTracePacketSize>;

struct SensorTraceRecord {
  motion::ImuSample sample{};
  std::uint32_t sequence{0U};
};

std::uint16_t sensor_trace_crc(const std::uint8_t *data, std::size_t size) noexcept;
SensorTracePacket encode_sensor_trace(const SensorTraceRecord &record) noexcept;
bool decode_sensor_trace(const std::uint8_t *data, std::size_t size,
                         SensorTraceRecord &record) noexcept;

} // namespace wledimuudp::firmware
