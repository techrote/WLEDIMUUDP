#include <wledimuudp/sensor_trace.hpp>

#include <climits>
#include <cstring>
#include <limits>

namespace wledimuudp::firmware {
namespace {

static_assert(CHAR_BIT == 8 && sizeof(float) == 4U && std::numeric_limits<float>::is_iec559,
              "sensor traces require 8-bit bytes and IEEE-754 binary32");

void put_u32(SensorTracePacket &out, const std::size_t offset, const std::uint32_t value) {
  for (unsigned byte = 0U; byte < 4U; ++byte) {
    out[offset + byte] = static_cast<std::uint8_t>(value >> (byte * 8U));
  }
}

std::uint32_t get_u32(const std::uint8_t *data) {
  return static_cast<std::uint32_t>(data[0]) | (static_cast<std::uint32_t>(data[1]) << 8U) |
         (static_cast<std::uint32_t>(data[2]) << 16U) |
         (static_cast<std::uint32_t>(data[3]) << 24U);
}

void put_float(SensorTracePacket &out, const std::size_t offset, const float value) {
  std::uint32_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  put_u32(out, offset, bits);
}

float get_float(const std::uint8_t *data) {
  const std::uint32_t bits = get_u32(data);
  float value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

} // namespace

std::uint16_t sensor_trace_crc(const std::uint8_t *data, const std::size_t size) noexcept {
  std::uint16_t crc = 0xFFFFU;
  if (data == nullptr) {
    return crc;
  }
  for (std::size_t index = 0U; index < size; ++index) {
    crc ^= static_cast<std::uint16_t>(data[index]) << 8U;
    for (unsigned bit = 0U; bit < 8U; ++bit) {
      crc = static_cast<std::uint16_t>((crc & 0x8000U) != 0U ? (crc << 1U) ^ 0x1021U : crc << 1U);
    }
  }
  return crc;
}

SensorTracePacket encode_sensor_trace(const SensorTraceRecord &record) noexcept {
  SensorTracePacket packet{};
  packet[0] = 'W';
  packet[1] = 'I';
  packet[2] = 'M';
  packet[3] = 'U';
  put_u32(packet, 4U, static_cast<std::uint32_t>(record.sample.timestamp_us));
  put_u32(packet, 8U, static_cast<std::uint32_t>(record.sample.timestamp_us >> 32U));
  const bool finite = motion::finite_sample(record.sample);
  const auto accel = finite ? record.sample.accel_g : motion::Vec3{};
  const auto gyro = finite ? record.sample.gyro_dps : motion::Vec3{};
  put_float(packet, 12U, accel.x);
  put_float(packet, 16U, accel.y);
  put_float(packet, 20U, accel.z);
  put_float(packet, 24U, gyro.x);
  put_float(packet, 28U, gyro.y);
  put_float(packet, 32U, gyro.z);
  put_u32(packet, 36U, record.sequence);
  packet[40] = finite ? 1U : 0U;
  packet[41] = 1U;
  const std::uint16_t crc = sensor_trace_crc(packet.data(), 42U);
  packet[42] = static_cast<std::uint8_t>(crc);
  packet[43] = static_cast<std::uint8_t>(crc >> 8U);
  return packet;
}

bool decode_sensor_trace(const std::uint8_t *data, const std::size_t size,
                         SensorTraceRecord &record) noexcept {
  record = {};
  record.sample.valid = false;
  if (data == nullptr || size != kSensorTracePacketSize || data[0] != 'W' || data[1] != 'I' ||
      data[2] != 'M' || data[3] != 'U' || data[40] > 1U || data[41] != 1U) {
    return false;
  }
  const auto expected_crc =
      static_cast<std::uint16_t>(data[42] | (static_cast<std::uint16_t>(data[43]) << 8U));
  if (sensor_trace_crc(data, 42U) != expected_crc) {
    return false;
  }
  SensorTraceRecord candidate{};
  candidate.sample.timestamp_us =
      get_u32(data + 4U) | (static_cast<std::uint64_t>(get_u32(data + 8U)) << 32U);
  candidate.sample.accel_g = {get_float(data + 12U), get_float(data + 16U), get_float(data + 20U)};
  candidate.sample.gyro_dps = {get_float(data + 24U), get_float(data + 28U), get_float(data + 32U)};
  candidate.sample.valid = true;
  if (!motion::finite_sample(candidate.sample)) {
    return false;
  }
  candidate.sample.valid = data[40] != 0U;
  candidate.sequence = get_u32(data + 36U);
  record = candidate;
  return true;
}

} // namespace wledimuudp::firmware
