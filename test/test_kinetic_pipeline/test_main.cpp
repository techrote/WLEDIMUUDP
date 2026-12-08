#include <unity.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/firmware_support.hpp>
#include <wledimuudp/instrument_pipeline.hpp>
#include <wledimuudp/sensor_trace.hpp>

namespace {

using wledimuudp::firmware::FixedRateGate;
using wledimuudp::firmware::InstrumentPipeline;
using wledimuudp::mapping::MappingConfig;
using wledimuudp::mapping::MappingProfile;
using wledimuudp::motion::ImuSample;
using wledimuudp::protocol::SyntheticAudioFrame;

ImuSample quiet(const std::uint64_t time) {
  return {time, {0.0F, 0.0F, 1.0F}, {}, true};
}

void test_delay_cannot_create_one_millisecond_packet_pair() {
  FixedRateGate gate(20000U);
  TEST_ASSERT_TRUE(gate.due(0U));
  TEST_ASSERT_TRUE(gate.due(39000U));
  TEST_ASSERT_FALSE(gate.due(40000U));
  TEST_ASSERT_FALSE(gate.due(58999U));
  TEST_ASSERT_TRUE(gate.due(59000U));
}

void test_completion_deferral_bounds_transmission_work() {
  FixedRateGate gate(20000U);
  TEST_ASSERT_TRUE(gate.due(0U));
  gate.defer_from(9000U);
  TEST_ASSERT_FALSE(gate.due(20000U));
  TEST_ASSERT_FALSE(gate.due(28999U));
  TEST_ASSERT_TRUE(gate.due(29000U));
  gate.defer_from(10000U); // An old observation must not move the gate backwards.
  TEST_ASSERT_FALSE(gate.due(30000U));
}

void test_long_jitter_schedule_always_honours_minimum_spacing() {
  FixedRateGate gate(20000U);
  std::uint64_t now = 0U;
  std::uint64_t previous = 0U;
  std::size_t sent = 0U;
  for (std::size_t index = 0U; index < 50000U; ++index) {
    now += (index % 19U == 0U) ? 39000U : 997U;
    if (gate.due(now)) {
      if (sent > 0U) {
        TEST_ASSERT_TRUE(now - previous >= 20000U);
      }
      previous = now;
      ++sent;
    }
  }
  TEST_ASSERT_TRUE(sent > 1000U);
}

void test_rate_gate_handles_large_timestamps_without_overflow() {
  FixedRateGate gate(20000U);
  const auto start = std::numeric_limits<std::uint64_t>::max() - 60000U;
  TEST_ASSERT_TRUE(gate.due(start));
  TEST_ASSERT_FALSE(gate.due(start + 19999U));
  TEST_ASSERT_TRUE(gate.due(start + 20000U));
  TEST_ASSERT_TRUE(gate.due(start + 60000U));
  TEST_ASSERT_FALSE(gate.due(1U));
}

void test_startup_calibration_rejects_duplicate_and_reverse_time() {
  wledimuudp::firmware::StartupCalibration calibration;
  TEST_ASSERT_TRUE(calibration.add(quiet(100U)));
  TEST_ASSERT_FALSE(calibration.add(quiet(100U)));
  TEST_ASSERT_FALSE(calibration.add(quiet(99U)));
  TEST_ASSERT_EQUAL_UINT32(1U, calibration.sample_count());
  TEST_ASSERT_EQUAL_UINT32(2U, calibration.invalid_sample_count());
  TEST_ASSERT_FALSE(calibration.ready());
}

void test_startup_calibration_rejects_direction_change_at_constant_one_g() {
  wledimuudp::firmware::StartupCalibration calibration;
  for (std::uint64_t index = 0U; index < 256U; ++index) {
    const float angle = 0.08F * static_cast<float>(index) / 255.0F;
    auto sample = quiet(index * 4460U + 1U);
    sample.accel_g = {0.0F, std::sin(angle), std::cos(angle)};
    sample.gyro_dps = {4.0F, 0.0F, 0.0F}; // Under the old 5 dps raw threshold.
    TEST_ASSERT_TRUE(calibration.add(sample));
  }
  wledimuudp::motion::MotionCalibration out{};
  TEST_ASSERT_EQUAL(wledimuudp::firmware::CalibrationResult::kMotionDetected,
                    calibration.finalize(out));
}

void test_trace_crc_standard_check_value() {
  constexpr std::array<std::uint8_t, 9> check{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  TEST_ASSERT_EQUAL_HEX16(0x29B1U,
                          wledimuudp::firmware::sensor_trace_crc(check.data(), check.size()));
}

void test_trace_has_explicit_units_offsets_and_roundtrip() {
  const wledimuudp::firmware::SensorTraceRecord input{
      {0x0102030405060708ULL, {1.0F, -2.0F, 0.5F}, {0.0F, 90.0F, -30.0F}, true}, 0x12345678U};
  const auto packet = wledimuudp::firmware::encode_sensor_trace(input);
  TEST_ASSERT_EQUAL_UINT32(44U, packet.size());
  TEST_ASSERT_EQUAL_HEX8('W', packet[0]);
  TEST_ASSERT_EQUAL_HEX8(0x08U, packet[4]);
  TEST_ASSERT_EQUAL_HEX8(0x01U, packet[11]);
  constexpr std::array<std::uint8_t, 4> one_float{0U, 0U, 0x80U, 0x3FU};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(one_float.data(), packet.data() + 12U, 4U);
  TEST_ASSERT_EQUAL_HEX8(0x78U, packet[36]);
  TEST_ASSERT_EQUAL_HEX8(1U, packet[40]);
  TEST_ASSERT_EQUAL_HEX8(1U, packet[41]);
  wledimuudp::firmware::SensorTraceRecord output{};
  TEST_ASSERT_TRUE(wledimuudp::firmware::decode_sensor_trace(packet.data(), packet.size(), output));
  TEST_ASSERT_EQUAL_UINT64(input.sample.timestamp_us, output.sample.timestamp_us);
  TEST_ASSERT_EQUAL_UINT32(input.sequence, output.sequence);
  TEST_ASSERT_EQUAL_FLOAT(-2.0F, output.sample.accel_g.y);
  TEST_ASSERT_EQUAL_FLOAT(90.0F, output.sample.gyro_dps.y);
  TEST_ASSERT_TRUE(output.sample.valid);
}

void test_trace_rejects_every_single_byte_corruption_and_truncation() {
  const auto packet = wledimuudp::firmware::encode_sensor_trace({quiet(123U), 7U});
  wledimuudp::firmware::SensorTraceRecord output{};
  for (std::size_t byte = 0U; byte < packet.size(); ++byte) {
    auto changed = packet;
    changed[byte] ^= 1U;
    TEST_ASSERT_FALSE(
        wledimuudp::firmware::decode_sensor_trace(changed.data(), changed.size(), output));
    TEST_ASSERT_FALSE(output.sample.valid);
  }
  for (std::size_t size = 0U; size < packet.size(); ++size) {
    TEST_ASSERT_FALSE(wledimuudp::firmware::decode_sensor_trace(packet.data(), size, output));
  }
}

void test_invalid_trace_input_remains_invalid_and_finite() {
  auto sample = quiet(42U);
  sample.accel_g.x = std::numeric_limits<float>::quiet_NaN();
  const auto packet = wledimuudp::firmware::encode_sensor_trace({sample, 3U});
  wledimuudp::firmware::SensorTraceRecord output{};
  TEST_ASSERT_TRUE(wledimuudp::firmware::decode_sensor_trace(packet.data(), packet.size(), output));
  TEST_ASSERT_FALSE(output.sample.valid);
  TEST_ASSERT_TRUE(std::isfinite(output.sample.accel_g.x));
  TEST_ASSERT_EQUAL_UINT64(42U, output.sample.timestamp_us);
}

void test_pipeline_balanced_reproduces_original_processing_bytes() {
  InstrumentPipeline pipeline;
  wledimuudp::motion::MotionFeatureExtractor legacy;
  wledimuudp::mapping::SyntheticAudioMapper mapper;
  FixedRateGate reference_gate(20000U);
  SyntheticAudioFrame actual{};
  std::size_t frames = 0U;
  for (std::uint64_t i = 0U; i < 1000U; ++i) {
    auto sample = quiet(i * 4460U + 1U);
    sample.accel_g.x = 0.1F * std::sin(static_cast<float>(i) * 0.035F);
    sample.gyro_dps.z = i > 300U && i < 600U ? 90.0F : 0.0F;
    pipeline.process(sample);
    const auto features = legacy.process(sample);
    const bool generated = pipeline.generate(sample.timestamp_us, actual);
    TEST_ASSERT_EQUAL(reference_gate.due(sample.timestamp_us), generated);
    if (generated) {
      const auto expected = wledimuudp::protocol::encode_audio_sync_v2(mapper.map(features));
      const auto bytes = wledimuudp::protocol::encode_audio_sync_v2(actual);
      TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(), bytes.data(), bytes.size());
      ++frames;
    }
  }
  TEST_ASSERT_TRUE(frames > 150U);
}

void test_pipeline_suppresses_invalid_stale_and_future_features() {
  MappingConfig config{};
  config.profile = MappingProfile::kKineticPerformanceV1;
  InstrumentPipeline pipeline(config);
  SyntheticAudioFrame frame{};
  pipeline.process(quiet(1000000U));
  TEST_ASSERT_FALSE(pipeline.generate(999999U, frame));
  TEST_ASSERT_TRUE(pipeline.generate(1020000U, frame));
  TEST_ASSERT_FALSE(pipeline.generate(1120000U, frame));
  auto bad = quiet(1130000U);
  bad.valid = false;
  pipeline.process(bad);
  TEST_ASSERT_FALSE(pipeline.generate(1140000U, frame));
  TEST_ASSERT_FALSE(frame.sample_peak);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, frame.sample_raw);
}

void test_profile_change_clears_state_without_bypassing_cadence() {
  InstrumentPipeline pipeline;
  SyntheticAudioFrame frame{};
  pipeline.process(quiet(1U));
  TEST_ASSERT_TRUE(pipeline.generate(1U, frame));
  MappingConfig config{};
  config.profile = MappingProfile::kOrientationV1;
  pipeline.set_mapping_config(config);
  TEST_ASSERT_FALSE(pipeline.features().input_valid);
  pipeline.process(quiet(1000U));
  TEST_ASSERT_FALSE(pipeline.generate(1000U, frame));
  pipeline.process(quiet(20001U));
  TEST_ASSERT_TRUE(pipeline.generate(20001U, frame));
  TEST_ASSERT_FALSE(frame.sample_peak);
}

void test_rate_configuration_rounds_up_and_bounds_invalid_inputs() {
  TEST_ASSERT_EQUAL_UINT64(20409U, InstrumentPipeline({}, 49U).packet_period_us());
  TEST_ASSERT_EQUAL_UINT64(20000U, InstrumentPipeline({}, 1000U).packet_period_us());
  TEST_ASSERT_EQUAL_UINT64(1000000U, InstrumentPipeline({}, 0U).packet_period_us());
}

void test_control_change_preserves_motion_estimate_during_acceleration() {
  MappingConfig config{};
  config.profile = MappingProfile::kKineticPerformanceV1;
  InstrumentPipeline reference(config);
  InstrumentPipeline changed(config);
  for (std::uint64_t index = 0U; index < 250U; ++index) {
    auto sample = quiet(index * 5000U + 1U);
    if (index > 200U) {
      sample.accel_g.x = 0.30F;
    }
    reference.process(sample);
    changed.process(sample);
  }
  config.output_gain = 0.7F;
  changed.set_mapping_config(config);
  auto sample = quiet(1250001U);
  sample.accel_g.x = 0.30F;
  const auto expected = reference.process(sample);
  const auto actual = changed.process(sample);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, expected.orientation.x, actual.orientation.x);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, expected.orientation.z, actual.orientation.z);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, expected.linear_accel_g.x, actual.linear_accel_g.x);
}

void test_rejected_sample_cannot_poison_inactive_legacy_extractor() {
  MappingConfig config{};
  config.profile = MappingProfile::kKineticPerformanceV1;
  InstrumentPipeline pipeline(config);
  for (std::uint64_t index = 0U; index < 100U; ++index) {
    pipeline.process(quiet(index * 5000U + 1U));
  }
  auto impossible = quiet(500001U);
  impossible.accel_g.x = 1000.0F;
  TEST_ASSERT_FALSE(pipeline.process(impossible).input_valid);
  config.profile = MappingProfile::kBalancedV1;
  pipeline.set_mapping_config(config);
  const auto recovered = pipeline.process(quiet(505001U));
  TEST_ASSERT_TRUE(recovered.input_valid);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, 0.0F, recovered.linear_accel_magnitude_g);
}

void test_invalid_span_consumes_unemitted_strike_on_recovery() {
  MappingConfig config{};
  config.profile = MappingProfile::kPercussionV1;
  InstrumentPipeline pipeline(config);
  SyntheticAudioFrame frame{};
  for (std::uint64_t index = 0U; index <= 200U; ++index) {
    const auto sample = quiet(index * 5000U + 1U);
    pipeline.process(sample);
    pipeline.generate(sample.timestamp_us, frame);
  }
  auto impact = quiet(1005001U);
  impact.accel_g.z = 3.0F;
  const auto features = pipeline.process(impact);
  TEST_ASSERT_TRUE(features.impact_sequence > 0U);
  auto invalid = quiet(1010001U);
  invalid.valid = false;
  pipeline.process(invalid);
  pipeline.process(quiet(1015001U));
  pipeline.process(quiet(1020001U));
  TEST_ASSERT_TRUE(pipeline.generate(1020001U, frame));
  TEST_ASSERT_FALSE(frame.sample_peak);
}

} // namespace

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_delay_cannot_create_one_millisecond_packet_pair);
  RUN_TEST(test_completion_deferral_bounds_transmission_work);
  RUN_TEST(test_long_jitter_schedule_always_honours_minimum_spacing);
  RUN_TEST(test_rate_gate_handles_large_timestamps_without_overflow);
  RUN_TEST(test_startup_calibration_rejects_duplicate_and_reverse_time);
  RUN_TEST(test_startup_calibration_rejects_direction_change_at_constant_one_g);
  RUN_TEST(test_trace_crc_standard_check_value);
  RUN_TEST(test_trace_has_explicit_units_offsets_and_roundtrip);
  RUN_TEST(test_trace_rejects_every_single_byte_corruption_and_truncation);
  RUN_TEST(test_invalid_trace_input_remains_invalid_and_finite);
  RUN_TEST(test_pipeline_balanced_reproduces_original_processing_bytes);
  RUN_TEST(test_pipeline_suppresses_invalid_stale_and_future_features);
  RUN_TEST(test_profile_change_clears_state_without_bypassing_cadence);
  RUN_TEST(test_rate_configuration_rounds_up_and_bounds_invalid_inputs);
  RUN_TEST(test_control_change_preserves_motion_estimate_during_acceleration);
  RUN_TEST(test_rejected_sample_cannot_poison_inactive_legacy_extractor);
  RUN_TEST(test_invalid_span_consumes_unemitted_strike_on_recovery);
  return UNITY_END();
}
