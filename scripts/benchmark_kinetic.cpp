// Standalone, network-free qualification of the shared firmware/evaluator core.
// Host timings are measurements of this build/host, never ESP32 timing claims.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/instrument_pipeline.hpp>

#include "../test/fixtures/kinetic_traces.hpp"

namespace {

using wledimuudp::firmware::InstrumentPipeline;
using wledimuudp::mapping::MappingConfig;
using wledimuudp::mapping::MappingProfile;
using wledimuudp::motion::ImuSample;
using wledimuudp::motion::KineticMotionConfig;
using wledimuudp::motion::KineticMotionExtractor;
using wledimuudp::motion::MotionCalibration;
using wledimuudp::motion::MotionFeatures;
using wledimuudp::protocol::SyntheticAudioFrame;
using wledimuudp::test_fixture::KineticTraceKind;

constexpr std::array<MappingProfile, 5> kProfiles{
    MappingProfile::kBalancedV1, MappingProfile::kAmbientFlowV1,
    MappingProfile::kKineticPerformanceV1, MappingProfile::kPercussionV1,
    MappingProfile::kOrientationV1};
constexpr std::array<std::uint16_t, 4> kRates{1U, 10U, 25U, 50U};
constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
constexpr float kPi = 3.14159265358979323846F;

void require(const bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

std::string hex_hash(const std::uint64_t value) {
  std::ostringstream result;
  result << std::hex << std::setfill('0') << std::setw(16) << value;
  return result.str();
}

void hash_packet(std::uint64_t &hash, const wledimuudp::protocol::AudioSyncV2Packet &packet) {
  for (const auto byte : packet) {
    hash = (hash ^ byte) * kFnvPrime;
  }
}

MappingConfig mapping_config(const MappingProfile profile) {
  MappingConfig config{};
  config.profile = profile;
  return config;
}

bool finite_features(const MotionFeatures &f) {
  const std::array<float, 31> values{f.gravity_g.x,
                                     f.gravity_g.y,
                                     f.gravity_g.z,
                                     f.gravity_magnitude_g,
                                     f.gravity_confidence,
                                     f.linear_accel_g.x,
                                     f.linear_accel_g.y,
                                     f.linear_accel_g.z,
                                     f.linear_accel_magnitude_g,
                                     f.jerk_g_per_s,
                                     f.gyro_dps.x,
                                     f.gyro_dps.y,
                                     f.gyro_dps.z,
                                     f.angular_speed_dps,
                                     f.orientation.x,
                                     f.orientation.y,
                                     f.orientation.z,
                                     f.motion_energy_instant,
                                     f.motion_energy_smoothed,
                                     f.stillness_confidence,
                                     f.roll_deg,
                                     f.pitch_deg,
                                     f.rotational_energy_dps2,
                                     f.angular_accel_dps2,
                                     f.impact_strength,
                                     f.oscillation_hz,
                                     f.oscillation_confidence,
                                     f.oscillation_phase,
                                     f.activity_envelope,
                                     f.stationary_duration_s,
                                     f.gesture_strength};
  return std::all_of(values.begin(), values.end(), [](const float x) { return std::isfinite(x); });
}

struct ReplayResult {
  std::uint64_t samples{0U};
  std::uint64_t packets{0U};
  std::uint64_t invalid_samples{0U};
  std::uint64_t peaks{0U};
  std::uint64_t hash{kFnvOffset};
  std::uint64_t previous_packet_us{0U};
  std::uint64_t minimum_spacing_us{std::numeric_limits<std::uint64_t>::max()};
  float maximum_raw{0.0F};
  float maximum_smoothed{0.0F};
  float maximum_magnitude{0.0F};
  std::uint16_t maximum_band{0U};
  float maximum_motion_energy{0.0F};
  float maximum_rotational_proxy{0.0F};
  MotionFeatures last{};
};

void observe_packet(ReplayResult &result, const SyntheticAudioFrame &frame,
                    const std::uint64_t timestamp_us, const std::uint64_t minimum_period_us) {
  require(std::isfinite(frame.sample_raw) && frame.sample_raw >= 0.0F && frame.sample_raw <= 255.0F,
          "raw level is not finite/bounded");
  require(std::isfinite(frame.sample_smoothed) && frame.sample_smoothed >= 0.0F &&
              frame.sample_smoothed <= 255.0F,
          "smoothed level is not finite/bounded");
  require(std::isfinite(frame.magnitude) && frame.magnitude >= 0.0F && frame.magnitude <= 254.0F,
          "synthetic magnitude is not finite/bounded");
  require(std::isfinite(frame.major_peak) && frame.major_peak >= 1.0F &&
              frame.major_peak <= 22050.0F,
          "synthetic major peak is not finite/bounded");
  for (const auto band : frame.bands) {
    require(band <= 254U, "spectrum exceeds stock-WLED band range");
    result.maximum_band = std::max(result.maximum_band, band);
  }
  const auto packet = wledimuudp::protocol::encode_audio_sync_v2(frame);
  require(packet.size() == 44U, "canonical packet size changed");
  for (const auto offset : {6U, 7U, 17U, 34U, 35U}) {
    require(packet[offset] == 0U, "reserved packet byte is nonzero");
  }
  require(wledimuudp::protocol::decode_audio_sync_v2(packet).ok(), "canonical packet rejected");
  if (result.packets != 0U) {
    require(timestamp_us >= result.previous_packet_us + minimum_period_us,
            "generation violated its minimum packet spacing");
    result.minimum_spacing_us =
        std::min(result.minimum_spacing_us, timestamp_us - result.previous_packet_us);
  }
  result.previous_packet_us = timestamp_us;
  ++result.packets;
  result.peaks += frame.sample_peak ? 1U : 0U;
  result.maximum_raw = std::max(result.maximum_raw, frame.sample_raw);
  result.maximum_smoothed = std::max(result.maximum_smoothed, frame.sample_smoothed);
  result.maximum_magnitude = std::max(result.maximum_magnitude, frame.magnitude);
  hash_packet(result.hash, packet);
}

void process(InstrumentPipeline &pipeline, ReplayResult &result, const ImuSample &sample,
             const std::uint64_t clock_us) {
  const auto features = pipeline.process(sample);
  require(finite_features(features), "nonfinite feature state");
  ++result.samples;
  result.invalid_samples += features.input_valid ? 0U : 1U;
  result.maximum_motion_energy =
      std::max(result.maximum_motion_energy, features.motion_energy_instant);
  result.maximum_rotational_proxy =
      std::max(result.maximum_rotational_proxy, features.rotational_energy_dps2);
  result.last = features;
  SyntheticAudioFrame frame{};
  if (pipeline.generate(clock_us, frame)) {
    require(features.input_valid, "invalid sample generated a packet");
    observe_packet(result, frame, clock_us, pipeline.packet_period_us());
    require(!pipeline.generate(clock_us, frame), "duplicate polling generated a packet burst");
  }
}

ReplayResult replay_fixture(const MappingProfile profile, const std::uint16_t rate,
                            const KineticTraceKind kind) {
  InstrumentPipeline pipeline(mapping_config(profile), rate);
  wledimuudp::firmware::StartupCalibration startup;
  MotionCalibration calibration{};
  ReplayResult result{};
  bool calibrated = false;
  const std::uint64_t duration = kind == KineticTraceKind::kBiasDrift ? 30000000U : 8000000U;
  for (std::uint64_t index = 0U; index < duration / 5000U; ++index) {
    const auto sample = wledimuudp::test_fixture::kinetic_trace_sample(kind, index);
    if (!calibrated) {
      startup.add(sample);
      if (startup.ready()) {
        require(startup.finalize(calibration) == wledimuudp::firmware::CalibrationResult::kAccepted,
                "analytic fixture quiet lead-in failed startup qualification");
        pipeline.set_calibration(calibration);
        calibrated = true;
      }
      continue;
    }
    process(pipeline, result, sample, sample.timestamp_us);
  }
  require(calibrated && result.packets > 0U, "fixture produced no qualified packets");
  require(result.last.still, "fixture did not recover to stillness");
  require(!result.last.impact, "fixture retained a stale impact");
  return result;
}

float deterministic_noise(std::uint32_t &state) {
  state = state * 1664525U + 1013904223U;
  return static_cast<float>((state >> 8U) & 65535U) / 32767.5F - 1.0F;
}

ReplayResult replay_disturbances(const MappingProfile profile, const std::uint16_t rate,
                                 const unsigned duration_s) {
  InstrumentPipeline pipeline(mapping_config(profile), rate);
  ReplayResult result{};
  std::uint32_t state = 0x4b494e32U;
  std::uint64_t clock = 1000U;
  const std::uint64_t count = static_cast<std::uint64_t>(duration_s) * 200U;
  for (std::uint64_t i = 0U; i < count; ++i) {
    clock += i % 10007U == 0U ? 500000U : (i % 2U == 0U ? 4000U : 6000U);
    ImuSample sample{clock,
                     {2.0F * deterministic_noise(state), 2.0F * deterministic_noise(state),
                      1.0F + 2.0F * deterministic_noise(state)},
                     {400.0F * deterministic_noise(state), 400.0F * deterministic_noise(state),
                      400.0F * deterministic_noise(state)},
                     true};
    if (i % 4096U == 11U) {
      sample.accel_g.x = std::numeric_limits<float>::quiet_NaN();
    } else if (i % 9973U == 17U) {
      sample.accel_g.x = 1000.0F;
    } else if (i % 3079U == 13U) {
      sample.valid = false;
    } else if (i % 8191U == 19U) {
      sample.timestamp_us -= 7000U;
    }
    process(pipeline, result, sample, clock);
  }
  clock += 500000U;
  for (unsigned i = 0U; i < 2000U; ++i) {
    clock += 5000U;
    process(pipeline, result, {clock, {0.0F, 0.0F, 1.0F}, {}, true}, clock);
  }
  require(result.invalid_samples > 0U, "disturbance rejection was not exercised");
  require(result.last.still, "disturbance stream did not recover to stillness");
  require(result.last.motion_energy_smoothed < 0.001F, "disturbance energy did not decay");
  require(!result.last.impact, "disturbance stream retained impact");
  SyntheticAudioFrame stale{};
  require(!pipeline.generate(clock + 2000000U, stale), "stale sensor state generated a packet");
  return result;
}

void require_repeat(const ReplayResult &a, const ReplayResult &b) {
  require(a.hash == b.hash && a.packets == b.packets && a.peaks == b.peaks &&
              a.invalid_samples == b.invalid_samples,
          "identical sensor replay changed packet bytes or counts");
}

void print_replay(const char *fixture, const MappingProfile profile, const std::uint16_t rate,
                  const ReplayResult &r) {
  std::cout << "{\"fixture\":\"" << fixture << "\",\"profile\":\""
            << wledimuudp::mapping::mapping_profile_slug(profile) << "\",\"rate_hz\":" << rate
            << ",\"samples\":" << r.samples << ",\"packets\":" << r.packets
            << ",\"invalid_samples\":" << r.invalid_samples << ",\"peaks\":" << r.peaks
            << ",\"fnv1a64\":\"" << hex_hash(r.hash)
            << "\",\"minimum_spacing_us\":" << (r.packets > 1U ? r.minimum_spacing_us : 0U)
            << ",\"maximum_raw\":" << r.maximum_raw
            << ",\"maximum_smoothed\":" << r.maximum_smoothed
            << ",\"maximum_magnitude\":" << r.maximum_magnitude
            << ",\"maximum_band\":" << r.maximum_band
            << ",\"maximum_motion_energy\":" << r.maximum_motion_energy
            << ",\"maximum_rotational_proxy\":" << r.maximum_rotational_proxy << '}';
}

struct BiasResult {
  std::uint64_t samples{0U};
  std::uint64_t quiet_observations{0U};
  std::uint64_t intentional_spin_samples{0U};
  std::uint64_t adapted_during_spin{0U};
  double adaptive_error_sq{0.0};
  double frozen_error_sq{0.0};
  double maximum_adaptive_error{0.0};
  float maximum_step_dps{0.0F};
  std::uint64_t packet_hash{kFnvOffset};
};

double error_squared(const wledimuudp::motion::Vec3 &a, const wledimuudp::motion::Vec3 &b) {
  const double x = static_cast<double>(a.x) - b.x;
  const double y = static_cast<double>(a.y) - b.y;
  const double z = static_cast<double>(a.z) - b.z;
  return x * x + y * y + z * z;
}

BiasResult qualify_adaptation(const unsigned duration_s) {
  MotionCalibration initial{};
  initial.gyro_bias_dps.y = 0.12F;
  InstrumentPipeline pipeline(mapping_config(MappingProfile::kKineticPerformanceV1), 50U);
  pipeline.set_calibration(initial);
  KineticMotionConfig disabled{};
  disabled.adaptive_calibration = false;
  KineticMotionExtractor frozen(disabled, initial);
  BiasResult result{};
  auto previous_bias = initial.gyro_bias_dps;
  for (std::uint64_t i = 0U; i < static_cast<std::uint64_t>(duration_s) * 200U; ++i) {
    const float t = static_cast<float>(i) * 0.005F;
    const wledimuudp::motion::Vec3 true_bias{0.16F * std::sin(2.0F * kPi * t / 900.0F),
                                             0.12F * std::cos(2.0F * kPi * t / 1200.0F),
                                             0.10F * std::sin(2.0F * kPi * t / 750.0F)};
    const float interval = std::fmod(t, 300.0F);
    const bool intentional_spin = interval >= 240.0F && interval < 250.0F;
    const ImuSample sample{
        (i + 1U) * 5000U,
        {0.0F, 0.0F, 1.0F},
        {true_bias.x, true_bias.y, true_bias.z + (intentional_spin ? 1.0F : 0.0F)},
        true};
    const auto features = pipeline.process(sample);
    frozen.process(sample);
    require(finite_features(features), "long-horizon calibration produced nonfinite features");
    const auto estimate = pipeline.calibration().gyro_bias_dps;
    const float step =
        std::max({std::fabs(estimate.x - previous_bias.x), std::fabs(estimate.y - previous_bias.y),
                  std::fabs(estimate.z - previous_bias.z)});
    result.maximum_step_dps = std::max(result.maximum_step_dps, step);
    require(step <= 0.000101F, "adaptive bias exceeded its rate ceiling");
    require(std::fabs(estimate.x - initial.gyro_bias_dps.x) <= 0.75001F &&
                std::fabs(estimate.y - initial.gyro_bias_dps.y) <= 0.75001F &&
                std::fabs(estimate.z - initial.gyro_bias_dps.z) <= 0.75001F,
            "adaptive bias exceeded its baseline bounds");
    previous_bias = estimate;
    if (intentional_spin) {
      ++result.intentional_spin_samples;
      result.adapted_during_spin += features.adaptive_calibration_active ? 1U : 0U;
    } else if (t >= 120.0F) {
      const double adaptive_error = error_squared(estimate, true_bias);
      result.adaptive_error_sq += adaptive_error;
      result.frozen_error_sq += error_squared(frozen.calibration().gyro_bias_dps, true_bias);
      result.maximum_adaptive_error =
          std::max(result.maximum_adaptive_error, std::sqrt(adaptive_error));
      ++result.quiet_observations;
    }
    SyntheticAudioFrame frame{};
    if (pipeline.generate(sample.timestamp_us, frame)) {
      hash_packet(result.packet_hash, wledimuudp::protocol::encode_audio_sync_v2(frame));
    }
    ++result.samples;
  }
  require(result.quiet_observations > 0U, "calibration experiment too short");
  require(result.adapted_during_spin == 0U, "intentional slow rotation was learned as bias");
  require(result.adaptive_error_sq < result.frozen_error_sq * 0.25,
          "adaptation did not improve the matched frozen-bias control");
  return result;
}

struct TimingResult {
  double minimum_us{0.0};
  double median_us{0.0};
  double maximum_us{0.0};
  std::uint64_t hash{kFnvOffset};
};

TimingResult measure_cost(const MappingProfile profile, const std::uint16_t rate,
                          const unsigned samples, const unsigned trials) {
  const auto base =
      wledimuudp::test_fixture::make_kinetic_trace(KineticTraceKind::kMotionThenStill);
  std::vector<double> elapsed;
  TimingResult result{};
  for (unsigned trial = 0U; trial < trials; ++trial) {
    InstrumentPipeline pipeline(mapping_config(profile), rate);
    std::uint64_t hash = kFnvOffset;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0U; i < samples; ++i) {
      auto sample = base[i % base.size()];
      sample.timestamp_us = (static_cast<std::uint64_t>(i) + 1U) * 5000U;
      pipeline.process(sample);
      SyntheticAudioFrame frame{};
      if (pipeline.generate(sample.timestamp_us, frame)) {
        hash_packet(hash, wledimuudp::protocol::encode_audio_sync_v2(frame));
      }
    }
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    elapsed.push_back(seconds * 1.0e6 / samples);
    if (trial == 0U) {
      result.hash = hash;
    } else {
      require(result.hash == hash, "timing repeats changed packet output");
    }
  }
  std::sort(elapsed.begin(), elapsed.end());
  result.minimum_us = elapsed.front();
  result.median_us = elapsed[elapsed.size() / 2U];
  result.maximum_us = elapsed.back();
  return result;
}

unsigned parse_bounded(const char *text, const unsigned low, const unsigned high) {
  char *end = nullptr;
  const auto value = std::strtoul(text, &end, 10);
  require(end != text && *end == '\0' && value >= low && value <= high, "invalid numeric argument");
  return static_cast<unsigned>(value);
}

} // namespace

int main(const int argc, const char *const argv[]) {
  std::string context = "initialization";
  try {
    unsigned long_seconds = 7200U;
    unsigned disturbance_seconds = 600U;
    unsigned timing_samples = 100000U;
    unsigned timing_trials = 5U;
    for (int index = 1; index < argc; index += 2) {
      require(index + 1 < argc, "options require values");
      const std::string option = argv[index];
      if (option == "--long-seconds") {
        long_seconds = parse_bounded(argv[index + 1], 300U, 86400U);
      } else if (option == "--disturbance-seconds") {
        disturbance_seconds = parse_bounded(argv[index + 1], 10U, 3600U);
      } else if (option == "--timing-samples") {
        timing_samples = parse_bounded(argv[index + 1], 10000U, 1000000U);
      } else if (option == "--timing-trials") {
        timing_trials = parse_bounded(argv[index + 1], 1U, 11U);
      } else {
        throw std::runtime_error("unknown option");
      }
    }
    std::cout << std::setprecision(9);
    std::cout
        << "{\"schema\":\"wledimuudp.kinetic-qualification.v1\","
           "\"evidence\":\"synthetic-host-only\",\"compiler\":\""
        << __VERSION__ << "\",\"pipeline_bytes\":" << sizeof(InstrumentPipeline)
        << ",\"kinetic_extractor_bytes\":" << sizeof(KineticMotionExtractor)
        << ",\"hash_kind\":\"FNV-1a64 over canonical44-byte packets, same-build replay only\","
           "\"cases\":[";
    bool first = true;
    for (const auto profile : kProfiles) {
      for (const auto rate : kRates) {
        for (unsigned fixture = 0U; fixture < wledimuudp::test_fixture::kKineticTraceNames.size();
             ++fixture) {
          const auto kind = static_cast<KineticTraceKind>(fixture);
          context = std::string(wledimuudp::mapping::mapping_profile_slug(profile)) + "/" +
                    std::to_string(rate) + "Hz/" +
                    wledimuudp::test_fixture::kKineticTraceNames[fixture];
          const auto result = replay_fixture(profile, rate, kind);
          require_repeat(result, replay_fixture(profile, rate, kind));
          if (!first) {
            std::cout << ',';
          }
          first = false;
          print_replay(wledimuudp::test_fixture::kKineticTraceNames[fixture], profile, rate,
                       result);
        }
        context = std::string(wledimuudp::mapping::mapping_profile_slug(profile)) + "/" +
                  std::to_string(rate) + "Hz/adversarial-disturbance";
        const auto disturbances = replay_disturbances(profile, rate, disturbance_seconds);
        require_repeat(disturbances, replay_disturbances(profile, rate, disturbance_seconds));
        std::cout << ',';
        print_replay("bounded-adversarial-disturbance", profile, rate, disturbances);
      }
    }
    context = "long-horizon-adaptive-calibration";
    const auto bias = qualify_adaptation(long_seconds);
    std::cout << "],\"adaptive_calibration\":{\"synthetic_duration_s\":" << long_seconds
              << ",\"samples\":" << bias.samples
              << ",\"quiet_observations\":" << bias.quiet_observations
              << ",\"intentional_spin_samples\":" << bias.intentional_spin_samples
              << ",\"adapted_during_spin\":" << bias.adapted_during_spin
              << ",\"adaptive_vector_rmse_dps\":"
              << std::sqrt(bias.adaptive_error_sq / bias.quiet_observations)
              << ",\"frozen_vector_rmse_dps\":"
              << std::sqrt(bias.frozen_error_sq / bias.quiet_observations)
              << ",\"maximum_adaptive_vector_error_dps\":" << bias.maximum_adaptive_error
              << ",\"maximum_bias_step_dps\":" << bias.maximum_step_dps << ",\"fnv1a64\":\""
              << hex_hash(bias.packet_hash)
              << "\"},\"host_timing\":{\"method\":\"steady_clock elapsed; process both extractors,"
                 " generation gate, mapper, canonical encoder and packet hash; no network\","
                 "\"sensor_hz\":200,\"samples_per_trial\":"
              << timing_samples << ",\"trials\":" << timing_trials << ",\"cases\":[";
    first = true;
    for (const auto profile : kProfiles) {
      for (const auto rate : kRates) {
        context = std::string(wledimuudp::mapping::mapping_profile_slug(profile)) + "/" +
                  std::to_string(rate) + "Hz/host-timing";
        const auto timing = measure_cost(profile, rate, timing_samples, timing_trials);
        if (!first) {
          std::cout << ',';
        }
        first = false;
        std::cout << "{\"profile\":\"" << wledimuudp::mapping::mapping_profile_slug(profile)
                  << "\",\"rate_hz\":" << rate << ",\"minimum_us_per_sample\":" << timing.minimum_us
                  << ",\"median_us_per_sample\":" << timing.median_us
                  << ",\"maximum_us_per_sample\":" << timing.maximum_us << ",\"fnv1a64\":\""
                  << hex_hash(timing.hash) << "\"}";
      }
    }
    std::cout << "]},\"status\":\"pass\"}\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Kinetic qualification failed [" << context << "]: " << error.what() << '\n';
    return 1;
  }
}
