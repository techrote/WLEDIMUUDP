#include <wledimuudp/synthetic_audio_mapper.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace wledimuudp::mapping {
namespace {

constexpr float kPi = 3.14159265358979323846F;
// Mapping consumers may run at any accepted 1..50 Hz packet cadence. Sensor
// discontinuities are reported by the persistent timing_gap_sequence instead.
constexpr std::uint64_t kMaximumFrameGapUs = 1500000U;
constexpr std::uint64_t kMaximumEventAgeUs = 200000U;
constexpr std::uint64_t kPeakRefractoryUs = 120000U;

float finite_clamp(const float value, const float low, const float high,
                   const float fallback = 0.0F) noexcept {
  return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

float unit(const float value) noexcept {
  return finite_clamp(value, 0.0F, 1.0F);
}

float normalized(const float value, const float scale, const float sensitivity) noexcept {
  if (!std::isfinite(scale) || !(scale > 0.0F)) {
    return 0.0F;
  }
  return unit(std::max(value, 0.0F) / scale * sensitivity);
}

float envelope(const float previous, const float target, const float dt_s, const float attack_s,
               const float release_s, const float response) noexcept {
  const float tau = (target > previous ? attack_s : release_s) / response;
  const float alpha = -std::expm1(-dt_s / tau);
  const float next = previous + alpha * (target - previous);
  return next < 0.000001F ? 0.0F : next;
}

float decay(const float previous, const float dt_s, const float tau_s,
            const float response) noexcept {
  return envelope(previous, 0.0F, dt_s, tau_s, tau_s, response);
}

float move_toward(const float previous, const float target, const float maximum_step) noexcept {
  return previous + std::clamp(target - previous, -maximum_step, maximum_step);
}

float wrap_phase(const float phase) noexcept {
  return phase - std::floor(phase);
}

void add_lobe(std::array<float, 16> &bands, const float center, const float width,
              const float amplitude) noexcept {
  // Compact squared-triangle formants are intentionally synthetic. They are not
  // FFT bins from audio or a physical vibration spectrum.
  for (std::size_t index = 0U; index < bands.size(); ++index) {
    const float distance = std::fabs(static_cast<float>(index) - center);
    const float weight = std::max(0.0F, 1.0F - distance / width);
    bands[index] += amplitude * weight * weight;
  }
}

bool finite_features(const motion::MotionFeatures &features) noexcept {
  const std::array<float, 21> values{
      features.linear_accel_magnitude_g,
      features.angular_speed_dps,
      features.jerk_g_per_s,
      features.gravity_confidence,
      features.orientation.x,
      features.orientation.y,
      features.orientation.z,
      features.gyro_dps.x,
      features.gyro_dps.y,
      features.gyro_dps.z,
      features.roll_deg,
      features.pitch_deg,
      features.rotational_energy_dps2,
      features.impact_strength,
      features.oscillation_hz,
      features.oscillation_confidence,
      features.oscillation_phase,
      features.activity_envelope,
      features.gesture_strength,
      features.motion_energy_instant,
      features.motion_energy_smoothed,
  };
  for (const auto value : values) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  return true;
}

bool fresh_event(const std::uint64_t now_us, const std::uint64_t event_us) noexcept {
  return event_us != 0U && now_us >= event_us && now_us - event_us <= kMaximumEventAgeUs;
}

bool valid_profile(const MappingProfile profile) noexcept {
  switch (profile) {
  case MappingProfile::kBalancedV1:
  case MappingProfile::kAmbientFlowV1:
  case MappingProfile::kKineticPerformanceV1:
  case MappingProfile::kPercussionV1:
  case MappingProfile::kOrientationV1:
    return true;
  }
  return false;
}

} // namespace

const char *mapping_profile_name(const MappingProfile profile) noexcept {
  switch (profile) {
  case MappingProfile::kBalancedV1:
    return "Balanced-v1";
  case MappingProfile::kAmbientFlowV1:
    return "AmbientFlow-v1";
  case MappingProfile::kKineticPerformanceV1:
    return "KineticPerformance-v1";
  case MappingProfile::kPercussionV1:
    return "Percussion-v1";
  case MappingProfile::kOrientationV1:
    return "Orientation-v1";
  }
  return "Unknown";
}

const char *mapping_profile_slug(const MappingProfile profile) noexcept {
  switch (profile) {
  case MappingProfile::kBalancedV1:
    return "balanced";
  case MappingProfile::kAmbientFlowV1:
    return "ambient";
  case MappingProfile::kKineticPerformanceV1:
    return "performance";
  case MappingProfile::kPercussionV1:
    return "percussion";
  case MappingProfile::kOrientationV1:
    return "orientation";
  }
  return "unknown";
}

bool parse_mapping_profile(const char *text, MappingProfile &out) noexcept {
  if (text == nullptr) {
    return false;
  }
  constexpr std::array<MappingProfile, 5> profiles{
      MappingProfile::kBalancedV1,           MappingProfile::kAmbientFlowV1,
      MappingProfile::kKineticPerformanceV1, MappingProfile::kPercussionV1,
      MappingProfile::kOrientationV1,
  };
  for (const auto profile : profiles) {
    if (std::strcmp(text, mapping_profile_slug(profile)) == 0) {
      out = profile;
      return true;
    }
  }
  return false;
}

void SyntheticAudioMapper::set_config(const MappingConfig &config) {
  config_ = config;
  if (!valid_profile(config_.profile)) {
    config_.profile = MappingProfile::kBalancedV1;
  }
  config_.sensitivity = finite_clamp(config_.sensitivity, 0.25F, 4.0F, 1.0F);
  config_.output_gain = finite_clamp(config_.output_gain, 0.0F, 2.0F, 1.0F);
  config_.response = finite_clamp(config_.response, 0.25F, 4.0F, 1.0F);
  config_.spectral_motion = finite_clamp(config_.spectral_motion, 0.0F, 1.0F, 0.70F);
  reset();
}

void SyntheticAudioMapper::clear_kinetic_envelopes() {
  voices_.fill(0.0F);
  band_envelopes_.fill(0.0F);
  level_envelope_ = 0.0F;
  spectral_position_ = 5.0F;
  sweep_phase_ = 0.0F;
}

protocol::SyntheticAudioFrame
SyntheticAudioMapper::map_kinetic(const motion::MotionFeatures &features) {
  protocol::SyntheticAudioFrame quiet{};
  quiet.major_peak = finite_clamp(config_.quiet_major_peak_hz, 1.0F, 22050.0F, 1.0F);
  if (!features.input_valid || !features.kinetic_valid || !finite_features(features)) {
    clear_kinetic_envelopes();
    temporal_suspended_ = true;
    last_frame_ = quiet;
    return quiet;
  }
  if (temporal_initialized_ && features.timestamp_us <= last_timestamp_us_) {
    auto duplicate = last_frame_;
    duplicate.sample_peak = false;
    return duplicate;
  }

  const auto elapsed_us =
      temporal_initialized_ ? features.timestamp_us - last_timestamp_us_ : 20000U;
  const bool discontinuity = temporal_suspended_ || features.timing_gap ||
                             features.timing_gap_sequence != last_gap_sequence_ ||
                             elapsed_us > kMaximumFrameGapUs;
  const float dt_s = static_cast<float>(discontinuity ? 20000U : elapsed_us) * 0.000001F;
  if (discontinuity || !temporal_initialized_) {
    // Initial selection/reselection and sensor gaps consume pending event IDs.
    // No stored gesture can turn into a delayed strike on profile switch/recovery.
    clear_kinetic_envelopes();
    last_gesture_sequence_ = features.gesture_sequence;
    last_impact_sequence_ = features.impact_sequence;
    last_cycle_sequence_ = features.oscillation_cycle_sequence;
    previous_impact_ = features.impact;
  }
  temporal_suspended_ = false;
  temporal_initialized_ = true;
  last_timestamp_us_ = features.timestamp_us;
  last_gap_sequence_ = features.timing_gap_sequence;

  const bool impact_event = features.impact_sequence != last_impact_sequence_ &&
                            fresh_event(features.timestamp_us, features.impact_timestamp_us);
  const bool gesture_event = features.gesture != motion::MotionGesture::kNone &&
                             features.gesture_sequence != last_gesture_sequence_ &&
                             fresh_event(features.timestamp_us, features.gesture_timestamp_us);
  last_impact_sequence_ = features.impact_sequence;
  last_gesture_sequence_ = features.gesture_sequence;
  previous_impact_ = features.impact;

  const float translation = normalized(features.linear_accel_magnitude_g,
                                       config_.translation_full_scale_g, config_.sensitivity);
  const float rotation =
      normalized(features.angular_speed_dps, config_.rotation_full_scale_dps, config_.sensitivity);
  const float rotation_memory =
      normalized(std::sqrt(std::max(features.rotational_energy_dps2, 0.0F)),
                 config_.rotation_full_scale_dps, config_.sensitivity);
  const float shake =
      normalized(features.jerk_g_per_s, config_.shake_full_scale_g_per_s, config_.sensitivity);
  const float activity = unit(features.activity_envelope * config_.sensitivity);
  // Gravity-vector coordinates stay continuous when an Euler roll crosses
  // +180/-180 degrees. Tilt direction folds smoothly through inversion.
  const float ox = finite_clamp(features.orientation.x, -1.0F, 1.0F);
  const float oy = finite_clamp(features.orientation.y, -1.0F, 1.0F);
  const float oz = finite_clamp(features.orientation.z, -1.0F, 1.0F);
  const float orientation_norm = std::sqrt(ox * ox + oy * oy + oz * oz);
  const float inverse_norm = orientation_norm > 0.001F ? 1.0F / orientation_norm : 0.0F;
  const float tilt_x = oy * inverse_norm;
  const float tilt_y = -ox * inverse_norm;
  const float inclination =
      inverse_norm > 0.0F ? std::acos(finite_clamp(oz * inverse_norm, -1.0F, 1.0F)) * (2.0F / kPi)
                          : 0.0F;
  const float confidence = unit(features.gravity_confidence);
  const float cadence_confidence = unit(features.oscillation_confidence);
  const float oscillation_phase = wrap_phase(features.oscillation_phase);
  const bool cadence_qualified = features.oscillation_hz >= 0.40F &&
                                 features.oscillation_hz <= 5.0F && cadence_confidence >= 0.60F &&
                                 activity >= 0.08F;
  // Actual qualified crossings own rhythmic excitation. The displayed phase
  // may extrapolate between crossings, but never creates an unobserved beat.
  const bool cycle_event =
      cadence_qualified && features.oscillation_cycle_sequence != last_cycle_sequence_ &&
      fresh_event(features.timestamp_us, features.oscillation_cycle_timestamp_us);
  last_cycle_sequence_ = features.oscillation_cycle_sequence;

  const float signed_rotation = finite_clamp(
      (features.gyro_dps.z + 0.50F * features.gyro_dps.y + 0.25F * features.gyro_dps.x) / 360.0F,
      -4.0F, 4.0F);
  sweep_phase_ = wrap_phase(sweep_phase_ + signed_rotation * dt_s);

  std::array<float, 16> target_bands{};
  float direct_level = 0.0F;
  float band_attack_s = 0.030F;
  float band_release_s = 0.120F;
  float level_attack_s = 0.060F;
  float level_release_s = 0.180F;
  bool peak_candidate = false;
  const float hit_strength = unit(std::max(features.impact_strength, 0.20F) * config_.sensitivity);
  const float gesture_strength = unit(features.gesture_strength * config_.sensitivity);

  switch (config_.profile) {
  case MappingProfile::kAmbientFlowV1: {
    const float flow = unit(0.60F * translation + 0.65F * rotation_memory + 0.18F * activity);
    voices_[0] = envelope(voices_[0], flow, dt_s, 0.35F, 1.80F, config_.response);
    voices_[1] = envelope(voices_[1], rotation_memory, dt_s, 0.45F, 2.20F, config_.response);
    voices_[2] = envelope(voices_[2], shake * 0.20F, dt_s, 0.40F, 1.20F, config_.response);
    voices_[3] = decay(voices_[3], dt_s, 1.10F, config_.response);
    if (gesture_event) {
      voices_[3] = std::max(voices_[3], gesture_strength * 0.20F);
    }
    const float target_position =
        3.0F + config_.spectral_motion *
                   (2.20F * tilt_x + 1.25F * tilt_y + 1.50F * rotation_memory +
                    0.65F * cadence_confidence * std::sin(2.0F * kPi * oscillation_phase));
    spectral_position_ = move_toward(spectral_position_, target_position, 2.0F * dt_s);
    add_lobe(target_bands, spectral_position_, 4.0F, voices_[0] * 0.72F);
    add_lobe(target_bands, spectral_position_ + 4.0F, 3.4F, voices_[1] * 0.42F);
    add_lobe(target_bands, spectral_position_ + 8.0F, 3.5F, voices_[2]);
    add_lobe(target_bands, spectral_position_ + 1.0F, 5.5F, voices_[3]);
    direct_level =
        unit(0.65F * voices_[0] + 0.25F * voices_[1] + 0.25F * voices_[2] + 0.25F * voices_[3]);
    band_attack_s = 0.16F;
    band_release_s = 0.45F;
    level_attack_s = 0.18F;
    level_release_s = 0.50F;
    break;
  }
  case MappingProfile::kKineticPerformanceV1: {
    voices_[0] = envelope(voices_[0], translation, dt_s, 0.025F, 0.30F, config_.response);
    voices_[1] = envelope(voices_[1], rotation, dt_s, 0.045F, 0.42F, config_.response);
    voices_[2] = envelope(voices_[2], shake * 0.55F, dt_s, 0.020F, 0.20F, config_.response);
    voices_[3] = decay(voices_[3], dt_s, 0.38F, config_.response);
    if (impact_event) {
      voices_[3] = std::max(voices_[3], hit_strength);
      peak_candidate = true;
    }
    if (gesture_event) {
      float accent = 0.35F;
      if (features.gesture == motion::MotionGesture::kFlick ||
          features.gesture == motion::MotionGesture::kDoubleTap) {
        accent = 0.95F;
        peak_candidate = true;
      } else if (features.gesture == motion::MotionGesture::kShake) {
        accent = 0.65F;
      }
      voices_[3] = std::max(voices_[3], gesture_strength * accent);
    }
    const float sweep = std::sin(2.0F * kPi * sweep_phase_);
    const float target_position =
        7.0F + config_.spectral_motion *
                   (3.50F * sweep + 1.80F * tilt_x +
                    0.70F * cadence_confidence * std::sin(2.0F * kPi * oscillation_phase));
    spectral_position_ = move_toward(spectral_position_, target_position, 18.0F * dt_s);
    add_lobe(target_bands, 2.30F + tilt_y * config_.spectral_motion, 3.2F, voices_[0] * 0.85F);
    add_lobe(target_bands, spectral_position_, 2.8F, voices_[1] * 0.92F);
    add_lobe(target_bands, 11.50F - 2.0F * tilt_y * config_.spectral_motion, 3.0F, voices_[2]);
    add_lobe(target_bands, 8.0F + 4.0F * voices_[3], 2.7F, voices_[3] * 0.90F);
    direct_level =
        unit(0.55F * voices_[0] + 0.55F * voices_[1] + 0.35F * voices_[2] + 0.60F * voices_[3]);
    break;
  }
  case MappingProfile::kPercussionV1: {
    voices_[0] = decay(voices_[0], dt_s, 0.24F, config_.response);
    voices_[1] = decay(voices_[1], dt_s, 0.075F, config_.response);
    voices_[2] = envelope(voices_[2], 0.18F * shake * cadence_confidence, dt_s, 0.015F, 0.14F,
                          config_.response);
    voices_[3] = decay(voices_[3], dt_s, 0.16F, config_.response);
    if (impact_event) {
      voices_[0] = std::max(voices_[0], hit_strength);
      voices_[1] = std::max(voices_[1], hit_strength * 0.80F);
      spectral_position_ = 1.60F + 0.75F * tilt_y * config_.spectral_motion;
      peak_candidate = true;
    }
    if (gesture_event && features.gesture == motion::MotionGesture::kDoubleTap) {
      voices_[3] = std::max(voices_[3], gesture_strength * 0.80F);
    }
    if (gesture_event && features.gesture == motion::MotionGesture::kFlick) {
      voices_[1] = std::max(voices_[1], gesture_strength * 0.75F);
      voices_[3] = std::max(voices_[3], gesture_strength * 0.60F);
      peak_candidate = true;
    }
    if (cycle_event) {
      voices_[2] = std::max(voices_[2], 0.20F + 0.35F * cadence_confidence);
      peak_candidate = true;
    }
    add_lobe(target_bands, spectral_position_ + 2.0F * voices_[0], 2.8F, voices_[0]);
    add_lobe(target_bands, 13.0F, 2.4F, voices_[1]);
    add_lobe(target_bands, 10.0F + 2.0F * tilt_x * config_.spectral_motion, 2.8F, voices_[2]);
    add_lobe(target_bands, 6.50F, 2.2F, voices_[3]);
    direct_level =
        unit(0.80F * voices_[0] + 0.40F * voices_[1] + 0.45F * voices_[2] + 0.35F * voices_[3]);
    band_attack_s = 0.006F;
    band_release_s = 0.035F;
    level_attack_s = 0.012F;
    level_release_s = 0.12F;
    break;
  }
  case MappingProfile::kOrientationV1: {
    // This explicit position-control instrument may sustain a quiet level at a
    // stationary tilt. All other profiles require motion/gesture excitation.
    const float tilt = unit((inclination - 0.06F) / 0.77F);
    const float trusted_tilt = confidence >= 0.40F ? tilt * confidence : 0.0F;
    voices_[0] = envelope(voices_[0], trusted_tilt * 0.26F, dt_s, 0.28F, 0.60F, config_.response);
    voices_[1] = envelope(voices_[1], trusted_tilt * 0.10F, dt_s, 0.45F, 0.80F, config_.response);
    const float target_position = 7.0F + 6.0F * tilt_x * config_.spectral_motion;
    spectral_position_ = move_toward(spectral_position_, target_position, 6.0F * dt_s);
    add_lobe(target_bands, spectral_position_, 3.0F, voices_[0]);
    add_lobe(target_bands, 4.0F + 3.5F * tilt_y * config_.spectral_motion, 3.8F, voices_[1]);
    direct_level = unit(voices_[0] + 0.35F * voices_[1]);
    band_attack_s = 0.20F;
    band_release_s = 0.35F;
    level_attack_s = 0.20F;
    level_release_s = 0.35F;
    break;
  }
  case MappingProfile::kBalancedV1:
    return quiet; // Balanced-v1 uses the original mapper path.
  }

  protocol::SyntheticAudioFrame frame{};
  frame.sample_raw = 255.0F * unit(direct_level * config_.output_gain);
  level_envelope_ = envelope(level_envelope_, unit(direct_level), dt_s, level_attack_s,
                             level_release_s, config_.response);
  frame.sample_smoothed = 255.0F * unit(level_envelope_ * config_.output_gain);
  for (std::size_t index = 0U; index < target_bands.size(); ++index) {
    band_envelopes_[index] = envelope(band_envelopes_[index], unit(target_bands[index]), dt_s,
                                      band_attack_s, band_release_s, config_.response);
    frame.bands[index] = static_cast<std::uint16_t>(
        std::lround(254.0F * unit(band_envelopes_[index] * config_.output_gain)));
  }
  const bool peak_eligible =
      !peak_seen_ || features.timestamp_us - last_peak_us_ >= kPeakRefractoryUs;
  frame.sample_peak = peak_candidate && peak_eligible && config_.output_gain > 0.0F;
  if (frame.sample_peak) {
    peak_seen_ = true;
    last_peak_us_ = features.timestamp_us;
  }
  frame.magnitude = spectral_magnitude(frame);
  frame.major_peak = spectral_major_peak(frame, quiet.major_peak);
  last_frame_ = frame;
  return frame;
}

} // namespace wledimuudp::mapping
