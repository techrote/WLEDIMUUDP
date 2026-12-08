#pragma once

// Public instrument controls. Copy to instrument.local.hpp or export this
// header from Kinetic Lab. Wi-Fi settings belong only in wifi.local.hpp.
namespace wledimuudp::instrument_settings {

inline constexpr float kSensitivity = 1.0F;
inline constexpr float kOutputGain = 1.0F;
inline constexpr float kResponse = 1.0F;
inline constexpr float kSpectralMotion = 0.70F;

static_assert(kSensitivity >= 0.25F && kSensitivity <= 4.0F,
              "sensitivity must be finite in 0.25..4");
static_assert(kOutputGain >= 0.0F && kOutputGain <= 2.0F, "output gain must be finite in 0..2");
static_assert(kResponse >= 0.25F && kResponse <= 4.0F, "response must be finite in 0.25..4");
static_assert(kSpectralMotion >= 0.0F && kSpectralMotion <= 1.0F,
              "spectral motion must be finite in 0..1");

} // namespace wledimuudp::instrument_settings
