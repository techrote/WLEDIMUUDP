#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/firmware_support.hpp>
#include <wledimuudp/instrument_pipeline.hpp>
#include <wledimuudp/kinetic_motion.hpp>
#include <wledimuudp/synthetic_audio_mapper.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using wledimuudp::firmware::CalibrationResult;
using wledimuudp::firmware::InstrumentPipeline;
using wledimuudp::firmware::StartupCalibration;
using wledimuudp::mapping::MappingConfig;
using wledimuudp::mapping::MappingProfile;
using wledimuudp::motion::ImuSample;
using wledimuudp::motion::MotionCalibration;
using wledimuudp::motion::MotionFeatures;
using wledimuudp::motion::Vec3;
using wledimuudp::protocol::AudioSyncV2Packet;
using wledimuudp::protocol::SyntheticAudioFrame;

constexpr std::string_view kCsvHeader = "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid";
constexpr std::size_t kMaximumSamples = 30000U;
constexpr std::size_t kMaximumLineBytes = 512U;
constexpr std::size_t kMaximumComments = 256U;
constexpr std::uint64_t kMaximumDurationUs = 120000000U;
constexpr std::uint64_t kMaximumTimestampUs = 9007199254740991ULL;

struct Options {
  MappingConfig mapping{};
  std::uint16_t rate_hz{50U};
  std::string input_path;
  std::string source{"unknown"};
  std::string calibration_mode{"startup"};
  MotionCalibration calibration{};
  std::uint64_t outage_start_us{0U};
  std::uint64_t outage_end_us{0U};
  bool describe{false};
  bool help{false};
};

bool parse_uint(std::string_view text, std::uint64_t maximum, std::uint64_t &out) {
  if (text.empty()) {
    return false;
  }
  std::uint64_t parsed = 0U;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || parsed > maximum) {
    return false;
  }
  out = parsed;
  return true;
}

bool parse_float(std::string_view text, float minimum, float maximum, float &out) {
  if (text.empty() || text.size() > 48U) {
    return false;
  }
  std::istringstream input{std::string(text)};
  input.imbue(std::locale::classic());
  float parsed = 0.0F;
  input >> std::noskipws >> parsed;
  if (!input || input.peek() != std::char_traits<char>::eof() || !std::isfinite(parsed) ||
      parsed < minimum || parsed > maximum) {
    return false;
  }
  out = parsed;
  return true;
}

template <std::size_t N>
bool split_fields(std::string_view text, std::array<std::string_view, N> &fields) {
  std::size_t start = 0U;
  for (std::size_t index = 0U; index < N; ++index) {
    const auto comma = text.find(',', start);
    const bool last = index + 1U == N;
    if ((!last && comma == std::string_view::npos) || (last && comma != std::string_view::npos)) {
      return false;
    }
    fields[index] = text.substr(start, last ? text.size() - start : comma - start);
    if (fields[index].empty()) {
      return false;
    }
    if (!last) {
      start = comma + 1U;
    }
  }
  return true;
}

bool parse_calibration(std::string_view text, MotionCalibration &out) {
  std::array<std::string_view, 6U> fields{};
  return split_fields(text, fields) && parse_float(fields[0], -10.0F, 10.0F, out.gyro_bias_dps.x) &&
         parse_float(fields[1], -10.0F, 10.0F, out.gyro_bias_dps.y) &&
         parse_float(fields[2], -10.0F, 10.0F, out.gyro_bias_dps.z) &&
         parse_float(fields[3], 0.5F, 1.5F, out.gravity_reference_g) &&
         parse_float(fields[4], 0.0F, 1.0F, out.accel_noise_floor_g) &&
         parse_float(fields[5], 0.0F, 10.0F, out.gyro_noise_floor_dps);
}

bool parse_options(int argc, const char *argv[], Options &out, std::string &error) {
  if (argc < 2) {
    out.help = true;
    return true;
  }
  const std::string_view command(argv[1]);
  if (command == "--help" || command == "help") {
    out.help = true;
    return argc == 2;
  }
  if (command == "--describe") {
    out.describe = true;
    return argc == 2;
  }
  if (command != "replay") {
    error = "expected replay or --describe";
    return false;
  }
  std::vector<std::string_view> seen;
  bool explicit_calibration = false;
  bool provided_calibration = false;
  for (int index = 2; index < argc; ++index) {
    const std::string_view flag(argv[index]);
    if (index + 1 >= argc) {
      error = "missing option value";
      return false;
    }
    for (const auto previous : seen) {
      if (previous == flag) {
        error = "duplicate option";
        return false;
      }
    }
    seen.push_back(flag);
    const std::string_view value(argv[++index]);
    bool valid = false;
    if (flag == "--profile") {
      valid = wledimuudp::mapping::parse_mapping_profile(argv[index], out.mapping.profile);
    } else if (flag == "--rate") {
      std::uint64_t rate = 0U;
      valid = parse_uint(value, 50U, rate) && rate >= 1U;
      out.rate_hz = static_cast<std::uint16_t>(rate);
    } else if (flag == "--sensitivity") {
      valid = parse_float(value, 0.25F, 4.0F, out.mapping.sensitivity);
    } else if (flag == "--gain") {
      valid = parse_float(value, 0.0F, 2.0F, out.mapping.output_gain);
    } else if (flag == "--response") {
      valid = parse_float(value, 0.25F, 4.0F, out.mapping.response);
    } else if (flag == "--spectral-motion") {
      valid = parse_float(value, 0.0F, 1.0F, out.mapping.spectral_motion);
    } else if (flag == "--input") {
      out.input_path = value;
      valid = !value.empty();
    } else if (flag == "--source") {
      valid = value == "synthetic" || value == "captured" || value == "unknown";
      out.source = value;
    } else if (flag == "--calibration") {
      valid = value == "startup" || value == "reference";
      out.calibration_mode = value;
      explicit_calibration = true;
    } else if (flag == "--calibration-values") {
      valid = parse_calibration(value, out.calibration);
      provided_calibration = true;
    } else if (flag == "--outage-start-us") {
      valid = parse_uint(value, kMaximumDurationUs, out.outage_start_us);
    } else if (flag == "--outage-end-us") {
      valid = parse_uint(value, kMaximumDurationUs, out.outage_end_us);
    }
    if (!valid) {
      error = "unknown option or invalid value for " + std::string(flag);
      return false;
    }
  }
  if (provided_calibration && explicit_calibration) {
    error = "choose calibration mode or provided calibration, not both";
    return false;
  }
  if (provided_calibration) {
    out.calibration_mode = "provided";
  }
  if ((out.outage_end_us == 0U && out.outage_start_us != 0U) ||
      (out.outage_end_us != 0U && out.outage_start_us >= out.outage_end_us)) {
    error = "outage must have 0 <= start < end <= 120 seconds";
    return false;
  }
  return true;
}

enum class ReadLine { kLine, kEnd, kTooLong };

ReadLine read_bounded_line(std::istream &input, std::string &line) {
  line.clear();
  char value = '\0';
  while (input.get(value)) {
    if (value == '\n') {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      return ReadLine::kLine;
    }
    if (line.size() >= kMaximumLineBytes) {
      return ReadLine::kTooLong;
    }
    line.push_back(value);
  }
  if (!line.empty()) {
    if (line.back() == '\r') {
      line.pop_back();
    }
    return ReadLine::kLine;
  }
  return ReadLine::kEnd;
}

bool load_trace(std::istream &input, std::vector<ImuSample> &samples, std::string &error) {
  bool have_header = false;
  std::size_t comments = 0U;
  std::size_t line_number = 0U;
  std::string line;
  for (;;) {
    const auto state = read_bounded_line(input, line);
    if (state == ReadLine::kEnd) {
      break;
    }
    ++line_number;
    const auto fail = [&error, line_number](const char *reason) {
      error = "CSV line " + std::to_string(line_number) + ": " + reason;
      return false;
    };
    if (state == ReadLine::kTooLong) {
      return fail("line exceeds 512 bytes");
    }
    if (line.empty() || line.front() == '#') {
      if (++comments > kMaximumComments) {
        return fail("too many blank/comment lines");
      }
      continue;
    }
    if (!have_header) {
      if (line != kCsvHeader) {
        return fail("expected timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid");
      }
      have_header = true;
      continue;
    }
    if (samples.size() >= kMaximumSamples) {
      return fail("trace exceeds 30000 samples");
    }
    std::array<std::string_view, 8U> fields{};
    ImuSample sample{};
    if (!split_fields(line, fields) ||
        !parse_uint(fields[0], kMaximumTimestampUs, sample.timestamp_us) ||
        !parse_float(fields[1], -32.0F, 32.0F, sample.accel_g.x) ||
        !parse_float(fields[2], -32.0F, 32.0F, sample.accel_g.y) ||
        !parse_float(fields[3], -32.0F, 32.0F, sample.accel_g.z) ||
        !parse_float(fields[4], -4096.0F, 4096.0F, sample.gyro_dps.x) ||
        !parse_float(fields[5], -4096.0F, 4096.0F, sample.gyro_dps.y) ||
        !parse_float(fields[6], -4096.0F, 4096.0F, sample.gyro_dps.z) ||
        (fields[7] != "0" && fields[7] != "1")) {
      return fail("expected eight finite, bounded fields (g, deg/s; valid is 0 or 1)");
    }
    sample.valid = fields[7] == "1";
    if (!samples.empty()) {
      if (sample.timestamp_us <= samples.back().timestamp_us) {
        return fail("timestamps must increase strictly");
      }
      if (sample.timestamp_us - samples.front().timestamp_us > kMaximumDurationUs) {
        return fail("trace duration exceeds 120 seconds");
      }
    }
    samples.push_back(sample);
  }
  if (input.bad()) {
    error = "could not read trace input";
    return false;
  }
  if (!have_header || samples.empty()) {
    error = "trace must contain the CSV header and at least one sample";
    return false;
  }
  return true;
}

void vector_json(const Vec3 &value) {
  std::cout << '[' << value.x << ',' << value.y << ',' << value.z << ']';
}

void calibration_json(const MotionCalibration &value) {
  std::cout << "{\"gyro_bias_dps\":";
  vector_json(value.gyro_bias_dps);
  std::cout << ",\"gravity_reference_g\":" << value.gravity_reference_g
            << ",\"accel_noise_floor_g\":" << value.accel_noise_floor_g
            << ",\"gyro_noise_floor_dps\":" << value.gyro_noise_floor_dps << '}';
}

void config_json(const Options &options) {
  std::cout << "{\"profile\":\""
            << wledimuudp::mapping::mapping_profile_slug(options.mapping.profile)
            << "\",\"sensitivity\":" << options.mapping.sensitivity
            << ",\"gain\":" << options.mapping.output_gain
            << ",\"response\":" << options.mapping.response
            << ",\"spectral_motion\":" << options.mapping.spectral_motion
            << ",\"rate_hz\":" << options.rate_hz << ",\"calibration\":\""
            << options.calibration_mode << "\"}";
}

void features_json(const MotionFeatures &value) {
  std::cout << "{\"timestamp_us\":" << value.timestamp_us
            << ",\"input_valid\":" << value.input_valid << ",\"orientation\":";
  vector_json(value.orientation);
  std::cout << ",\"gravity_g\":";
  vector_json(value.gravity_g);
  std::cout << ",\"linear_accel_g\":";
  vector_json(value.linear_accel_g);
  std::cout << ",\"gyro_dps\":";
  vector_json(value.gyro_dps);
  std::cout << ",\"linear_accel_magnitude_g\":" << value.linear_accel_magnitude_g
            << ",\"jerk_g_per_s\":" << value.jerk_g_per_s
            << ",\"angular_speed_dps\":" << value.angular_speed_dps
            << ",\"gravity_confidence\":" << value.gravity_confidence
            << ",\"energy_instant\":" << value.motion_energy_instant
            << ",\"energy_smoothed\":" << value.motion_energy_smoothed
            << ",\"impact\":" << value.impact << ",\"still\":" << value.still
            << ",\"stillness_confidence\":" << value.stillness_confidence
            << ",\"kinetic_valid\":" << value.kinetic_valid << ",\"roll_deg\":" << value.roll_deg
            << ",\"pitch_deg\":" << value.pitch_deg
            << ",\"rotational_energy_dps2\":" << value.rotational_energy_dps2
            << ",\"angular_accel_dps2\":" << value.angular_accel_dps2
            << ",\"impact_strength\":" << value.impact_strength
            << ",\"impact_sequence\":" << value.impact_sequence
            << ",\"impact_timestamp_us\":" << value.impact_timestamp_us
            << ",\"oscillation_hz\":" << value.oscillation_hz
            << ",\"oscillation_confidence\":" << value.oscillation_confidence
            << ",\"oscillation_phase\":" << value.oscillation_phase
            << ",\"oscillation_cycle_sequence\":" << value.oscillation_cycle_sequence
            << ",\"oscillation_cycle_timestamp_us\":" << value.oscillation_cycle_timestamp_us
            << ",\"activity_envelope\":" << value.activity_envelope
            << ",\"stationary_duration_s\":" << value.stationary_duration_s
            << ",\"adaptive_calibration_active\":" << value.adaptive_calibration_active
            << ",\"timing_gap\":" << value.timing_gap
            << ",\"timing_gap_sequence\":" << value.timing_gap_sequence << ",\"gesture\":\""
            << wledimuudp::motion::motion_gesture_name(value.gesture)
            << "\",\"gesture_event\":" << value.gesture_event
            << ",\"gesture_strength\":" << value.gesture_strength
            << ",\"gesture_sequence\":" << value.gesture_sequence
            << ",\"gesture_timestamp_us\":" << value.gesture_timestamp_us << '}';
}

void packet_json(const AudioSyncV2Packet &packet) {
  // Readouts are decoded from canonical bytes, including encoder sanitisation.
  const auto decoded = wledimuudp::protocol::decode_audio_sync_v2(packet);
  const auto &frame = decoded.frame;
  std::cout << "{\"sampleRaw\":" << frame.sample_raw << ",\"sampleSmth\":" << frame.sample_smoothed
            << ",\"samplePeak\":" << (frame.sample_peak ? 1 : 0)
            << ",\"FFT_Magnitude\":" << frame.magnitude << ",\"FFT_MajorPeak\":" << frame.major_peak
            << ",\"fftResult\":[";
  for (std::size_t index = 0U; index < frame.bands.size(); ++index) {
    if (index != 0U) {
      std::cout << ',';
    }
    std::cout << frame.bands[index];
  }
  std::cout << "],\"hex\":\"" << std::hex << std::setfill('0');
  for (const auto byte : packet) {
    std::cout << std::setw(2) << static_cast<unsigned>(byte);
  }
  std::cout << std::dec << "\",\"bytes\":44,\"valid\":" << decoded.ok() << '}';
}

const char *calibration_result_name(CalibrationResult value) {
  switch (value) {
  case CalibrationResult::kAccepted:
    return "accepted";
  case CalibrationResult::kNotReady:
    return "not-ready";
  case CalibrationResult::kMotionDetected:
    return "motion-detected";
  case CalibrationResult::kAccelTooNoisy:
    return "accel-too-noisy";
  case CalibrationResult::kGyroTooNoisy:
    return "gyro-too-noisy";
  case CalibrationResult::kInvalidCalibration:
    return "invalid";
  }
  return "unknown";
}

void describe() {
  std::cout << "{\"schema\":\"wledimuudp.kinetic-replay.v1\",\"firmware\":\""
            << wledimuudp::firmware::kFirmwareIdentity << "\",\"protocol\":\""
            << wledimuudp::firmware::kProtocolIdentity
            << "\",\"network_emission\":false,\"synthetic_spectrum\":true,"
               "\"packet_bytes\":44,\"max_samples\":30000,\"max_duration_s\":120,\"profiles\":[";
  const std::array<MappingProfile, 5U> profiles{
      MappingProfile::kBalancedV1, MappingProfile::kAmbientFlowV1,
      MappingProfile::kKineticPerformanceV1, MappingProfile::kPercussionV1,
      MappingProfile::kOrientationV1};
  for (std::size_t index = 0U; index < profiles.size(); ++index) {
    if (index != 0U) {
      std::cout << ',';
    }
    std::cout << "{\"slug\":\"" << wledimuudp::mapping::mapping_profile_slug(profiles[index])
              << "\",\"name\":\"" << wledimuudp::mapping::mapping_profile_name(profiles[index])
              << "\"}";
  }
  std::cout << "]}\n";
}

int replay(const Options &options, const std::vector<ImuSample> &samples) {
  InstrumentPipeline pipeline(options.mapping, options.rate_hz);
  StartupCalibration startup;
  bool calibrated = options.calibration_mode != "startup";
  if (calibrated) {
    pipeline.set_calibration(options.calibration);
  }
  const auto origin = samples.front().timestamp_us;
  std::size_t generated = 0U;
  std::size_t eligible = 0U;
  std::size_t invalid_samples = 0U;
  std::size_t calibration_rejections = 0U;
  std::size_t peaks = 0U;
  float maximum_smoothed = 0.0F;
  double total_smoothed = 0.0;
  std::uint64_t previous_frame_us = 0U;
  std::uint64_t minimum_frame_interval_us = std::numeric_limits<std::uint64_t>::max();
  std::uint32_t previous_gesture_sequence = 0U;
  std::uint32_t previous_gap_sequence = 0U;
  bool invalid_span = false;
  ImuSample latest_sample{};
  std::uint64_t next_packet_us = origin;

  std::cout << "{\"type\":\"meta\",\"schema\":\"wledimuudp.kinetic-replay.v1\",\"source\":\""
            << options.source << "\",\"firmware\":\"" << wledimuudp::firmware::kFirmwareIdentity
            << "\",\"protocol\":\"" << wledimuudp::firmware::kProtocolIdentity
            << "\",\"profile_name\":\""
            << wledimuudp::mapping::mapping_profile_name(options.mapping.profile)
            << "\",\"network_emission\":false,\"synthetic_spectrum\":true,\"source_samples\":"
            << samples.size() << ",\"origin_timestamp_us\":" << origin
            << ",\"scheduler\":\"independent-ideal-packet-clock\",\"config\":";
  config_json(options);
  std::cout << ",\"simulated_outage_us\": [" << options.outage_start_us << ','
            << options.outage_end_us << "]}\n";
  if (calibrated) {
    std::cout << "{\"type\":\"event\",\"event\":\"calibration\",\"t_us\":0,\"state\":\""
              << options.calibration_mode << "\",\"calibration\":";
    calibration_json(pipeline.calibration());
    std::cout << "}\n";
  }

  const auto emit_frame = [&](const std::uint64_t packet_timestamp_us) {
    SyntheticAudioFrame frame{};
    if (!pipeline.generate(packet_timestamp_us, frame) || !calibrated) {
      return;
    }
    const auto &features = pipeline.features();
    const auto relative_us = packet_timestamp_us - origin;
    const bool connected = options.outage_end_us == 0U || relative_us < options.outage_start_us ||
                           relative_us >= options.outage_end_us;
    const bool emission_eligible = wledimuudp::firmware::can_emit_packet(
        wledimuudp::firmware::SenderMode::kLive, connected, true, calibrated, features.input_valid);
    eligible += emission_eligible ? 1U : 0U;
    peaks += frame.sample_peak ? 1U : 0U;
    maximum_smoothed = std::max(maximum_smoothed, frame.sample_smoothed);
    total_smoothed += frame.sample_smoothed;
    if (generated != 0U) {
      minimum_frame_interval_us =
          std::min(minimum_frame_interval_us, packet_timestamp_us - previous_frame_us);
    }
    previous_frame_us = packet_timestamp_us;
    std::cout << "{\"type\":\"frame\",\"index\":" << generated++ << ",\"t_us\":" << relative_us
              << ",\"timestamp_us\":" << packet_timestamp_us
              << ",\"emission_eligible\":" << emission_eligible
              << ",\"sensor\":{\"timestamp_us\":" << latest_sample.timestamp_us << ",\"accel_g\":";
    vector_json(latest_sample.accel_g);
    std::cout << ",\"gyro_dps\":";
    vector_json(latest_sample.gyro_dps);
    std::cout << "},\"features\":";
    features_json(features);
    std::cout << ",\"packet\":";
    packet_json(wledimuudp::protocol::encode_audio_sync_v2(frame));
    std::cout << "}\n";
  };

  for (const auto &sample : samples) {
    // Merge two clocks: packet ticks strictly before this sample can only see
    // earlier sensor state. A coincident sample is processed before the packet,
    // matching the sender's service_sensor -> service_sender ordering.
    while (next_packet_us < sample.timestamp_us) {
      emit_frame(next_packet_us);
      next_packet_us += pipeline.packet_period_us();
    }
    latest_sample = sample;
    const auto relative_us = sample.timestamp_us - origin;
    if (!sample.valid) {
      ++invalid_samples;
    }
    if (!calibrated) {
      startup.add(sample);
      if (startup.ready()) {
        MotionCalibration candidate{};
        const auto result = startup.finalize(candidate);
        std::cout << "{\"type\":\"event\",\"event\":\"calibration\",\"t_us\":" << relative_us
                  << ",\"state\":\"" << calibration_result_name(result) << '"';
        if (result == CalibrationResult::kAccepted) {
          pipeline.set_calibration(candidate);
          calibrated = true;
          std::cout << ",\"calibration\":";
          calibration_json(pipeline.calibration());
        } else {
          ++calibration_rejections;
          startup.reset();
        }
        std::cout << "}\n";
      }
    } else {
      const auto features = pipeline.process(sample);
      if (!features.input_valid && !invalid_span) {
        std::cout << "{\"type\":\"event\",\"event\":\"input-invalid\",\"t_us\":" << relative_us
                  << "}\n";
      } else if (features.input_valid && invalid_span) {
        std::cout << "{\"type\":\"event\",\"event\":\"input-recovered\",\"t_us\":" << relative_us
                  << "}\n";
      }
      invalid_span = !features.input_valid;
      if (features.input_valid && features.timing_gap_sequence != previous_gap_sequence) {
        previous_gap_sequence = features.timing_gap_sequence;
        std::cout << "{\"type\":\"event\",\"event\":\"timing-gap\",\"t_us\":" << relative_us
                  << "}\n";
      }
      if (features.gesture_sequence != previous_gesture_sequence && features.input_valid) {
        previous_gesture_sequence = features.gesture_sequence;
        std::cout << "{\"type\":\"event\",\"event\":\"gesture\",\"t_us\":" << relative_us
                  << ",\"name\":\"" << wledimuudp::motion::motion_gesture_name(features.gesture)
                  << "\",\"strength\":" << features.gesture_strength << "}\n";
      }
    }
    if (next_packet_us == sample.timestamp_us) {
      emit_frame(next_packet_us);
      next_packet_us += pipeline.packet_period_us();
    }
  }

  const auto duration = samples.back().timestamp_us - origin;
  std::cout << "{\"type\":\"summary\",\"calibrated\":" << calibrated
            << ",\"source_samples\":" << samples.size() << ",\"duration_us\":" << duration
            << ",\"generated_frames\":" << generated << ",\"eligible_frames\":" << eligible
            << ",\"suppressed_frames\":" << generated - eligible
            << ",\"invalid_samples\":" << invalid_samples
            << ",\"calibration_rejections\":" << calibration_rejections
            << ",\"peak_frames\":" << peaks << ",\"maximum_smoothed\":" << maximum_smoothed
            << ",\"mean_smoothed\":" << (generated == 0U ? 0.0 : total_smoothed / generated)
            << ",\"minimum_frame_interval_us\":"
            << (generated < 2U ? 0U : minimum_frame_interval_us)
            << ",\"packet_period_us\":" << pipeline.packet_period_us()
            << ",\"actual_packets_sent\":0,\"final_calibration\":";
  calibration_json(pipeline.calibration());
  std::cout << "}\n";
  return 0;
}

void usage() {
  std::cout << "WLEDIMUUDP Kinetic Lab native replay (never opens a UDP socket)\n"
               "  kinetic_probe --describe\n"
               "  kinetic_probe replay [--input trace.csv] [--profile SLUG] [--rate 1..50]\n"
               "    [--sensitivity 0.25..4] [--gain 0..2] [--response 0.25..4]\n"
               "    [--spectral-motion 0..1] [--source synthetic|captured|unknown]\n"
               "    [--calibration startup|reference | --calibration-values bx,by,bz,g,an,gn]\n"
               "    [--outage-start-us N --outage-end-us N]\n"
               "Reads strict CSV from stdin if --input is absent; emits JSON lines.\n"
               "Spectra are synthetic motion controls, never measured microphone audio.\n";
}

} // namespace

int main(int argc, const char *argv[]) {
  std::cout.imbue(std::locale::classic());
  std::cout << std::boolalpha << std::setprecision(std::numeric_limits<float>::max_digits10);
  Options options{};
  std::string error;
  if (!parse_options(argc, argv, options, error)) {
    std::cerr << "error: " << (error.empty() ? "unexpected arguments" : error) << '\n';
    return 2;
  }
  if (options.help) {
    usage();
    return 0;
  }
  if (options.describe) {
    describe();
    return 0;
  }
  std::vector<ImuSample> samples;
  samples.reserve(4096U);
  std::ifstream file;
  if (!options.input_path.empty()) {
    file.open(options.input_path, std::ios::binary);
    if (!file) {
      std::cerr << "error: could not open trace input\n";
      return 2;
    }
  }
  std::istream &input = file.is_open() ? static_cast<std::istream &>(file) : std::cin;
  if (!load_trace(input, samples, error)) {
    std::cerr << "error: " << error << '\n';
    return 2;
  }
  return replay(options, samples);
}
