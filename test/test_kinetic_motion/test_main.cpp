#include <unity.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include <wledimuudp/kinetic_motion.hpp>

#include "../fixtures/kinetic_traces.hpp"
#include "../fixtures/motion_traces.hpp"

namespace {

using wledimuudp::motion::ImuSample;
using wledimuudp::motion::KineticMotionConfig;
using wledimuudp::motion::KineticMotionExtractor;
using wledimuudp::motion::MotionCalibration;
using wledimuudp::motion::MotionFeatures;
using wledimuudp::motion::MotionGesture;
using wledimuudp::motion::Vec3;
using wledimuudp::test_fixture::KineticTraceKind;
using wledimuudp::test_fixture::make_kinetic_trace;

std::array<float, 31> scalar_snapshot(const MotionFeatures &f) {
  return {f.gravity_g.x,
          f.gravity_g.y,
          f.gravity_g.z,
          f.gravity_magnitude_g,
          f.gravity_confidence,
          f.linear_accel_g.x,
          f.linear_accel_g.y,
          f.linear_accel_g.z,
          f.linear_accel_magnitude_g,
          f.jerk_g_per_s,
          f.gyro_dps.x,
          f.gyro_dps.y,
          f.gyro_dps.z,
          f.angular_speed_dps,
          f.orientation.x,
          f.orientation.y,
          f.orientation.z,
          f.motion_energy_instant,
          f.motion_energy_smoothed,
          f.stillness_confidence,
          f.roll_deg,
          f.pitch_deg,
          f.rotational_energy_dps2,
          f.angular_accel_dps2,
          f.impact_strength,
          f.oscillation_hz,
          f.oscillation_confidence,
          f.oscillation_phase,
          f.activity_envelope,
          f.stationary_duration_s,
          f.gesture_strength};
}

void assert_finite_bounded(const MotionFeatures &f) {
  for (const float value : scalar_snapshot(f)) {
    TEST_ASSERT_TRUE(std::isfinite(value));
  }
  for (const float bounded : {f.gravity_confidence, f.stillness_confidence, f.impact_strength,
                              f.oscillation_confidence, f.activity_envelope, f.gesture_strength}) {
    TEST_ASSERT_TRUE(bounded >= 0.0F && bounded <= 1.0F);
  }
  TEST_ASSERT_TRUE(f.oscillation_phase >= 0.0F && f.oscillation_phase < 1.0F);
  TEST_ASSERT_TRUE(f.rotational_energy_dps2 >= 0.0F);
  TEST_ASSERT_TRUE(f.angular_accel_dps2 >= 0.0F);
  TEST_ASSERT_TRUE(f.motion_energy_smoothed >= 0.0F);
  TEST_ASSERT_TRUE(std::fabs(f.roll_deg) <= 180.001F);
  TEST_ASSERT_TRUE(std::fabs(f.pitch_deg) <= 90.001F);
}

MotionFeatures run_trace(KineticMotionExtractor &extractor, const KineticTraceKind kind) {
  MotionFeatures out{};
  for (const auto &sample : make_kinetic_trace(kind)) {
    out = extractor.process(sample);
  }
  return out;
}

MotionFeatures feed_still(KineticMotionExtractor &extractor, std::uint64_t &timestamp,
                          const unsigned count, const Vec3 gyro = {}) {
  MotionFeatures out{};
  for (unsigned i = 0U; i < count; ++i) {
    timestamp += 5000U;
    out = extractor.process({timestamp, {0.0F, 0.0F, 1.0F}, gyro, true});
  }
  return out;
}

void test_all_analytic_fixture_outputs_are_finite_and_recover() {
  for (unsigned kind = 0U; kind < wledimuudp::test_fixture::kKineticTraceNames.size(); ++kind) {
    KineticMotionExtractor extractor;
    MotionFeatures last{};
    for (const auto &sample : make_kinetic_trace(static_cast<KineticTraceKind>(kind))) {
      last = extractor.process(sample);
      assert_finite_bounded(last);
    }
    TEST_ASSERT_TRUE(last.input_valid);
    TEST_ASSERT_TRUE(last.kinetic_valid);
    TEST_ASSERT_TRUE(last.still);
    TEST_ASSERT_FALSE(last.impact);
    TEST_ASSERT_TRUE(last.motion_energy_smoothed < 0.001F);
  }
}

void test_six_stationary_faces_have_orientation_without_motion() {
  const std::array<Vec3, 6> faces{{{1.0F, 0.0F, 0.0F},
                                   {-1.0F, 0.0F, 0.0F},
                                   {0.0F, 1.0F, 0.0F},
                                   {0.0F, -1.0F, 0.0F},
                                   {0.0F, 0.0F, 1.0F},
                                   {0.0F, 0.0F, -1.0F}}};
  for (const auto face : faces) {
    KineticMotionExtractor extractor;
    MotionFeatures last{};
    for (std::uint64_t i = 1U; i <= 800U; ++i) {
      last = extractor.process({i * 5000U, face, {}, true});
    }
    TEST_ASSERT_TRUE(last.still);
    TEST_ASSERT_FLOAT_WITHIN(0.00001F, face.x, last.orientation.x);
    TEST_ASSERT_FLOAT_WITHIN(0.00001F, face.y, last.orientation.y);
    TEST_ASSERT_FLOAT_WITHIN(0.00001F, face.z, last.orientation.z);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, last.motion_energy_smoothed);
    TEST_ASSERT_EQUAL_UINT32(0U, last.gesture_sequence);
    TEST_ASSERT_EQUAL_UINT32(0U, last.impact_sequence);
  }
}

void test_gyro_consistent_tilt_does_not_become_false_translation() {
  KineticMotionExtractor extractor;
  MotionFeatures out{};
  for (const auto &sample : make_kinetic_trace(KineticTraceKind::kTiltSweep)) {
    out = extractor.process(sample);
    TEST_ASSERT_TRUE(out.linear_accel_magnitude_g < 0.005F);
    TEST_ASSERT_FLOAT_WITHIN(0.004F, sample.accel_g.x, out.orientation.x);
    TEST_ASSERT_FLOAT_WITHIN(0.004F, sample.accel_g.z, out.orientation.z);
    TEST_ASSERT_FALSE(out.impact);
  }
  TEST_ASSERT_FLOAT_WITHIN(0.15F, 60.0F, out.pitch_deg);
  TEST_ASSERT_TRUE(out.still);
}

void test_full_roll_preserves_gravity_norm_and_passes_inversion() {
  KineticMotionExtractor extractor;
  bool passed_inverted = false;
  for (const auto &sample : make_kinetic_trace(KineticTraceKind::kFullRoll)) {
    const auto out = extractor.process(sample);
    TEST_ASSERT_FLOAT_WITHIN(0.00005F, 1.0F, wledimuudp::motion::magnitude(out.orientation));
    TEST_ASSERT_TRUE(out.linear_accel_magnitude_g < 0.005F);
    TEST_ASSERT_FLOAT_WITHIN(0.008F, sample.accel_g.y, out.orientation.y);
    TEST_ASSERT_FLOAT_WITHIN(0.008F, sample.accel_g.z, out.orientation.z);
    passed_inverted = passed_inverted || out.orientation.z < -0.99F;
    TEST_ASSERT_FALSE(out.impact);
  }
  TEST_ASSERT_TRUE(passed_inverted);
}

void test_rotational_proxy_tracks_squared_speed_at_multiple_sample_rates() {
  for (const std::uint64_t step : {2500U, 5000U, 10000U, 20000U}) {
    KineticMotionExtractor extractor;
    MotionFeatures out{};
    for (std::uint64_t time = step; time <= 3000000U; time += step) {
      out = extractor.process({time, {0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 180.0F}, true});
    }
    TEST_ASSERT_FLOAT_WITHIN(50.0F, 32265.14F, out.rotational_energy_dps2);
    TEST_ASSERT_FLOAT_WITHIN(0.0001F, 0.0F, out.linear_accel_magnitude_g);
    TEST_ASSERT_FALSE(out.still);
    TEST_ASSERT_EQUAL_UINT32(0U, out.impact_sequence);
    TEST_ASSERT_EQUAL_UINT32(1U, out.gesture_sequence);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(MotionGesture::kSpin), static_cast<int>(out.gesture));
  }
}

void test_sway_and_shake_have_distinct_qualified_cadence() {
  const std::array<KineticTraceKind, 2> kinds{KineticTraceKind::kSway, KineticTraceKind::kShake};
  const std::array<float, 2> frequency{1.25F, 5.0F};
  const std::array<MotionGesture, 2> gestures{MotionGesture::kSway, MotionGesture::kShake};
  for (std::size_t index = 0U; index < kinds.size(); ++index) {
    KineticMotionExtractor extractor;
    unsigned events = 0U;
    unsigned observations = 0U;
    for (const auto &sample : make_kinetic_trace(kinds[index])) {
      const auto out = extractor.process(sample);
      if (out.gesture_event) {
        ++events;
        TEST_ASSERT_EQUAL_INT(static_cast<int>(gestures[index]), static_cast<int>(out.gesture));
      }
      if (sample.timestamp_us >= 4000000U && sample.timestamp_us < 4500000U) {
        TEST_ASSERT_TRUE(out.oscillation_confidence > 0.50F);
        TEST_ASSERT_FLOAT_WITHIN(0.15F, frequency[index], out.oscillation_hz);
        ++observations;
      }
    }
    TEST_ASSERT_EQUAL_UINT32(1U, events);
    TEST_ASSERT_TRUE(observations > 50U);
  }
}

void test_single_tap_and_double_tap_sequences_are_distinct() {
  KineticMotionExtractor single;
  const auto one = run_trace(single, KineticTraceKind::kTap);
  TEST_ASSERT_EQUAL_UINT32(1U, one.impact_sequence);
  TEST_ASSERT_EQUAL_UINT32(1U, one.gesture_sequence);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(MotionGesture::kTap), static_cast<int>(one.gesture));

  KineticMotionExtractor twice;
  const auto two = run_trace(twice, KineticTraceKind::kDoubleTap);
  TEST_ASSERT_EQUAL_UINT32(2U, two.impact_sequence);
  TEST_ASSERT_EQUAL_UINT32(2U, two.gesture_sequence);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(MotionGesture::kDoubleTap), static_cast<int>(two.gesture));
  TEST_ASSERT_TRUE(two.gesture_timestamp_us > one.gesture_timestamp_us);
}

void test_refractory_blocks_bounce_without_blocking_later_hit() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 200U);
  timestamp += 5000U;
  const auto first = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  TEST_ASSERT_TRUE(first.impact);
  feed_still(extractor, timestamp, 10U);
  timestamp += 5000U;
  const auto bounce = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  TEST_ASSERT_EQUAL_UINT32(first.impact_sequence, bounce.impact_sequence);
  feed_still(extractor, timestamp, 40U);
  timestamp += 5000U;
  const auto later = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  TEST_ASSERT_EQUAL_UINT32(first.impact_sequence + 1U, later.impact_sequence);
}

void test_sustained_force_does_not_repeat_impact_events() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 200U);
  MotionFeatures out{};
  for (unsigned i = 0U; i < 400U; ++i) {
    timestamp += 5000U;
    out = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  }
  TEST_ASSERT_EQUAL_UINT32(1U, out.impact_sequence);
  TEST_ASSERT_FALSE(out.impact);
  TEST_ASSERT_FALSE(out.still);
}

void test_flick_is_an_event_without_fabricating_a_tap() {
  KineticMotionExtractor extractor;
  unsigned flicks = 0U;
  MotionFeatures out{};
  for (const auto &sample : make_kinetic_trace(KineticTraceKind::kFlick)) {
    out = extractor.process(sample);
    if (out.gesture_event && out.gesture == MotionGesture::kFlick) {
      ++flicks;
    }
  }
  TEST_ASSERT_EQUAL_UINT32(1U, flicks);
  TEST_ASSERT_EQUAL_UINT32(0U, out.impact_sequence);
  TEST_ASSERT_TRUE(out.still);
}

void test_event_metadata_survives_slower_consumer_cadence() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 200U);
  timestamp += 5000U;
  const auto event = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  TEST_ASSERT_TRUE(event.gesture_event);
  const auto later = feed_still(extractor, timestamp, 5U);
  TEST_ASSERT_FALSE(later.gesture_event);
  TEST_ASSERT_EQUAL_UINT32(event.gesture_sequence, later.gesture_sequence);
  TEST_ASSERT_EQUAL_UINT64(event.gesture_timestamp_us, later.gesture_timestamp_us);
  TEST_ASSERT_EQUAL_UINT32(event.impact_sequence, later.impact_sequence);
  TEST_ASSERT_EQUAL_UINT64(event.impact_timestamp_us, later.impact_timestamp_us);
  TEST_ASSERT_EQUAL_FLOAT(event.gesture_strength, later.gesture_strength);
}

void test_long_gap_reinitializes_without_derivative_or_event_replay() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 200U);
  timestamp += 5000U;
  const auto event = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  timestamp += 600000U;
  const auto resume = extractor.process({timestamp, {0.0F, 1.0F, 0.0F}, {}, true});
  TEST_ASSERT_TRUE(resume.timing_gap);
  TEST_ASSERT_EQUAL_UINT32(1U, resume.timing_gap_sequence);
  TEST_ASSERT_FALSE(resume.impact);
  TEST_ASSERT_FALSE(resume.gesture_event);
  TEST_ASSERT_EQUAL_UINT32(event.gesture_sequence, resume.gesture_sequence);
  TEST_ASSERT_EQUAL_UINT32(event.impact_sequence, resume.impact_sequence);
  TEST_ASSERT_EQUAL_UINT64(0U, resume.impact_timestamp_us);
  TEST_ASSERT_EQUAL_UINT64(0U, resume.gesture_timestamp_us);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, resume.jerk_g_per_s);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, resume.motion_energy_smoothed);
  timestamp += 5000U;
  const auto next = extractor.process({timestamp, {0.0F, 1.0F, 0.0F}, {}, true});
  TEST_ASSERT_FALSE(next.timing_gap);
  TEST_ASSERT_EQUAL_UINT32(1U, next.timing_gap_sequence);
  TEST_ASSERT_FALSE(next.impact);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, next.linear_accel_magnitude_g);
}

void test_nonfinite_out_of_range_and_flagged_samples_do_not_advance_state() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  const auto before = feed_still(extractor, timestamp, 200U);
  const std::array<float, 5> invalid{
      std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
      -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::max(), 1000.0F};
  for (const float value : invalid) {
    const auto rejected = extractor.process({timestamp + 5000U, {value, 0.0F, 1.0F}, {}, true});
    TEST_ASSERT_FALSE(rejected.input_valid);
    TEST_ASSERT_FALSE(rejected.kinetic_valid);
    TEST_ASSERT_FALSE(rejected.gesture_event);
    TEST_ASSERT_EQUAL_UINT64(before.timestamp_us, rejected.timestamp_us);
    TEST_ASSERT_EQUAL_FLOAT(before.motion_energy_smoothed, rejected.motion_energy_smoothed);
    assert_finite_bounded(rejected);
  }
  const auto gyro_bad =
      extractor.process({timestamp + 5000U, {0.0F, 0.0F, 1.0F}, {0.0F, 9000.0F, 0.0F}, true});
  TEST_ASSERT_FALSE(gyro_bad.input_valid);
  const auto flagged = extractor.process({timestamp + 5000U, {0.0F, 0.0F, 1.0F}, {}, false});
  TEST_ASSERT_FALSE(flagged.input_valid);
  const auto after = feed_still(extractor, timestamp, 1U);
  TEST_ASSERT_TRUE(after.input_valid);
  TEST_ASSERT_FALSE(after.timing_gap);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, after.motion_energy_smoothed);
}

void test_duplicate_reversed_and_too_fast_timestamps_are_rejected() {
  KineticMotionExtractor extractor;
  const auto first = extractor.process({10000U, {0.0F, 0.0F, 1.0F}, {}, true});
  for (const std::uint64_t time : {10000U, 9999U, 10001U, 10100U}) {
    const auto invalid = extractor.process({time, {1.0F, 0.0F, 1.0F}, {}, true});
    TEST_ASSERT_FALSE(invalid.input_valid);
    TEST_ASSERT_EQUAL_UINT64(first.timestamp_us, invalid.timestamp_us);
  }
  TEST_ASSERT_TRUE(extractor.process({15000U, {0.0F, 0.0F, 1.0F}, {}, true}).input_valid);
}

void test_large_timestamp_origin_has_no_deadline_overflow() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = std::numeric_limits<std::uint64_t>::max() - 5000000U;
  feed_still(extractor, timestamp, 300U);
  timestamp += 5000U;
  const auto event = extractor.process({timestamp, {1.3F, 0.0F, 1.0F}, {}, true});
  TEST_ASSERT_TRUE(event.impact);
  const auto quiet = feed_still(extractor, timestamp, 200U);
  TEST_ASSERT_FALSE(quiet.impact);
  TEST_ASSERT_TRUE(quiet.still);
  TEST_ASSERT_EQUAL_UINT32(1U, quiet.impact_sequence);
}

void test_adaptive_bias_reduces_small_drift_only_after_quiet_dwell() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 300U, {0.0F, 0.0F, 0.20F});
  TEST_ASSERT_EQUAL_FLOAT(0.0F, extractor.calibration().gyro_bias_dps.z);
  const auto final = feed_still(extractor, timestamp, 24000U, {0.0F, 0.0F, 0.20F});
  TEST_ASSERT_TRUE(final.adaptive_calibration_active);
  TEST_ASSERT_TRUE(final.still);
  TEST_ASSERT_TRUE(extractor.calibration().gyro_bias_dps.z > 0.18F);
  TEST_ASSERT_TRUE(extractor.calibration().gyro_bias_dps.z <= 0.2001F);
  TEST_ASSERT_TRUE(std::fabs(final.gyro_dps.z) < 0.02F);
}

void test_adaptive_bias_does_not_absorb_sustained_slow_spin() {
  KineticMotionExtractor extractor;
  std::uint64_t timestamp = 0U;
  feed_still(extractor, timestamp, 1000U);
  const auto final = feed_still(extractor, timestamp, 12000U, {0.0F, 0.0F, 1.0F});
  TEST_ASSERT_FALSE(final.adaptive_calibration_active);
  TEST_ASSERT_FALSE(final.still);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, extractor.calibration().gyro_bias_dps.z);
  TEST_ASSERT_TRUE(final.angular_speed_dps > 0.60F);
}

void test_adaptive_bias_is_bounded_and_can_be_disabled() {
  KineticMotionConfig limited{};
  limited.adaptive_bias_max_deviation_dps = 0.05F;
  KineticMotionExtractor capped(limited);
  std::uint64_t timestamp = 0U;
  feed_still(capped, timestamp, 24000U, {0.0F, 0.0F, 0.25F});
  TEST_ASSERT_FLOAT_WITHIN(0.0001F, 0.05F, capped.calibration().gyro_bias_dps.z);

  KineticMotionConfig disabled{};
  disabled.adaptive_calibration = false;
  KineticMotionExtractor fixed(disabled);
  timestamp = 0U;
  const auto final = feed_still(fixed, timestamp, 12000U, {0.0F, 0.0F, 0.25F});
  TEST_ASSERT_EQUAL_FLOAT(0.0F, fixed.calibration().gyro_bias_dps.z);
  TEST_ASSERT_FALSE(final.adaptive_calibration_active);
}

void test_freefall_lowers_confidence_without_claiming_impact_or_stillness() {
  KineticMotionExtractor extractor;
  unsigned falling_samples = 0U;
  MotionFeatures out{};
  for (const auto &sample : make_kinetic_trace(KineticTraceKind::kFreefall)) {
    out = extractor.process(sample);
    if (wledimuudp::motion::magnitude(sample.accel_g) < 0.1F) {
      ++falling_samples;
      TEST_ASSERT_EQUAL_FLOAT(0.0F, out.gravity_confidence);
      TEST_ASSERT_FALSE(out.still);
      TEST_ASSERT_FALSE(out.impact);
    }
  }
  TEST_ASSERT_TRUE(falling_samples > 50U);
  TEST_ASSERT_EQUAL_UINT32(0U, out.impact_sequence);
  TEST_ASSERT_TRUE(out.still);
}

void test_invalid_configuration_is_sanitized_before_processing() {
  KineticMotionConfig c{};
  c.minimum_dt_s = -1.0F;
  c.maximum_contiguous_dt_s = std::numeric_limits<float>::quiet_NaN();
  c.gravity_correction_time_constant_s = 0.0F;
  c.gravity_confidence_tolerance_g = -2.0F;
  c.impact_latch_s = 10.0F;
  c.impact_refractory_s = std::numeric_limits<float>::quiet_NaN();
  c.double_tap_max_interval_s = -1.0F;
  c.adaptive_bias_max_deviation_dps = std::numeric_limits<float>::infinity();
  MotionCalibration calibration{};
  calibration.gravity_reference_g = std::numeric_limits<float>::infinity();
  calibration.gyro_noise_floor_dps = -1.0F;
  calibration.gyro_bias_dps.x = std::numeric_limits<float>::quiet_NaN();
  KineticMotionExtractor extractor(c, calibration);
  TEST_ASSERT_TRUE(extractor.config().impact_refractory_s >= extractor.config().impact_latch_s);
  TEST_ASSERT_TRUE(extractor.config().double_tap_max_interval_s >
                   extractor.config().impact_refractory_s);
  const auto final = run_trace(extractor, KineticTraceKind::kStill);
  assert_finite_bounded(final);
  TEST_ASSERT_TRUE(final.still);
}

void test_replay_is_exactly_repeatable_including_adaptive_state() {
  for (const auto kind : {KineticTraceKind::kShake, KineticTraceKind::kDoubleTap,
                          KineticTraceKind::kBiasDrift, KineticTraceKind::kSampleGap}) {
    KineticMotionExtractor first;
    KineticMotionExtractor second;
    for (const auto &sample : make_kinetic_trace(kind)) {
      const auto a = first.process(sample);
      const auto b = second.process(sample);
      const auto va = scalar_snapshot(a);
      const auto vb = scalar_snapshot(b);
      for (std::size_t i = 0U; i < va.size(); ++i) {
        TEST_ASSERT_EQUAL_FLOAT(va[i], vb[i]);
      }
      TEST_ASSERT_EQUAL_UINT32(a.gesture_sequence, b.gesture_sequence);
      TEST_ASSERT_EQUAL_UINT32(a.impact_sequence, b.impact_sequence);
      TEST_ASSERT_EQUAL_UINT32(a.timing_gap_sequence, b.timing_gap_sequence);
      TEST_ASSERT_EQUAL_UINT32(a.oscillation_cycle_sequence, b.oscillation_cycle_sequence);
      TEST_ASSERT_EQUAL_UINT64(a.oscillation_cycle_timestamp_us, b.oscillation_cycle_timestamp_us);
      TEST_ASSERT_EQUAL_UINT64(a.gesture_timestamp_us, b.gesture_timestamp_us);
      TEST_ASSERT_EQUAL(a.gesture_event, b.gesture_event);
      TEST_ASSERT_EQUAL(a.adaptive_calibration_active, b.adaptive_calibration_active);
    }
  }
}

void test_bounded_adversarial_inputs_and_gaps_cannot_poison_state() {
  KineticMotionExtractor extractor;
  std::uint32_t seed = 0x31415926U;
  const auto noise = [&seed]() {
    seed = seed * 1664525U + 1013904223U;
    return static_cast<float>((seed >> 8U) & 65535U) / 32767.5F - 1.0F;
  };
  std::uint64_t timestamp = 0U;
  for (unsigned i = 0U; i < 16000U; ++i) {
    timestamp += i % 2000U == 0U ? 500000U : (i % 2U == 0U ? 4000U : 6000U);
    ImuSample sample{timestamp,
                     {3.0F * noise(), 3.0F * noise(), 1.0F + 3.0F * noise()},
                     {500.0F * noise(), 500.0F * noise(), 500.0F * noise()},
                     i % 997U != 0U};
    assert_finite_bounded(extractor.process(sample));
  }
  timestamp += 500000U;
  extractor.process({timestamp, {0.0F, 0.0F, 1.0F}, {}, true});
  const auto recovered = feed_still(extractor, timestamp, 1000U);
  TEST_ASSERT_TRUE(recovered.still);
  TEST_ASSERT_TRUE(recovered.motion_energy_smoothed < 0.001F);
}

void test_observed_cycles_do_not_continue_after_motion_stops() {
  KineticMotionExtractor extractor;
  std::uint32_t cycles_at_stop = 0U;
  std::uint64_t cycle_time_at_stop = 0U;
  MotionFeatures out{};
  for (const auto &sample : make_kinetic_trace(KineticTraceKind::kSway)) {
    out = extractor.process(sample);
    if (sample.timestamp_us < 6010000U) {
      cycles_at_stop = out.oscillation_cycle_sequence;
      cycle_time_at_stop = out.oscillation_cycle_timestamp_us;
    } else {
      TEST_ASSERT_EQUAL_UINT32(cycles_at_stop, out.oscillation_cycle_sequence);
      TEST_ASSERT_EQUAL_UINT64(cycle_time_at_stop, out.oscillation_cycle_timestamp_us);
    }
  }
  TEST_ASSERT_TRUE(cycles_at_stop >= 3U && cycles_at_stop <= 5U);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, out.oscillation_hz);
  TEST_ASSERT_EQUAL_FLOAT(0.0F, out.oscillation_confidence);
}

void test_timing_jitter_preserves_analytic_rotation_without_false_impacts() {
  constexpr float rate = 120.0F;
  constexpr float radians = 3.14159265358979323846F / 180.0F;
  KineticMotionExtractor extractor;
  std::uint64_t elapsed_us = 0U;
  for (unsigned i = 0U; i < 3000U; ++i) {
    const float angle = static_cast<float>(elapsed_us) * 1.0e-6F * rate * radians;
    const ImuSample sample{
        elapsed_us + 1000U, {0.0F, std::sin(angle), std::cos(angle)}, {rate, 0.0F, 0.0F}, true};
    const auto out = extractor.process(sample);
    TEST_ASSERT_TRUE(out.input_valid);
    TEST_ASSERT_TRUE(out.linear_accel_magnitude_g < 0.005F);
    TEST_ASSERT_FALSE(out.impact);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, sample.accel_g.y, out.orientation.y);
    TEST_ASSERT_FLOAT_WITHIN(0.001F, sample.accel_g.z, out.orientation.z);
    elapsed_us += i % 2U == 0U ? 4000U : 6000U;
  }
}

void test_periodic_disturbance_prevents_adaptive_stationary_qualification() {
  KineticMotionExtractor extractor;
  MotionFeatures out{};
  for (std::uint64_t i = 1U; i <= 6000U; ++i) {
    const float acceleration = i % 300U == 100U ? 0.10F : 0.0F;
    out = extractor.process({i * 5000U, {acceleration, 0.0F, 1.0F}, {0.0F, 0.0F, 0.20F}, true});
    TEST_ASSERT_FALSE(out.adaptive_calibration_active);
  }
  TEST_ASSERT_EQUAL_FLOAT(0.0F, extractor.calibration().gyro_bias_dps.z);
}

void test_legacy_extractor_keeps_kinetic_extensions_disabled() {
  wledimuudp::motion::MotionFeatureExtractor legacy;
  for (const auto &sample : wledimuudp::test_fixture::make_motion_trace(
           wledimuudp::test_fixture::MotionTraceKind::kShake)) {
    const auto out = legacy.process(sample);
    TEST_ASSERT_FALSE(out.kinetic_valid);
    TEST_ASSERT_EQUAL_UINT32(0U, out.gesture_sequence);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, out.oscillation_hz);
    TEST_ASSERT_EQUAL_FLOAT(0.0F, out.rotational_energy_dps2);
  }
}

} // namespace

void setUp() {}
void tearDown() {}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_all_analytic_fixture_outputs_are_finite_and_recover);
  RUN_TEST(test_six_stationary_faces_have_orientation_without_motion);
  RUN_TEST(test_gyro_consistent_tilt_does_not_become_false_translation);
  RUN_TEST(test_full_roll_preserves_gravity_norm_and_passes_inversion);
  RUN_TEST(test_rotational_proxy_tracks_squared_speed_at_multiple_sample_rates);
  RUN_TEST(test_sway_and_shake_have_distinct_qualified_cadence);
  RUN_TEST(test_single_tap_and_double_tap_sequences_are_distinct);
  RUN_TEST(test_refractory_blocks_bounce_without_blocking_later_hit);
  RUN_TEST(test_sustained_force_does_not_repeat_impact_events);
  RUN_TEST(test_flick_is_an_event_without_fabricating_a_tap);
  RUN_TEST(test_event_metadata_survives_slower_consumer_cadence);
  RUN_TEST(test_long_gap_reinitializes_without_derivative_or_event_replay);
  RUN_TEST(test_nonfinite_out_of_range_and_flagged_samples_do_not_advance_state);
  RUN_TEST(test_duplicate_reversed_and_too_fast_timestamps_are_rejected);
  RUN_TEST(test_large_timestamp_origin_has_no_deadline_overflow);
  RUN_TEST(test_adaptive_bias_reduces_small_drift_only_after_quiet_dwell);
  RUN_TEST(test_adaptive_bias_does_not_absorb_sustained_slow_spin);
  RUN_TEST(test_adaptive_bias_is_bounded_and_can_be_disabled);
  RUN_TEST(test_freefall_lowers_confidence_without_claiming_impact_or_stillness);
  RUN_TEST(test_invalid_configuration_is_sanitized_before_processing);
  RUN_TEST(test_replay_is_exactly_repeatable_including_adaptive_state);
  RUN_TEST(test_bounded_adversarial_inputs_and_gaps_cannot_poison_state);
  RUN_TEST(test_observed_cycles_do_not_continue_after_motion_stops);
  RUN_TEST(test_timing_jitter_preserves_analytic_rotation_without_false_impacts);
  RUN_TEST(test_periodic_disturbance_prevents_adaptive_stationary_qualification);
  RUN_TEST(test_legacy_extractor_keeps_kinetic_extensions_disabled);
  return UNITY_END();
}
