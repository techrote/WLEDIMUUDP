#pragma once

#include <wledimuudp/synthetic_audio_mapper.hpp>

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
  return result;
}

} // namespace wledimuudp::config
