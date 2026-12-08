#pragma once

#include <cstdint>

#include <wledimuudp/firmware_support.hpp>
#include <wledimuudp/kinetic_motion.hpp>
#include <wledimuudp/synthetic_audio_mapper.hpp>

namespace wledimuudp::firmware {

// The real sender and native evaluator share processing and cadence.
// Network state never controls signal progression.
class InstrumentPipeline {
public:
  explicit InstrumentPipeline(mapping::MappingConfig config = {},
                              std::uint16_t packet_rate_hz = 50U);
  void reset();
  void set_calibration(const motion::MotionCalibration &calibration);
  void set_mapping_config(const mapping::MappingConfig &config);
  motion::MotionFeatures process(const motion::ImuSample &sample);
  bool generate(std::uint64_t now_us, protocol::SyntheticAudioFrame &frame);
  const motion::MotionFeatures &features() const;
  const mapping::MappingConfig &mapping_config() const;
  const motion::MotionCalibration &calibration() const;
  std::uint64_t packet_period_us() const;
  static constexpr std::uint64_t kMaximumFeatureAgeUs = 100000U;

private:
  bool uses_kinetic_motion() const;
  motion::MotionFeatureExtractor legacy_motion_{};
  motion::KineticMotionExtractor kinetic_motion_{};
  mapping::SyntheticAudioMapper mapper_;
  FixedRateGate generation_gate_;
  motion::MotionFeatures features_{};
};

} // namespace wledimuudp::firmware
