#pragma once

#include <wledimuudp/synthetic_audio_mapper.hpp>

#if __has_include("instrument.local.hpp")
#include "instrument.local.hpp"
#else
#include "instrument.example.hpp"
#endif

// Public configuration, separate from Wi-Fi secrets.
// Five boot images; each retains serial runtime profile selection.
#ifndef WLEDIMUUDP_BOOT_PROFILE
#define WLEDIMUUDP_BOOT_PROFILE 1
#endif
static_assert(WLEDIMUUDP_BOOT_PROFILE >= 1 && WLEDIMUUDP_BOOT_PROFILE <= 5,
              "WLEDIMUUDP_BOOT_PROFILE must be one of 1..5");

namespace wledimuudp::config {

inline mapping::MappingConfig boot_instrument_config() {
  mapping::MappingConfig result{};
  result.profile = static_cast<mapping::MappingProfile>(WLEDIMUUDP_BOOT_PROFILE);
  result.sensitivity = instrument_settings::kSensitivity;
  result.output_gain = instrument_settings::kOutputGain;
  result.response = instrument_settings::kResponse;
  result.spectral_motion = instrument_settings::kSpectralMotion;
  return result;
}

} // namespace wledimuudp::config
