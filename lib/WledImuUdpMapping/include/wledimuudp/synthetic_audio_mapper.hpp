#pragma once

#include <array>
#include <cstdint>

#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/motion_features.hpp>

namespace wledimuudp::mapping {

inline constexpr std::uint16_t kBalancedProfileVersion = 1U;

inline constexpr std::array<float, 16> kBalancedBandCentersHz{
    65.0F,   92.0F,   131.0F,  185.0F,  262.0F,  370.0F,  523.0F,  740.0F,
    1047.0F, 1480.0F, 2093.0F, 2960.0F, 4186.0F, 5920.0F, 8372.0F, 11840.0F,
};

enum class MappingProfile : std::uint8_t {
  kBalancedV1 = 1,
  kAmbientFlowV1 = 2,
  kKineticPerformanceV1 = 3,
  kPercussionV1 = 4,
  kOrientationV1 = 5,
};

// Stable operator-facing identities. Unknown strings do not change `out`.
const char *mapping_profile_name(MappingProfile profile) noexcept;
const char *mapping_profile_slug(MappingProfile profile) noexcept;
bool parse_mapping_profile(const char *text, MappingProfile &out) noexcept;

struct MappingConfig {
  MappingProfile profile{MappingProfile::kBalancedV1};
  float level_gain{72.0F};
  float translation_full_scale_g{0.22F};
  float rotation_full_scale_dps{120.0F};
  float shake_full_scale_g_per_s{18.0F};
  float translation_band_gain{1.00F};
  float rotation_band_gain{0.95F};
  float shake_band_gain{0.90F};
  float impact_band_gain{1.00F};
  float shake_to_impact_crossfeed{0.20F};
  float orientation_bias_strength{0.65F};
  float quiet_major_peak_hz{1.0F};

  // Kinetic profiles only. Balanced-v1 retains its accepted constants/semantics.
  // Config construction clamps finite values and replaces non-finite values
  // with these defaults, before any value enters the steady-state DSP path.
  float sensitivity{1.0F};      // 0.25..4: motion excitation scale.
  float output_gain{1.0F};      // 0..2: synthetic level/spectrum gain; 0 mutes.
  float response{1.0F};         // 0.25..4: larger is faster attack/release.
  float spectral_motion{0.70F}; // 0..1: spectral sweep/tilt depth.
};

class SyntheticAudioMapper {
public:
  explicit SyntheticAudioMapper(MappingConfig config = {});

  void reset();
  void set_config(const MappingConfig &config);
  const MappingConfig &config() const;
  protocol::SyntheticAudioFrame map(const motion::MotionFeatures &features);

private:
  protocol::SyntheticAudioFrame map_kinetic(const motion::MotionFeatures &features);
  void clear_kinetic_envelopes();

  MappingConfig config_{};
  protocol::SyntheticAudioFrame last_frame_{};
  bool previous_impact_{false};
  std::array<float, 4> voices_{};
  std::array<float, 16> band_envelopes_{};
  float level_envelope_{0.0F};
  float spectral_position_{5.0F};
  float sweep_phase_{0.0F};
  std::uint64_t last_timestamp_us_{0U};
  std::uint64_t last_peak_us_{0U};
  std::uint32_t last_gesture_sequence_{0U};
  std::uint32_t last_impact_sequence_{0U};
  std::uint32_t last_cycle_sequence_{0U};
  std::uint32_t last_gap_sequence_{0U};
  bool temporal_initialized_{false};
  bool temporal_suspended_{false};
  bool peak_seen_{false};
};

float spectral_magnitude(const protocol::SyntheticAudioFrame &frame) noexcept;
float spectral_major_peak(const protocol::SyntheticAudioFrame &frame,
                          float quiet_value_hz) noexcept;

} // namespace wledimuudp::mapping
