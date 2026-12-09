#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include <wledimuudp/motion_features.hpp>

namespace wledimuudp::test_fixture {

// Analytic synthetic sensor fixtures, never recorded hardware or microphone
// audio. Every nominal fixture begins with two seconds at rest for calibration.
enum class KineticTraceKind : std::uint8_t {
  kStill,
  kTiltSweep,
  kFullRoll,
  kSpin,
  kSway,
  kShake,
  kTap,
  kDoubleTap,
  kFlick,
  kMotionThenStill,
  kBiasDrift,
  kSampleGap,
  kFreefall,
  kInvalidRange,
};

inline constexpr std::array<const char *, 14> kKineticTraceNames{
    "still",      "tilt-sweep", "full-roll",  "spin",         "sway",
    "shake",      "tap",        "double-tap", "flick",        "motion-then-still",
    "bias-drift", "sample-gap", "freefall",   "invalid-range"};

inline motion::ImuSample kinetic_trace_sample(const KineticTraceKind kind,
                                              const std::uint64_t index,
                                              const std::uint64_t step_us = 5000U) {
  constexpr float kPi = 3.14159265358979323846F;
  constexpr float kDegrees = 180.0F / kPi;
  const float t = static_cast<float>(index * step_us) * 1.0e-6F;
  const float u = t - 2.0F;
  motion::ImuSample sample{(index + 1U) * step_us, {0.0F, 0.0F, 1.0F}, {}, true};
  if (u < 0.0F) {
    return sample;
  }
  switch (kind) {
  case KineticTraceKind::kStill:
    break;
  case KineticTraceKind::kTiltSweep: {
    const float progress = std::min(u / 3.0F, 1.0F);
    const float angle = (kPi / 3.0F) * 0.5F * (1.0F - std::cos(kPi * progress));
    const float rate =
        u < 3.0F ? (kPi / 3.0F) * 0.5F * (kPi / 3.0F) * std::sin(kPi * progress) * kDegrees : 0.0F;
    sample.accel_g = {-std::sin(angle), 0.0F, std::cos(angle)};
    sample.gyro_dps.y = rate;
    break;
  }
  case KineticTraceKind::kFullRoll: {
    const float angle = (kPi / 2.0F) * std::min(u, 4.0F);
    sample.accel_g = {0.0F, std::sin(angle), std::cos(angle)};
    sample.gyro_dps.x = u < 4.0F ? 90.0F : 0.0F;
    break;
  }
  case KineticTraceKind::kSpin:
    if (u < 3.0F) {
      const float envelope = std::min(u / 0.30F, 1.0F) * std::min((3.0F - u) / 0.30F, 1.0F);
      sample.gyro_dps.z = 180.0F * envelope;
    }
    break;
  case KineticTraceKind::kSway:
    if (u < 4.0F) {
      sample.accel_g.x = 0.20F * std::sin(2.0F * kPi * 1.25F * u);
    }
    break;
  case KineticTraceKind::kShake:
    if (u < 3.0F) {
      sample.accel_g.x = 0.48F * std::sin(2.0F * kPi * 5.0F * u);
      sample.accel_g.y = 0.07F * std::sin(2.0F * kPi * 7.0F * u);
    }
    break;
  case KineticTraceKind::kTap:
  case KineticTraceKind::kDoubleTap: {
    const bool first = u >= 0.50F && u < 0.52F;
    const bool second = kind == KineticTraceKind::kDoubleTap && u >= 0.78F && u < 0.80F;
    if (first || second) {
      sample.accel_g.x = 1.30F;
    }
    break;
  }
  case KineticTraceKind::kFlick:
    if (u >= 0.5F && u < 0.65F) {
      sample.gyro_dps.z = 300.0F * std::sin(kPi * (u - 0.5F) / 0.15F);
    }
    break;
  case KineticTraceKind::kMotionThenStill:
    if (u < 1.5F) {
      sample.accel_g.x = 0.22F * std::sin(2.0F * kPi * 2.0F * u);
      sample.gyro_dps.z = 90.0F * std::sin(2.0F * kPi * 1.0F * u);
    }
    break;
  case KineticTraceKind::kBiasDrift:
    sample.gyro_dps.z = std::min(0.25F, u * 0.015F);
    break;
  case KineticTraceKind::kSampleGap:
    if (u < 2.0F) {
      sample.accel_g.x = 0.20F * std::sin(2.0F * kPi * 1.25F * u);
    } else {
      sample.timestamp_us += 500000U;
    }
    break;
  case KineticTraceKind::kFreefall:
    if (u >= 0.50F && u < 1.0F) {
      sample.accel_g = {};
    }
    break;
  case KineticTraceKind::kInvalidRange:
    if (u >= 0.5F && u < 0.51F) {
      sample.accel_g.x = 1000.0F;
    } else if (u >= 1.0F && u < 1.01F) {
      sample.valid = false;
    } else if (u >= 1.5F && u < 1.51F) {
      sample.gyro_dps.z = 9000.0F;
    }
    break;
  }
  return sample;
}

inline std::vector<motion::ImuSample> make_kinetic_trace(const KineticTraceKind kind,
                                                         const std::uint64_t duration_us = 8000000U,
                                                         const std::uint64_t step_us = 5000U) {
  std::vector<motion::ImuSample> result;
  const auto count = duration_us / step_us;
  result.reserve(static_cast<std::size_t>(count));
  for (std::uint64_t i = 0U; i < count; ++i) {
    result.push_back(kinetic_trace_sample(kind, i, step_us));
  }
  return result;
}

} // namespace wledimuudp::test_fixture
