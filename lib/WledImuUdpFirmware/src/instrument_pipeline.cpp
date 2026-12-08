#include <wledimuudp/instrument_pipeline.hpp>

#include <algorithm>

namespace wledimuudp::firmware {
namespace {

std::uint64_t period_for_rate(const std::uint16_t rate_hz) {
  const auto rate = std::clamp<std::uint16_t>(rate_hz, 1U, 50U);
  return (1000000ULL + rate - 1U) / rate;
}

} // namespace

InstrumentPipeline::InstrumentPipeline(mapping::MappingConfig config,
                                       const std::uint16_t packet_rate_hz)
    : mapper_(config), generation_gate_(period_for_rate(packet_rate_hz)) {}

bool InstrumentPipeline::uses_kinetic_motion() const {
  return mapper_.config().profile != mapping::MappingProfile::kBalancedV1;
}

void InstrumentPipeline::reset() {
  legacy_motion_.reset();
  kinetic_motion_.reset();
  mapper_.reset();
  generation_gate_.reset();
  features_ = {};
}

void InstrumentPipeline::set_calibration(const motion::MotionCalibration &calibration) {
  legacy_motion_.set_calibration(calibration);
  kinetic_motion_.set_calibration(calibration);
  reset();
}

void InstrumentPipeline::set_mapping_config(const mapping::MappingConfig &config) {
  mapper_.set_config(config);
  // Keep cadence armed across changes so repeated selection cannot flood UDP.
  legacy_motion_.reset();
  kinetic_motion_.reset();
  features_ = {};
}

motion::MotionFeatures InstrumentPipeline::process(const motion::ImuSample &sample) {
  features_ = uses_kinetic_motion() ? kinetic_motion_.process(sample) : legacy_motion_.process(sample);
  return features_;
}

bool InstrumentPipeline::generate(const std::uint64_t now_us,
                                  protocol::SyntheticAudioFrame &frame) {
  frame = {};
  if (!generation_gate_.due(now_us)) {
    return false;
  }
  if (!features_.input_valid || now_us < features_.timestamp_us ||
      now_us - features_.timestamp_us > kMaximumFeatureAgeUs) {
    return false;
  }
  frame = mapper_.map(features_);
  return true;
}

const motion::MotionFeatures &InstrumentPipeline::features() const {
  return features_;
}

const mapping::MappingConfig &InstrumentPipeline::mapping_config() const {
  return mapper_.config();
}

const motion::MotionCalibration &InstrumentPipeline::calibration() const {
  return uses_kinetic_motion() ? kinetic_motion_.calibration() : legacy_motion_.calibration();
}

std::uint64_t InstrumentPipeline::packet_period_us() const {
  return generation_gate_.period_us();
}

} // namespace wledimuudp::firmware
