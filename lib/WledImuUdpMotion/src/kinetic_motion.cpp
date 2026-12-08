#include <wledimuudp/kinetic_motion.hpp>

#include <algorithm>
#include <cmath>

namespace wledimuudp::motion {
namespace {

constexpr float kPi = 3.14159265358979323846F;
constexpr float kDegToRad = kPi / 180.0F;
constexpr float kRadToDeg = 180.0F / kPi;
constexpr float kMicrosToSeconds = 1.0e-6F;

Vec3 add(const Vec3 &a, const Vec3 &b) {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 subtract(const Vec3 &a, const Vec3 &b) {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 scale(const Vec3 &v, const float s) {
  return {v.x * s, v.y * s, v.z * s};
}

float dot(const Vec3 &a, const Vec3 &b) {
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 cross(const Vec3 &a, const Vec3 &b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

float unit(const float value) {
  return std::clamp(value, 0.0F, 1.0F);
}

float bounded(const float value, const float low, const float high, const float fallback) {
  return std::clamp(std::isfinite(value) ? value : fallback, low, high);
}

float smoothing(const float dt_s, const float tau_s) {
  return -std::expm1(-dt_s / tau_s);
}

float deadband(const float value, const float floor) {
  return std::max(0.0F, value - floor);
}

Vec3 normalize(const Vec3 &v, const Vec3 &fallback = {0.0F, 0.0F, 1.0F}) {
  const float length = magnitude(v);
  return length > 1.0e-6F ? scale(v, 1.0F / length) : fallback;
}

bool bounded_vec(const Vec3 &value, const float limit) {
  return std::fabs(value.x) <= limit && std::fabs(value.y) <= limit && std::fabs(value.z) <= limit;
}

// A world-fixed gravity vector rotates oppositely to the sensor's body axes.
// Rodrigues avoids integration-norm drift and remains stable across full rolls.
Vec3 predict_gravity(const Vec3 &gravity, const Vec3 &gyro_dps, const float dt_s) {
  const float speed = magnitude(gyro_dps);
  if (speed < 1.0e-6F) {
    return gravity;
  }
  const Vec3 axis = scale(gyro_dps, 1.0F / speed);
  const float angle = -speed * kDegToRad * dt_s;
  const float cosine = std::cos(angle);
  const float sine = std::sin(angle);
  return normalize(add(add(scale(gravity, cosine), scale(cross(axis, gravity), sine)),
                       scale(axis, dot(axis, gravity) * (1.0F - cosine))),
                   gravity);
}

KineticMotionConfig sanitized_config(KineticMotionConfig c) {
  const KineticMotionConfig d{};
  c.input_accel_limit_g = bounded(c.input_accel_limit_g, 2.0F, 64.0F, d.input_accel_limit_g);
  c.input_gyro_limit_dps = bounded(c.input_gyro_limit_dps, 250.0F, 8000.0F, d.input_gyro_limit_dps);
  c.minimum_dt_s = bounded(c.minimum_dt_s, 0.0001F, 0.02F, d.minimum_dt_s);
  c.maximum_contiguous_dt_s =
      bounded(c.maximum_contiguous_dt_s, 0.04F, 0.25F, d.maximum_contiguous_dt_s);
  c.gravity_correction_time_constant_s = bounded(c.gravity_correction_time_constant_s, 0.10F, 10.0F,
                                                 d.gravity_correction_time_constant_s);
  c.gravity_confidence_tolerance_g =
      bounded(c.gravity_confidence_tolerance_g, 0.05F, 0.50F, d.gravity_confidence_tolerance_g);
  c.gravity_correction_residual_limit_g = bounded(c.gravity_correction_residual_limit_g, 0.10F,
                                                  0.75F, d.gravity_correction_residual_limit_g);
  c.energy_smoothing_time_constant_s =
      bounded(c.energy_smoothing_time_constant_s, 0.01F, 3.0F, d.energy_smoothing_time_constant_s);
  c.stillness_hold_s = bounded(c.stillness_hold_s, 0.10F, 5.0F, d.stillness_hold_s);
  c.stillness_accel_threshold_g =
      bounded(c.stillness_accel_threshold_g, 0.005F, 0.10F, d.stillness_accel_threshold_g);
  c.stillness_gyro_threshold_dps =
      bounded(c.stillness_gyro_threshold_dps, 0.10F, 2.0F, d.stillness_gyro_threshold_dps);
  c.impact_accel_threshold_g =
      bounded(c.impact_accel_threshold_g, 0.20F, 4.0F, d.impact_accel_threshold_g);
  c.impact_jerk_threshold_g_per_s =
      bounded(c.impact_jerk_threshold_g_per_s, 2.0F, 100.0F, d.impact_jerk_threshold_g_per_s);
  c.impact_latch_s = bounded(c.impact_latch_s, 0.02F, 0.20F, d.impact_latch_s);
  c.impact_refractory_s =
      bounded(c.impact_refractory_s, c.impact_latch_s, 0.50F, d.impact_refractory_s);
  c.double_tap_max_interval_s = bounded(c.double_tap_max_interval_s, c.impact_refractory_s + 0.05F,
                                        1.0F, d.double_tap_max_interval_s);
  c.adaptive_stationary_hold_s =
      bounded(c.adaptive_stationary_hold_s, 0.5F, 30.0F, d.adaptive_stationary_hold_s);
  c.adaptive_bias_time_constant_s =
      bounded(c.adaptive_bias_time_constant_s, 1.0F, 300.0F, d.adaptive_bias_time_constant_s);
  c.adaptive_bias_max_deviation_dps =
      bounded(c.adaptive_bias_max_deviation_dps, 0.0F, 2.0F, d.adaptive_bias_max_deviation_dps);
  c.adaptive_bias_max_rate_dps_per_s =
      bounded(c.adaptive_bias_max_rate_dps_per_s, 0.0F, 0.10F, d.adaptive_bias_max_rate_dps_per_s);
  return c;
}

MotionCalibration sanitized_calibration(MotionCalibration c) {
  const MotionCalibration d{};
  c.gravity_reference_g = bounded(c.gravity_reference_g, 0.75F, 1.25F, d.gravity_reference_g);
  c.accel_noise_floor_g = bounded(c.accel_noise_floor_g, 0.0005F, 0.05F, d.accel_noise_floor_g);
  c.gyro_noise_floor_dps = bounded(c.gyro_noise_floor_dps, 0.01F, 2.0F, d.gyro_noise_floor_dps);
  c.gyro_bias_dps.x = bounded(c.gyro_bias_dps.x, -100.0F, 100.0F, 0.0F);
  c.gyro_bias_dps.y = bounded(c.gyro_bias_dps.y, -100.0F, 100.0F, 0.0F);
  c.gyro_bias_dps.z = bounded(c.gyro_bias_dps.z, -100.0F, 100.0F, 0.0F);
  return c;
}

std::uint32_t next_sequence(const std::uint32_t previous) {
  const std::uint32_t next = previous + 1U;
  return next == 0U ? 1U : next;
}

float elapsed(const std::uint64_t now, const std::uint64_t then) {
  return static_cast<float>(now - then) * kMicrosToSeconds;
}

void fill_orientation(MotionFeatures &out, const Vec3 &gravity_unit,
                      const float gravity_reference) {
  out.orientation = gravity_unit;
  out.gravity_g = scale(gravity_unit, gravity_reference);
  out.gravity_magnitude_g = gravity_reference;
  out.roll_deg = std::atan2(gravity_unit.y, gravity_unit.z) * kRadToDeg;
  out.pitch_deg = std::atan2(-gravity_unit.x, std::sqrt(gravity_unit.y * gravity_unit.y +
                                                        gravity_unit.z * gravity_unit.z)) *
                  kRadToDeg;
}

} // namespace

const char *motion_gesture_name(const MotionGesture gesture) {
  switch (gesture) {
  case MotionGesture::kNone:
    return "none";
  case MotionGesture::kTap:
    return "tap";
  case MotionGesture::kDoubleTap:
    return "double-tap";
  case MotionGesture::kFlick:
    return "flick";
  case MotionGesture::kSpin:
    return "spin";
  case MotionGesture::kShake:
    return "shake";
  case MotionGesture::kSway:
    return "sway";
  }
  return "none";
}

KineticMotionExtractor::KineticMotionExtractor(KineticMotionConfig config,
                                               MotionCalibration calibration)
    : config_(sanitized_config(config)), calibration_(sanitized_calibration(calibration)),
      original_gyro_bias_(calibration_.gyro_bias_dps) {
  reset();
}

void KineticMotionExtractor::reset_temporal() {
  previous_linear_ = {};
  previous_gyro_ = {};
  oscillation_channels_.fill(0.0F);
  oscillation_peaks_.fill(0.0F);
  oscillation_axis_ = 0U;
  oscillation_sign_ = 0;
  last_crossing_us_ = 0U;
  oscillation_half_period_s_ = 0.0F;
  quiet_elapsed_s_ = 0.0F;
  adaptive_quiet_s_ = 0.0F;
  spin_elapsed_s_ = 0.0F;
  shake_elapsed_s_ = 0.0F;
  sway_elapsed_s_ = 0.0F;
  spin_active_ = false;
  shake_active_ = false;
  sway_active_ = false;
  last_flick_us_ = 0U;
  previous_tap_us_ = 0U;
}

void KineticMotionExtractor::reset() {
  last_ = {};
  gravity_unit_ = {0.0F, 0.0F, 1.0F};
  initialized_ = false;
  reset_temporal();
}

void KineticMotionExtractor::set_calibration(const MotionCalibration &calibration) {
  calibration_ = sanitized_calibration(calibration);
  original_gyro_bias_ = calibration_.gyro_bias_dps;
  reset();
}

const MotionCalibration &KineticMotionExtractor::calibration() const {
  return calibration_;
}

const KineticMotionConfig &KineticMotionExtractor::config() const {
  return config_;
}

MotionFeatures KineticMotionExtractor::initialize(const ImuSample &sample, const bool timing_gap) {
  const std::uint32_t gesture_sequence = last_.gesture_sequence;
  const std::uint32_t impact_sequence = last_.impact_sequence;
  const std::uint32_t oscillation_cycle_sequence = last_.oscillation_cycle_sequence;
  const std::uint32_t timing_gap_sequence =
      timing_gap ? next_sequence(last_.timing_gap_sequence) : last_.timing_gap_sequence;
  reset_temporal();
  const float accel_magnitude = magnitude(sample.accel_g);
  gravity_unit_ = normalize(sample.accel_g);
  previous_gyro_ = subtract(sample.gyro_dps, calibration_.gyro_bias_dps);
  MotionFeatures out{};
  out.timestamp_us = sample.timestamp_us;
  out.input_valid = true;
  out.kinetic_valid = true;
  out.timing_gap = timing_gap;
  out.timing_gap_sequence = timing_gap_sequence;
  out.gyro_dps = previous_gyro_;
  out.angular_speed_dps =
      deadband(magnitude(previous_gyro_), 2.5F * calibration_.gyro_noise_floor_dps);
  out.gravity_confidence =
      unit(1.0F - std::fabs(accel_magnitude - calibration_.gravity_reference_g) /
                      config_.gravity_confidence_tolerance_g);
  fill_orientation(out, gravity_unit_, calibration_.gravity_reference_g);
  out.gesture_sequence = gesture_sequence;
  out.impact_sequence = impact_sequence;
  out.oscillation_cycle_sequence = oscillation_cycle_sequence;
  last_ = out;
  initialized_ = true;
  return out;
}

void KineticMotionExtractor::update_oscillation(MotionFeatures &out, const float dt_s) {
  const std::array<float, 6> channels{out.linear_accel_g.x,    out.linear_accel_g.y,
                                      out.linear_accel_g.z,    out.gyro_dps.x / 180.0F,
                                      out.gyro_dps.y / 180.0F, out.gyro_dps.z / 180.0F};
  const float alpha = smoothing(dt_s, 0.035F);
  const float peak_decay = std::exp(-dt_s / 0.70F);
  for (std::size_t i = 0; i < channels.size(); ++i) {
    oscillation_channels_[i] += alpha * (channels[i] - oscillation_channels_[i]);
    oscillation_peaks_[i] =
        std::max(std::fabs(oscillation_channels_[i]), oscillation_peaks_[i] * peak_decay);
  }
  std::size_t largest = oscillation_axis_;
  for (std::size_t i = 0; i < channels.size(); ++i) {
    if (oscillation_peaks_[i] > oscillation_peaks_[largest]) {
      largest = i;
    }
  }
  if (largest != oscillation_axis_ &&
      oscillation_peaks_[largest] > oscillation_peaks_[oscillation_axis_] * 1.6F + 0.025F) {
    oscillation_axis_ = largest;
    oscillation_sign_ = 0;
    last_crossing_us_ = 0U;
    oscillation_half_period_s_ = 0.0F;
    out.oscillation_confidence = 0.0F;
  }

  out.oscillation_confidence *= std::exp(-dt_s / 2.0F);
  const float value = oscillation_channels_[oscillation_axis_];
  const float threshold = std::max(0.025F, oscillation_peaks_[oscillation_axis_] * 0.15F);
  const int sign = value > threshold ? 1 : (value < -threshold ? -1 : oscillation_sign_);
  if (sign != 0 && sign != oscillation_sign_) {
    if (last_crossing_us_ != 0U) {
      const float half_period = elapsed(out.timestamp_us, last_crossing_us_);
      if (half_period >= 0.04F && half_period <= 2.0F) {
        const bool consistent = oscillation_half_period_s_ == 0.0F ||
                                (half_period >= 0.65F * oscillation_half_period_s_ &&
                                 half_period <= 1.5F * oscillation_half_period_s_);
        if (consistent) {
          oscillation_half_period_s_ = oscillation_half_period_s_ == 0.0F
                                           ? half_period
                                           : 0.7F * oscillation_half_period_s_ + 0.3F * half_period;
          out.oscillation_confidence = unit(out.oscillation_confidence + 0.30F);
        } else {
          oscillation_half_period_s_ = half_period;
          out.oscillation_confidence *= 0.35F;
        }
      } else {
        oscillation_half_period_s_ = 0.0F;
        out.oscillation_confidence = 0.0F;
      }
    }
    if (sign > 0 && oscillation_sign_ < 0 && oscillation_half_period_s_ > 0.0F &&
        out.oscillation_confidence >= 0.45F) {
      out.oscillation_cycle_sequence = next_sequence(out.oscillation_cycle_sequence);
      out.oscillation_cycle_timestamp_us = out.timestamp_us;
    }
    last_crossing_us_ = out.timestamp_us;
    oscillation_sign_ = sign;
  }

  if (last_crossing_us_ == 0U || elapsed(out.timestamp_us, last_crossing_us_) > 2.1F ||
      oscillation_peaks_[oscillation_axis_] < 0.025F || out.still) {
    out.oscillation_confidence = 0.0F;
    out.oscillation_hz = 0.0F;
    out.oscillation_phase = 0.0F;
    if (out.still) {
      last_crossing_us_ = 0U;
      oscillation_half_period_s_ = 0.0F;
      oscillation_sign_ = 0;
    }
  } else if (oscillation_half_period_s_ > 0.0F) {
    out.oscillation_hz = 0.5F / oscillation_half_period_s_;
    const float cycle = elapsed(out.timestamp_us, last_crossing_us_) * out.oscillation_hz +
                        (oscillation_sign_ < 0 ? 0.5F : 0.0F);
    out.oscillation_phase = cycle - std::floor(cycle);
  } else {
    out.oscillation_hz = 0.0F;
    out.oscillation_phase = 0.0F;
  }
}

void KineticMotionExtractor::emit_gesture(MotionFeatures &out, const MotionGesture gesture,
                                          const float strength) {
  out.gesture = gesture;
  out.gesture_event = true;
  out.gesture_sequence = next_sequence(out.gesture_sequence);
  out.gesture_timestamp_us = out.timestamp_us;
  out.gesture_strength = unit(strength);
}

void KineticMotionExtractor::update_gestures(MotionFeatures &out, const float dt_s,
                                             const bool new_impact) {
  const bool spin = out.angular_speed_dps >= 75.0F;
  spin_elapsed_s_ = spin ? spin_elapsed_s_ + dt_s : 0.0F;
  if (out.angular_speed_dps < 45.0F) {
    spin_active_ = false;
  }
  const bool shake = out.oscillation_confidence >= 0.50F && out.oscillation_hz >= 2.5F;
  shake_elapsed_s_ = shake ? shake_elapsed_s_ + dt_s : 0.0F;
  if (out.still || out.oscillation_confidence < 0.20F ||
      (out.oscillation_confidence > 0.50F && out.oscillation_hz < 2.0F)) {
    shake_active_ = false;
  }
  const bool sway = out.oscillation_confidence >= 0.45F && out.oscillation_hz >= 0.30F &&
                    out.oscillation_hz < 2.5F;
  sway_elapsed_s_ = sway ? sway_elapsed_s_ + dt_s : 0.0F;
  if (out.still || out.oscillation_confidence < 0.20F ||
      (out.oscillation_confidence > 0.50F && out.oscillation_hz > 3.0F)) {
    sway_active_ = false;
  }

  if (new_impact) {
    const bool double_tap = previous_tap_us_ != 0U && elapsed(out.timestamp_us, previous_tap_us_) <=
                                                          config_.double_tap_max_interval_s;
    emit_gesture(out, double_tap ? MotionGesture::kDoubleTap : MotionGesture::kTap,
                 out.impact_strength);
    previous_tap_us_ = double_tap ? 0U : out.timestamp_us;
  } else if (out.angular_speed_dps >= 100.0F && out.angular_accel_dps2 >= 1800.0F &&
             (last_flick_us_ == 0U || elapsed(out.timestamp_us, last_flick_us_) >= 0.40F)) {
    emit_gesture(out, MotionGesture::kFlick, out.angular_accel_dps2 / 6000.0F);
    last_flick_us_ = out.timestamp_us;
  } else if (shake_elapsed_s_ >= 0.15F && !shake_active_) {
    emit_gesture(out, MotionGesture::kShake, out.oscillation_confidence);
    shake_active_ = true;
  } else if (spin_elapsed_s_ >= 0.35F && !spin_active_ && out.oscillation_confidence < 0.40F) {
    emit_gesture(out, MotionGesture::kSpin, out.angular_speed_dps / 360.0F);
    spin_active_ = true;
  } else if (sway_elapsed_s_ >= 0.15F && !sway_active_) {
    emit_gesture(out, MotionGesture::kSway, out.oscillation_confidence);
    sway_active_ = true;
  }
}

MotionFeatures KineticMotionExtractor::process(const ImuSample &sample) {
  const bool in_range = finite_sample(sample) &&
                        bounded_vec(sample.accel_g, config_.input_accel_limit_g) &&
                        bounded_vec(sample.gyro_dps, config_.input_gyro_limit_dps);
  const bool ordered = !initialized_ || sample.timestamp_us > last_.timestamp_us;
  if (!in_range || !ordered ||
      (initialized_ && elapsed(sample.timestamp_us, last_.timestamp_us) < config_.minimum_dt_s)) {
    MotionFeatures rejected = last_;
    rejected.input_valid = false;
    rejected.kinetic_valid = false;
    rejected.gesture_event = false;
    rejected.adaptive_calibration_active = false;
    return rejected;
  }
  if (!initialized_) {
    return initialize(sample, false);
  }
  const float dt_s = elapsed(sample.timestamp_us, last_.timestamp_us);
  if (dt_s > config_.maximum_contiguous_dt_s) {
    return initialize(sample, true);
  }

  MotionFeatures out = last_;
  out.timestamp_us = sample.timestamp_us;
  out.input_valid = true;
  out.kinetic_valid = true;
  out.timing_gap = false;
  out.gesture_event = false;
  out.adaptive_calibration_active = false;
  out.gyro_dps = subtract(sample.gyro_dps, calibration_.gyro_bias_dps);
  const float gyro_magnitude = magnitude(out.gyro_dps);
  out.angular_speed_dps = deadband(gyro_magnitude, 2.5F * calibration_.gyro_noise_floor_dps);

  const Vec3 midpoint_gyro = scale(add(previous_gyro_, out.gyro_dps), 0.5F);
  gravity_unit_ = predict_gravity(gravity_unit_, midpoint_gyro, dt_s);
  const float accel_magnitude = magnitude(sample.accel_g);
  const float norm_error = std::fabs(accel_magnitude - calibration_.gravity_reference_g);
  const float norm_confidence = unit(1.0F - norm_error / config_.gravity_confidence_tolerance_g);
  const Vec3 predicted_gravity = scale(gravity_unit_, calibration_.gravity_reference_g);
  const float residual = magnitude(subtract(sample.accel_g, predicted_gravity));
  const float residual_weight = unit(1.0F - residual / config_.gravity_correction_residual_limit_g);
  const float correction = smoothing(dt_s, config_.gravity_correction_time_constant_s) *
                           norm_confidence * residual_weight;
  gravity_unit_ = normalize(add(scale(gravity_unit_, 1.0F - correction),
                                scale(normalize(sample.accel_g, gravity_unit_), correction)),
                            gravity_unit_);
  fill_orientation(out, gravity_unit_, calibration_.gravity_reference_g);
  out.gravity_confidence = norm_confidence;

  out.linear_accel_g = subtract(sample.accel_g, out.gravity_g);
  const float raw_linear = magnitude(out.linear_accel_g);
  out.linear_accel_magnitude_g = deadband(raw_linear, 2.5F * calibration_.accel_noise_floor_g);
  const float raw_jerk = magnitude(subtract(out.linear_accel_g, previous_linear_)) / dt_s;
  const float jerk_target = deadband(raw_jerk, 0.50F);
  out.jerk_g_per_s += smoothing(dt_s, 0.025F) * (jerk_target - out.jerk_g_per_s);
  const float angular_accel = magnitude(subtract(out.gyro_dps, previous_gyro_)) / dt_s;
  out.angular_accel_dps2 += smoothing(dt_s, 0.025F) * (angular_accel - out.angular_accel_dps2);
  const float squared_speed = out.angular_speed_dps * out.angular_speed_dps;
  out.rotational_energy_dps2 +=
      smoothing(dt_s, 0.20F) * (squared_speed - out.rotational_energy_dps2);

  out.motion_energy_instant =
      out.linear_accel_magnitude_g + 0.025F * out.jerk_g_per_s + 0.0125F * out.angular_speed_dps;
  out.motion_energy_smoothed += smoothing(dt_s, config_.energy_smoothing_time_constant_s) *
                                (out.motion_energy_instant - out.motion_energy_smoothed);
  const float activity_target = unit(out.motion_energy_instant / 3.0F);
  const float activity_tau = activity_target > out.activity_envelope ? 0.035F : 0.80F;
  out.activity_envelope +=
      smoothing(dt_s, activity_tau) * (activity_target - out.activity_envelope);
  out.activity_envelope = unit(out.activity_envelope);

  const bool new_impact =
      raw_linear >= config_.impact_accel_threshold_g &&
      raw_jerk >= config_.impact_jerk_threshold_g_per_s &&
      accel_magnitude >= 0.60F * calibration_.gravity_reference_g &&
      (out.impact_sequence == 0U ||
       elapsed(sample.timestamp_us, out.impact_timestamp_us) >= config_.impact_refractory_s);
  if (new_impact) {
    out.impact_sequence = next_sequence(out.impact_sequence);
    out.impact_timestamp_us = sample.timestamp_us;
    out.impact_strength = unit(raw_linear / (2.0F * config_.impact_accel_threshold_g));
  } else {
    out.impact_strength *= std::exp(-dt_s / 0.25F);
  }
  out.impact = out.impact_timestamp_us != 0U &&
               elapsed(sample.timestamp_us, out.impact_timestamp_us) < config_.impact_latch_s;

  const float accel_quiet_limit =
      std::max(config_.stillness_accel_threshold_g, 3.0F * calibration_.accel_noise_floor_g);
  const float gyro_quiet_limit = config_.stillness_gyro_threshold_dps;
  const bool quiet = raw_linear <= accel_quiet_limit && gyro_magnitude <= gyro_quiet_limit &&
                     norm_confidence >= 0.85F && !out.impact;
  if (quiet) {
    quiet_elapsed_s_ = std::min(quiet_elapsed_s_ + dt_s, 3600.0F);
  } else if (raw_linear > accel_quiet_limit * 1.5F || gyro_magnitude > gyro_quiet_limit * 1.5F ||
             norm_confidence < 0.70F || out.impact) {
    quiet_elapsed_s_ = 0.0F;
  }
  out.stillness_confidence = unit(quiet_elapsed_s_ / config_.stillness_hold_s);
  out.still = quiet_elapsed_s_ >= config_.stillness_hold_s;
  out.stationary_duration_s = quiet_elapsed_s_;

  // Adapt only small residual gyro offsets after a continuous stricter quiet
  // window. Gravity and noise floors never learn sustained motion away.
  const bool adaptive_quiet = quiet && gyro_magnitude <= 0.35F && raw_linear <= 0.015F &&
                              raw_jerk <= 3.0F && angular_accel <= 20.0F;
  adaptive_quiet_s_ = adaptive_quiet ? std::min(adaptive_quiet_s_ + dt_s, 3600.0F) : 0.0F;
  if (config_.adaptive_calibration && adaptive_quiet_s_ >= config_.adaptive_stationary_hold_s) {
    const float alpha = smoothing(dt_s, config_.adaptive_bias_time_constant_s);
    const float max_step = config_.adaptive_bias_max_rate_dps_per_s * dt_s;
    const float max_deviation = config_.adaptive_bias_max_deviation_dps;
    const auto adapt = [alpha, max_step, max_deviation](const float bias, const float original,
                                                        const float residual_gyro) {
      return std::clamp(bias + std::clamp(alpha * residual_gyro, -max_step, max_step),
                        original - max_deviation, original + max_deviation);
    };
    calibration_.gyro_bias_dps.x =
        adapt(calibration_.gyro_bias_dps.x, original_gyro_bias_.x, out.gyro_dps.x);
    calibration_.gyro_bias_dps.y =
        adapt(calibration_.gyro_bias_dps.y, original_gyro_bias_.y, out.gyro_dps.y);
    calibration_.gyro_bias_dps.z =
        adapt(calibration_.gyro_bias_dps.z, original_gyro_bias_.z, out.gyro_dps.z);
    out.adaptive_calibration_active = true;
  }

  update_oscillation(out, dt_s);
  update_gestures(out, dt_s, new_impact);
  previous_linear_ = out.linear_accel_g;
  previous_gyro_ = out.gyro_dps;
  last_ = out;
  return out;
}

} // namespace wledimuudp::motion
