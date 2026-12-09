#pragma once

#include <array>
#include <cstdint>

#include <wledimuudp/motion_features.hpp>

namespace wledimuudp::motion {

inline constexpr char kKineticMotionVersion[] = "KineticMotion-v1";

// All units are explicit; these are deterministic defaults, not physical-QMI8658
// tuning claims. Configuration is sanitized before it enters the real-time path.
struct KineticMotionConfig {
  float input_accel_limit_g{32.0F};
  float input_gyro_limit_dps{4096.0F};
  float minimum_dt_s{0.00025F};
  float maximum_contiguous_dt_s{0.10F};
  float gravity_correction_time_constant_s{1.2F};
  float gravity_confidence_tolerance_g{0.25F};
  float gravity_correction_residual_limit_g{0.35F};
  float energy_smoothing_time_constant_s{0.18F};
  float stillness_hold_s{0.50F};
  float stillness_accel_threshold_g{0.025F};
  float stillness_gyro_threshold_dps{0.60F};
  float impact_accel_threshold_g{0.65F};
  float impact_jerk_threshold_g_per_s{8.0F};
  float impact_latch_s{0.08F};
  float impact_refractory_s{0.14F};
  float double_tap_max_interval_s{0.45F};
  float adaptive_stationary_hold_s{2.0F};
  float adaptive_bias_time_constant_s{30.0F};
  float adaptive_bias_max_deviation_dps{0.75F};
  float adaptive_bias_max_rate_dps_per_s{0.02F};
  bool adaptive_calibration{true};
};

// Gyro-predicted gravity with guarded accelerometer correction. This estimates
// tilt and temporal gestures, never absolute heading, displacement or acoustic
// energy. There is no allocation, wall clock, RNG, packet or network dependency.
class KineticMotionExtractor {
public:
  explicit KineticMotionExtractor(KineticMotionConfig config = {},
                                  MotionCalibration calibration = {});

  void reset();
  void set_calibration(const MotionCalibration &calibration);
  const MotionCalibration &calibration() const;
  const KineticMotionConfig &config() const;
  MotionFeatures process(const ImuSample &sample);

private:
  void reset_temporal();
  MotionFeatures initialize(const ImuSample &sample, bool timing_gap);
  void update_oscillation(MotionFeatures &out, float dt_s);
  void update_gestures(MotionFeatures &out, float dt_s, bool new_impact);
  void emit_gesture(MotionFeatures &out, MotionGesture gesture, float strength);

  KineticMotionConfig config_{};
  MotionCalibration calibration_{};
  Vec3 original_gyro_bias_{};
  MotionFeatures last_{};
  Vec3 gravity_unit_{0.0F, 0.0F, 1.0F};
  Vec3 previous_linear_{};
  Vec3 previous_gyro_{};
  std::array<float, 6> oscillation_channels_{};
  std::array<float, 6> oscillation_peaks_{};
  std::size_t oscillation_axis_{0U};
  int oscillation_sign_{0};
  std::uint64_t last_crossing_us_{0U};
  float oscillation_half_period_s_{0.0F};
  float quiet_elapsed_s_{0.0F};
  float adaptive_quiet_s_{0.0F};
  float spin_elapsed_s_{0.0F};
  float shake_elapsed_s_{0.0F};
  float sway_elapsed_s_{0.0F};
  bool spin_active_{false};
  bool shake_active_{false};
  bool sway_active_{false};
  std::uint64_t last_flick_us_{0U};
  std::uint64_t previous_tap_us_{0U};
  bool initialized_{false};
};

} // namespace wledimuudp::motion
