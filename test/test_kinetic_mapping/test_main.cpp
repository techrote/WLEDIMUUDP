#include <unity.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/kinetic_motion.hpp>
#include <wledimuudp/synthetic_audio_mapper.hpp>

#include "../fixtures/motion_traces.hpp"

namespace {

using wledimuudp::mapping::MappingConfig;
using wledimuudp::mapping::MappingProfile;
using wledimuudp::mapping::SyntheticAudioMapper;
using wledimuudp::motion::MotionFeatures;
using wledimuudp::motion::MotionGesture;
using wledimuudp::protocol::SyntheticAudioFrame;

constexpr std::array<MappingProfile, 4> kProfiles{
    MappingProfile::kAmbientFlowV1,
    MappingProfile::kKineticPerformanceV1,
    MappingProfile::kPercussionV1,
    MappingProfile::kOrientationV1,
};

MappingConfig profile_config(const MappingProfile profile) {
  MappingConfig config{};
  config.profile = profile;
  return config;
}

MotionFeatures quiet(const std::uint64_t timestamp_us) {
  MotionFeatures features{};
  features.timestamp_us = timestamp_us;
  features.input_valid = true;
  features.kinetic_valid = true;
  features.gravity_confidence = 1.0F;
  features.gravity_magnitude_g = 1.0F;
  features.gravity_g = {0.0F, 0.0F, 1.0F};
  features.orientation = {0.0F, 0.0F, 1.0F};
  features.still = true;
  features.stillness_confidence = 1.0F;
  return features;
}

void set_pose(MotionFeatures &features, const float roll_deg, const float pitch_deg) {
  constexpr float radians = 3.14159265358979323846F / 180.0F;
  const float roll = roll_deg * radians;
  const float pitch = pitch_deg * radians;
  features.roll_deg = roll_deg;
  features.pitch_deg = pitch_deg;
  features.orientation = {-std::sin(pitch), std::sin(roll) * std::cos(pitch),
                          std::cos(roll) * std::cos(pitch)};
  features.gravity_g = features.orientation;
}

MotionFeatures active(const std::uint64_t timestamp_us) {
  auto features = quiet(timestamp_us);
  features.linear_accel_magnitude_g = 0.18F;
  features.angular_speed_dps = 90.0F;
  features.gyro_dps.z = 90.0F;
  features.jerk_g_per_s = 8.0F;
  features.rotational_energy_dps2 = 8100.0F;
  features.activity_envelope = 0.60F;
  features.motion_energy_instant = 1.2F;
  features.motion_energy_smoothed = 0.80F;
  set_pose(features, 25.0F, -12.0F);
  features.still = false;
  features.stillness_confidence = 0.0F;
  return features;
}

void strike(MotionFeatures &features, const std::uint32_t sequence) {
  features.impact = true;
  features.impact_strength = 0.90F;
  features.impact_sequence = sequence;
  features.impact_timestamp_us = features.timestamp_us;
  features.gesture = MotionGesture::kTap;
  features.gesture_sequence = sequence;
  features.gesture_timestamp_us = features.timestamp_us;
  features.gesture_strength = 0.90F;
}

double band_total(const SyntheticAudioFrame &frame) {
  double result = 0.0;
  for (const auto band : frame.bands) {
    result += band;
  }
  return result;
}

void assert_silent(const SyntheticAudioFrame &frame) {
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, 0.0F, frame.sample_raw);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, 0.0F, frame.sample_smoothed);
  TEST_ASSERT_FLOAT_WITHIN(0.000001F, 0.0F, frame.magnitude);
  TEST_ASSERT_FALSE(frame.sample_peak);
  TEST_ASSERT_EQUAL_UINT32(0U, static_cast<std::uint32_t>(band_total(frame)));
}

void assert_bounded(const SyntheticAudioFrame &frame) {
  TEST_ASSERT_TRUE(std::isfinite(frame.sample_raw));
  TEST_ASSERT_TRUE(std::isfinite(frame.sample_smoothed));
  TEST_ASSERT_TRUE(std::isfinite(frame.magnitude));
  TEST_ASSERT_TRUE(std::isfinite(frame.major_peak));
  TEST_ASSERT_TRUE(frame.sample_raw >= 0.0F && frame.sample_raw <= 255.0F);
  TEST_ASSERT_TRUE(frame.sample_smoothed >= 0.0F && frame.sample_smoothed <= 255.0F);
  TEST_ASSERT_TRUE(frame.magnitude >= 0.0F && frame.magnitude <= 254.0F);
  TEST_ASSERT_TRUE(frame.major_peak > 0.0F);
  for (const auto band : frame.bands) {
    TEST_ASSERT_TRUE(band <= 254U);
  }
  const auto packet = wledimuudp::protocol::encode_audio_sync_v2(frame);
  TEST_ASSERT_TRUE(wledimuudp::protocol::decode_audio_sync_v2(packet).ok());
  TEST_ASSERT_EQUAL_UINT8(0U, packet[6U]);
  TEST_ASSERT_EQUAL_UINT8(0U, packet[7U]);
  TEST_ASSERT_EQUAL_UINT8(0U, packet[17U]);
}

SyntheticAudioFrame run_constant(SyntheticAudioMapper &mapper, MotionFeatures features,
                                 const std::size_t frames, const std::uint64_t period_us = 20000U) {
  SyntheticAudioFrame frame{};
  for (std::size_t index = 0U; index < frames; ++index) {
    features.timestamp_us += period_us;
    frame = mapper.map(features);
  }
  return frame;
}

void test_profile_catalog_and_config_sanitization() {
  constexpr std::array<const char *, 5> slugs{
      "balanced", "ambient", "performance", "percussion", "orientation",
  };
  constexpr std::array<const char *, 5> names{
      "Balanced-v1", "AmbientFlow-v1", "KineticPerformance-v1", "Percussion-v1", "Orientation-v1",
  };
  for (std::size_t index = 0U; index < slugs.size(); ++index) {
    MappingProfile parsed = MappingProfile::kBalancedV1;
    TEST_ASSERT_TRUE(wledimuudp::mapping::parse_mapping_profile(slugs[index], parsed));
    TEST_ASSERT_EQUAL_STRING(slugs[index], wledimuudp::mapping::mapping_profile_slug(parsed));
    TEST_ASSERT_EQUAL_STRING(names[index], wledimuudp::mapping::mapping_profile_name(parsed));
  }
  MappingProfile unchanged = MappingProfile::kPercussionV1;
  TEST_ASSERT_FALSE(wledimuudp::mapping::parse_mapping_profile("Percussion", unchanged));
  TEST_ASSERT_FALSE(wledimuudp::mapping::parse_mapping_profile("", unchanged));
  TEST_ASSERT_FALSE(wledimuudp::mapping::parse_mapping_profile(nullptr, unchanged));
  TEST_ASSERT_TRUE(unchanged == MappingProfile::kPercussionV1);

  auto config = profile_config(MappingProfile::kAmbientFlowV1);
  config.sensitivity = -100.0F;
  config.output_gain = 100.0F;
  config.response = std::numeric_limits<float>::quiet_NaN();
  config.spectral_motion = std::numeric_limits<float>::infinity();
  const SyntheticAudioMapper mapper(config);
  TEST_ASSERT_EQUAL_FLOAT(0.25F, mapper.config().sensitivity);
  TEST_ASSERT_EQUAL_FLOAT(2.0F, mapper.config().output_gain);
  TEST_ASSERT_EQUAL_FLOAT(1.0F, mapper.config().response);
  TEST_ASSERT_EQUAL_FLOAT(0.70F, mapper.config().spectral_motion);
}

void test_balanced_frame_contract_and_new_controls_do_not_retune_it() {
  MotionFeatures features{};
  features.input_valid = true;
  features.orientation = {0.0F, 0.0F, 1.0F};
  features.linear_accel_magnitude_g = 0.11F;
  features.angular_speed_dps = 60.0F;
  features.jerk_g_per_s = 9.0F;
  features.motion_energy_instant = 1.0F;
  features.motion_energy_smoothed = 0.5F;
  features.impact = true;
  SyntheticAudioMapper reference;
  const auto expected = reference.map(features);
  constexpr std::array<std::uint16_t, 16> bands{
      76U, 127U, 127U, 76U, 72U, 121U, 121U, 72U, 69U, 114U, 114U, 69U, 152U, 254U, 254U, 152U,
  };
  TEST_ASSERT_EQUAL_UINT16_ARRAY(bands.data(), expected.bands.data(), bands.size());
  TEST_ASSERT_EQUAL_FLOAT(72.0F, expected.sample_raw);
  TEST_ASSERT_EQUAL_FLOAT(36.0F, expected.sample_smoothed);
  TEST_ASSERT_TRUE(expected.sample_peak);

  MappingConfig config{};
  config.sensitivity = 4.0F;
  config.output_gain = 0.0F;
  config.response = 4.0F;
  config.spectral_motion = 0.0F;
  SyntheticAudioMapper unchanged(config);
  const auto packet = wledimuudp::protocol::encode_audio_sync_v2(unchanged.map(features));
  const auto reference_packet = wledimuudp::protocol::encode_audio_sync_v2(expected);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(reference_packet.data(), packet.data(), packet.size());
}

void test_static_pose_only_excites_explicit_orientation_instrument() {
  for (const auto profile : kProfiles) {
    SyntheticAudioMapper mapper(profile_config(profile));
    auto pose = quiet(0U);
    set_pose(pose, 60.0F, 15.0F);
    const auto frame = run_constant(mapper, pose, 600U);
    if (profile == MappingProfile::kOrientationV1) {
      TEST_ASSERT_TRUE(frame.sample_raw > 40.0F && frame.sample_raw < 80.0F);
      TEST_ASSERT_TRUE(frame.magnitude > 5.0F);
      TEST_ASSERT_FALSE(frame.sample_peak);
    } else {
      assert_silent(frame);
    }
  }
}

void test_profiles_have_distinct_attack_and_spectral_shapes() {
  SyntheticAudioMapper ambient(profile_config(MappingProfile::kAmbientFlowV1));
  SyntheticAudioMapper performance(profile_config(MappingProfile::kKineticPerformanceV1));
  SyntheticAudioMapper percussion(profile_config(MappingProfile::kPercussionV1));
  const auto slow = run_constant(ambient, active(0U), 10U);
  const auto fast = run_constant(performance, active(0U), 10U);
  const auto unstruck = run_constant(percussion, active(0U), 10U);
  TEST_ASSERT_TRUE(fast.sample_raw > slow.sample_raw * 2.0F);
  TEST_ASSERT_TRUE(fast.magnitude > slow.magnitude * 2.0F);
  assert_silent(unstruck);

  auto hit = quiet(220000U);
  strike(hit, 1U);
  const auto strike_frame = percussion.map(hit);
  TEST_ASSERT_TRUE(strike_frame.sample_peak);
  TEST_ASSERT_TRUE(strike_frame.bands[3U] > strike_frame.bands[8U]);
  TEST_ASSERT_TRUE(strike_frame.bands[13U] > strike_frame.bands[8U]);
}

void test_percussion_retains_events_across_slower_consumer_cadence() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kPercussionV1));
  mapper.map(quiet(1000000U));
  auto event = quiet(1020000U);
  strike(event, 1U);
  event.impact = false; // The fast sensor latch/pulse need not still be set.
  event.gesture_event = false;
  event.impact_timestamp_us = 1010000U;
  event.gesture_timestamp_us = 1010000U;
  const auto first = mapper.map(event);
  TEST_ASSERT_TRUE(first.sample_peak);
  TEST_ASSERT_TRUE(first.sample_raw > 100.0F);

  const auto duplicate = mapper.map(event);
  TEST_ASSERT_FALSE(duplicate.sample_peak);
  event.timestamp_us += 20000U;
  TEST_ASSERT_FALSE(mapper.map(event).sample_peak);
  event.timestamp_us += 20000U;
  TEST_ASSERT_FALSE(mapper.map(event).sample_peak);

  event.timestamp_us += 20000U;
  event.impact_sequence = 2U;
  event.gesture_sequence = 2U;
  event.impact_timestamp_us = 100000U;
  event.gesture_timestamp_us = 100000U;
  TEST_ASSERT_FALSE(mapper.map(event).sample_peak);
}

void test_invalid_snapshot_silences_and_resume_consumes_pending_events() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kKineticPerformanceV1));
  run_constant(mapper, active(0U), 40U);
  auto invalid = active(820000U);
  invalid.input_valid = false;
  strike(invalid, 1U);
  assert_silent(mapper.map(invalid));

  auto resumed = active(840000U);
  strike(resumed, 1U);
  TEST_ASSERT_FALSE(mapper.map(resumed).sample_peak);
  resumed.timestamp_us = 1000000U;
  strike(resumed, 2U);
  TEST_ASSERT_TRUE(mapper.map(resumed).sample_peak);

  auto legacy_only = resumed;
  legacy_only.timestamp_us += 20000U;
  legacy_only.kinetic_valid = false;
  assert_silent(mapper.map(legacy_only));
}

void test_persistent_gap_counter_is_visible_after_one_sample_flag_clears() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kPercussionV1));
  mapper.map(quiet(1000000U));
  auto hit = quiet(1020000U);
  strike(hit, 1U);
  TEST_ASSERT_TRUE(mapper.map(hit).sample_peak);
  auto after_gap = quiet(1040000U);
  strike(after_gap, 2U);
  after_gap.timing_gap = false;
  after_gap.timing_gap_sequence = 1U;
  assert_silent(mapper.map(after_gap));
  after_gap.timestamp_us += 20000U;
  TEST_ASSERT_FALSE(mapper.map(after_gap).sample_peak);
}

void test_profile_switch_does_not_replay_a_latched_strike() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kPercussionV1));
  mapper.map(quiet(1000000U));
  auto hit = quiet(1020000U);
  strike(hit, 1U);
  TEST_ASSERT_TRUE(mapper.map(hit).sample_peak);
  mapper.set_config(profile_config(MappingProfile::kKineticPerformanceV1));
  hit.timestamp_us += 20000U;
  TEST_ASSERT_FALSE(mapper.map(hit).sample_peak);
  hit.timestamp_us = 1240000U;
  strike(hit, 2U);
  TEST_ASSERT_TRUE(mapper.map(hit).sample_peak);
}

void test_reversed_or_duplicate_timestamp_does_not_advance_mapping_state() {
  SyntheticAudioMapper first(profile_config(MappingProfile::kAmbientFlowV1));
  SyntheticAudioMapper reference(profile_config(MappingProfile::kAmbientFlowV1));
  for (std::uint64_t now = 20000U; now <= 1000000U; now += 20000U) {
    const auto frame = active(now);
    first.map(frame);
    reference.map(frame);
  }
  first.map(active(500000U));
  first.map(active(1000000U));
  const auto expected = wledimuudp::protocol::encode_audio_sync_v2(reference.map(active(1020000U)));
  const auto actual = wledimuudp::protocol::encode_audio_sync_v2(first.map(active(1020000U)));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected.data(), actual.data(), actual.size());
}

void test_release_is_smooth_and_converges_to_silence() {
  for (const auto profile :
       {MappingProfile::kAmbientFlowV1, MappingProfile::kKineticPerformanceV1}) {
    SyntheticAudioMapper mapper(profile_config(profile));
    auto previous = run_constant(mapper, active(0U), 100U);
    TEST_ASSERT_TRUE(previous.sample_raw > 50.0F);
    for (std::uint64_t now = 2020000U; now <= 32000000U; now += 20000U) {
      const auto frame = mapper.map(quiet(now));
      TEST_ASSERT_FALSE(frame.sample_peak);
      TEST_ASSERT_TRUE(frame.sample_raw <= previous.sample_raw + 0.00001F);
      TEST_ASSERT_TRUE(previous.sample_raw - frame.sample_raw < 15.0F);
      previous = frame;
    }
    assert_silent(previous);
  }
}

void test_rhythmic_percussion_follows_qualified_motion_and_stops_at_rest() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kPercussionV1));
  std::size_t peaks = 0U;
  for (std::uint64_t now = 20000U; now <= 3000000U; now += 20000U) {
    auto features = quiet(now);
    features.activity_envelope = 0.5F;
    features.jerk_g_per_s = 3.0F;
    features.oscillation_hz = 2.0F;
    features.oscillation_confidence = 0.90F;
    features.oscillation_phase = std::fmod(static_cast<float>(now) * 0.000002F, 1.0F);
    features.oscillation_cycle_sequence = static_cast<std::uint32_t>(now / 500000U);
    features.oscillation_cycle_timestamp_us = (now / 500000U) * 500000U;
    if (mapper.map(features).sample_peak) {
      ++peaks;
    }
  }
  TEST_ASSERT_TRUE(peaks >= 5U && peaks <= 6U);
  SyntheticAudioFrame frame{};
  for (std::uint64_t now = 3020000U; now <= 6000000U; now += 20000U) {
    auto stopped = quiet(now);
    // A plausible extrapolated phase/confidence tail cannot generate a new hit.
    stopped.oscillation_hz = 2.0F;
    stopped.oscillation_confidence = 0.90F;
    stopped.activity_envelope = 0.50F;
    stopped.oscillation_phase = std::fmod(static_cast<float>(now) * 0.000002F, 1.0F);
    stopped.oscillation_cycle_sequence = 6U;
    stopped.oscillation_cycle_timestamp_us = 3000000U;
    frame = mapper.map(stopped);
    TEST_ASSERT_FALSE(frame.sample_peak);
  }
  assert_silent(frame);
}

void test_orientation_observability_gates_sustain_and_never_creates_peaks() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kOrientationV1));
  auto pose = quiet(0U);
  set_pose(pose, 60.0F, 0.0F);
  const auto held = run_constant(mapper, pose, 200U);
  TEST_ASSERT_TRUE(held.sample_raw > 40.0F);
  pose.timestamp_us = 4000000U;
  pose.gravity_confidence = 0.0F;
  strike(pose, 1U);
  const auto uncertain = run_constant(mapper, pose, 600U);
  TEST_ASSERT_TRUE(uncertain.sample_raw < 0.001F);
  TEST_ASSERT_TRUE(uncertain.sample_smoothed < 0.001F);
  TEST_ASSERT_EQUAL_UINT32(0U, static_cast<std::uint32_t>(band_total(uncertain)));
  TEST_ASSERT_FALSE(uncertain.sample_peak);
}

void test_orientation_is_continuous_across_inverted_euler_seam() {
  SyntheticAudioMapper positive(profile_config(MappingProfile::kOrientationV1));
  SyntheticAudioMapper negative(profile_config(MappingProfile::kOrientationV1));
  auto left = quiet(0U);
  auto right = quiet(0U);
  set_pose(left, 179.9F, 0.0F);
  set_pose(right, -179.9F, 0.0F);
  const auto a = run_constant(positive, left, 600U);
  const auto b = run_constant(negative, right, 600U);
  TEST_ASSERT_TRUE(a.sample_raw > 70.0F);
  TEST_ASSERT_FLOAT_WITHIN(0.001F, a.sample_raw, b.sample_raw);
  TEST_ASSERT_FLOAT_WITHIN(30.0F, a.major_peak, b.major_peak);
  unsigned difference = 0U;
  for (std::size_t index = 0U; index < a.bands.size(); ++index) {
    difference += static_cast<unsigned>(
        std::abs(static_cast<int>(a.bands[index]) - static_cast<int>(b.bands[index])));
  }
  TEST_ASSERT_TRUE(difference <= 8U);
  TEST_ASSERT_FALSE(a.sample_peak);
  TEST_ASSERT_FALSE(b.sample_peak);
}

void test_zero_output_gain_mutes_spectrum_levels_and_one_shot_peak() {
  for (const auto profile : kProfiles) {
    auto config = profile_config(profile);
    config.output_gain = 0.0F;
    SyntheticAudioMapper mapper(config);
    mapper.map(active(1000000U));
    auto features = active(1020000U);
    strike(features, 1U);
    assert_silent(mapper.map(features));
  }
}

void test_sensitivity_response_and_spectral_motion_have_independent_effects() {
  auto low_config = profile_config(MappingProfile::kKineticPerformanceV1);
  low_config.sensitivity = 0.25F;
  auto high_config = low_config;
  high_config.sensitivity = 2.0F;
  SyntheticAudioMapper low(low_config);
  SyntheticAudioMapper high(high_config);
  const auto low_frame = run_constant(low, active(0U), 50U);
  const auto high_frame = run_constant(high, active(0U), 50U);
  TEST_ASSERT_TRUE(high_frame.sample_raw > low_frame.sample_raw * 2.0F);
  TEST_ASSERT_TRUE(high_frame.magnitude > low_frame.magnitude * 2.0F);

  auto slow_config = profile_config(MappingProfile::kAmbientFlowV1);
  slow_config.response = 0.25F;
  auto fast_config = slow_config;
  fast_config.response = 4.0F;
  SyntheticAudioMapper slow(slow_config);
  SyntheticAudioMapper fast(fast_config);
  TEST_ASSERT_TRUE(run_constant(fast, active(0U), 10U).sample_raw >
                   run_constant(slow, active(0U), 10U).sample_raw * 3.0F);

  auto fixed_config = profile_config(MappingProfile::kKineticPerformanceV1);
  fixed_config.spectral_motion = 0.0F;
  auto moving_config = fixed_config;
  moving_config.spectral_motion = 1.0F;
  SyntheticAudioMapper fixed(fixed_config);
  SyntheticAudioMapper moving(moving_config);
  float fixed_min = 20000.0F;
  float fixed_max = 0.0F;
  float moving_min = 20000.0F;
  float moving_max = 0.0F;
  for (std::uint64_t now = 20000U; now <= 8000000U; now += 20000U) {
    auto spin = quiet(now);
    spin.angular_speed_dps = 180.0F;
    spin.gyro_dps.z = 180.0F;
    spin.rotational_energy_dps2 = 32400.0F;
    spin.activity_envelope = 0.50F;
    const auto fixed_frame = fixed.map(spin);
    const auto moving_frame = moving.map(spin);
    if (now > 4000000U) {
      fixed_min = std::min(fixed_min, fixed_frame.major_peak);
      fixed_max = std::max(fixed_max, fixed_frame.major_peak);
      moving_min = std::min(moving_min, moving_frame.major_peak);
      moving_max = std::max(moving_max, moving_frame.major_peak);
    }
  }
  TEST_ASSERT_TRUE(fixed_max - fixed_min < 10.0F);
  TEST_ASSERT_TRUE(moving_max - moving_min > 800.0F);
}

void test_one_hertz_mapping_does_not_reset_legitimate_envelopes() {
  SyntheticAudioMapper mapper(profile_config(MappingProfile::kAmbientFlowV1));
  const auto first = mapper.map(active(1000000U));
  const auto settled = run_constant(mapper, active(1000000U), 8U, 1000000U);
  TEST_ASSERT_TRUE(settled.sample_raw > first.sample_raw * 5.0F);
  TEST_ASSERT_TRUE(settled.sample_raw > 120.0F);
}

void test_elapsed_time_envelopes_agree_at_25_and_50_hertz() {
  SyntheticAudioMapper slow(profile_config(MappingProfile::kAmbientFlowV1));
  SyntheticAudioMapper fast(profile_config(MappingProfile::kAmbientFlowV1));
  slow.map(quiet(0U));
  fast.map(quiet(0U));
  const auto at_25 = run_constant(slow, active(0U), 100U, 40000U);
  const auto at_50 = run_constant(fast, active(0U), 200U, 20000U);
  TEST_ASSERT_FLOAT_WITHIN(0.10F, at_25.sample_raw, at_50.sample_raw);
  TEST_ASSERT_FLOAT_WITHIN(0.50F, at_25.sample_smoothed, at_50.sample_smoothed);
  TEST_ASSERT_FLOAT_WITHIN(2.0F, at_25.magnitude, at_50.magnitude);
}

void test_all_profiles_are_repeatable_for_sensor_trace_replay_and_reset() {
  using wledimuudp::test_fixture::MotionTraceKind;
  constexpr std::array<MotionTraceKind, 9> kinds{
      MotionTraceKind::kStationaryLevel,
      MotionTraceKind::kStationaryTilted,
      MotionTraceKind::kSlowRoll,
      MotionTraceKind::kTranslationalSway,
      MotionTraceKind::kConstantSpin,
      MotionTraceKind::kTap,
      MotionTraceKind::kShake,
      MotionTraceKind::kMotionThenStill,
      MotionTraceKind::kMalformedInjection,
  };
  for (const auto profile : kProfiles) {
    for (const auto kind : kinds) {
      wledimuudp::motion::KineticMotionExtractor first_extractor;
      wledimuudp::motion::KineticMotionExtractor second_extractor;
      SyntheticAudioMapper first(profile_config(profile));
      SyntheticAudioMapper second(profile_config(profile));
      const auto samples = wledimuudp::test_fixture::make_motion_trace(kind);
      for (const auto &sample : samples) {
        const auto first_frame = first.map(first_extractor.process(sample));
        const auto second_frame = second.map(second_extractor.process(sample));
        assert_bounded(first_frame);
        const auto a = wledimuudp::protocol::encode_audio_sync_v2(first_frame);
        const auto b = wledimuudp::protocol::encode_audio_sync_v2(second_frame);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(a.data(), b.data(), a.size());
      }
      first.reset();
      first_extractor.reset();
      second.reset();
      second_extractor.reset();
      for (const auto &sample : samples) {
        const auto a =
            wledimuudp::protocol::encode_audio_sync_v2(first.map(first_extractor.process(sample)));
        const auto b = wledimuudp::protocol::encode_audio_sync_v2(
            second.map(second_extractor.process(sample)));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(a.data(), b.data(), a.size());
      }
    }
  }
}

void test_numeric_adversaries_are_bounded_or_fail_silent() {
  for (const auto profile : kProfiles) {
    SyntheticAudioMapper mapper(profile_config(profile));
    mapper.map(quiet(0U));
    auto huge = active(20000U);
    const float maximum = std::numeric_limits<float>::max();
    huge.linear_accel_magnitude_g = maximum;
    huge.angular_speed_dps = maximum;
    huge.jerk_g_per_s = maximum;
    huge.gyro_dps = {maximum, maximum, maximum};
    huge.rotational_energy_dps2 = maximum;
    huge.roll_deg = maximum;
    huge.pitch_deg = -maximum;
    huge.activity_envelope = maximum;
    huge.oscillation_phase = maximum;
    assert_bounded(mapper.map(huge));

    auto invalid = active(40000U);
    invalid.orientation.x = std::numeric_limits<float>::quiet_NaN();
    assert_silent(mapper.map(invalid));
    invalid = active(60000U);
    invalid.oscillation_hz = std::numeric_limits<float>::infinity();
    assert_silent(mapper.map(invalid));
  }
}

} // namespace

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_profile_catalog_and_config_sanitization);
  RUN_TEST(test_balanced_frame_contract_and_new_controls_do_not_retune_it);
  RUN_TEST(test_static_pose_only_excites_explicit_orientation_instrument);
  RUN_TEST(test_profiles_have_distinct_attack_and_spectral_shapes);
  RUN_TEST(test_percussion_retains_events_across_slower_consumer_cadence);
  RUN_TEST(test_invalid_snapshot_silences_and_resume_consumes_pending_events);
  RUN_TEST(test_persistent_gap_counter_is_visible_after_one_sample_flag_clears);
  RUN_TEST(test_profile_switch_does_not_replay_a_latched_strike);
  RUN_TEST(test_reversed_or_duplicate_timestamp_does_not_advance_mapping_state);
  RUN_TEST(test_release_is_smooth_and_converges_to_silence);
  RUN_TEST(test_rhythmic_percussion_follows_qualified_motion_and_stops_at_rest);
  RUN_TEST(test_orientation_observability_gates_sustain_and_never_creates_peaks);
  RUN_TEST(test_orientation_is_continuous_across_inverted_euler_seam);
  RUN_TEST(test_zero_output_gain_mutes_spectrum_levels_and_one_shot_peak);
  RUN_TEST(test_sensitivity_response_and_spectral_motion_have_independent_effects);
  RUN_TEST(test_one_hertz_mapping_does_not_reset_legitimate_envelopes);
  RUN_TEST(test_elapsed_time_envelopes_agree_at_25_and_50_hertz);
  RUN_TEST(test_all_profiles_are_repeatable_for_sensor_trace_replay_and_reset);
  RUN_TEST(test_numeric_adversaries_are_bounded_or_fail_silent);
  return UNITY_END();
}
