#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>

#include <array>
#include <cstdint>
#include <cstring>

#include <wledimuudp/audio_sync_v2.hpp>
#include <wledimuudp/firmware_support.hpp>
#include <wledimuudp/instrument_pipeline.hpp>
#include <wledimuudp/sensor_trace.hpp>
#include <wledimuudp/motion_features.hpp>
#include <wledimuudp/synthetic_audio_mapper.hpp>

#include "qmi8658_adapter.hpp"
#include "instrument.hpp"

#if __has_include("wifi.local.hpp")
#include "wifi.local.hpp"
#else
#include "wifi.example.hpp"
#endif

namespace {

using wledimuudp::firmware::CalibrationResult;
using wledimuudp::firmware::FixedRateGate;
using wledimuudp::firmware::InstrumentPipeline;
using wledimuudp::firmware::MicrosExtender;
using wledimuudp::firmware::ReconnectGate;
using wledimuudp::firmware::SenderMode;
using wledimuudp::firmware::StartupCalibration;
using wledimuudp::motion::MotionFeatures;
using wledimuudp::platform::Qmi8658Adapter;
using wledimuudp::protocol::encode_audio_sync_v2;

constexpr std::uint64_t kImuAcquisitionPeriodUs = 4460U;
constexpr std::uint64_t kStatusPeriodUs = 1000000U;
constexpr std::uint64_t kSensorRetryPeriodUs = 1000000U;
constexpr std::uint32_t kSerialBaud = 115200U;

// Format a complete telemetry line in fixed storage. A busy/disconnected host
// drops the whole message instead of blocking acquisition with many small writes.
class SerialMessage final : public Print {
public:
  using Print::write;

  std::size_t write(const std::uint8_t value) override {
    return write(&value, 1U);
  }

  std::size_t write(const std::uint8_t *data, const std::size_t size) override {
    if (size == 0U) {
      return 0U;
    }
    if (data == nullptr || size > bytes_.size() - size_) {
      overflow_ = true;
      return 0U;
    }
    std::memcpy(bytes_.data() + size_, data, size);
    size_ += size;
    return size;
  }

  bool send() const {
    return !overflow_ && Serial && Serial.availableForWrite() >= static_cast<int>(size_) &&
           Serial.write(bytes_.data(), size_) == size_;
  }

private:
  std::array<std::uint8_t, 1536U> bytes_{};
  std::size_t size_{0U};
  bool overflow_{false};
};

constexpr std::uint64_t packet_period_us() {
  return wledimuudp::config::kPacketRateHz > 0U
             ? (1000000ULL + wledimuudp::config::kPacketRateHz - 1U) /
                   static_cast<std::uint64_t>(wledimuudp::config::kPacketRateHz)
             : 20000ULL;
}

struct FirmwareCounters {
  std::uint32_t sensor_samples{0U};
  std::uint32_t sensor_errors{0U};
  std::uint32_t packets_generated{0U};
  std::uint32_t packets_sent{0U};
  std::uint32_t send_errors{0U};
  std::uint32_t reconnect_attempts{0U};
  std::uint32_t skipped_sends{0U};
  std::uint32_t status_lines_dropped{0U};
  std::uint32_t sensor_samples_window{0U};
  std::uint32_t packets_generated_window{0U};
  std::uint32_t packets_sent_window{0U};
};

Qmi8658Adapter imu;
InstrumentPipeline instrument(wledimuudp::config::boot_instrument_config(),
                              wledimuudp::config::kPacketRateHz);
StartupCalibration calibration;
MicrosExtender monotonic_clock;
FixedRateGate imu_gate(kImuAcquisitionPeriodUs);
FixedRateGate send_gate(packet_period_us());
FixedRateGate status_gate(kStatusPeriodUs);
ReconnectGate reconnect_gate(wledimuudp::config::kReconnectIntervalMs);
WiFiUDP udp;

FirmwareCounters counters{};
MotionFeatures latest_features{};
wledimuudp::protocol::SyntheticAudioFrame latest_frame{};
SenderMode sender_mode =
    wledimuudp::config::kDiagnosticModeOnBoot ? SenderMode::kDiagnostic : SenderMode::kLive;
bool sensor_healthy = false;
bool calibrated = false;
bool latest_features_valid = false;
bool latest_frame_valid = false;
bool wifi_was_connected = false;
bool tracing = false;
std::uint32_t trace_sequence = 0U;
std::uint32_t trace_dropped = 0U;
std::uint64_t next_sensor_probe_us = 0U;

bool credentials_configured() {
  return wledimuudp::config::kWifiSsid[0] != '\0' &&
         std::strcmp(wledimuudp::config::kWifiSsid, "CHANGE_ME") != 0;
}

IPAddress multicast_address() {
  const auto &address = wledimuudp::config::kMulticastAddress;
  return {address[0], address[1], address[2], address[3]};
}

const char *calibration_result_name(const CalibrationResult result) {
  switch (result) {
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

void print_network_target() {
  const auto target = multicast_address();
  Serial.print("Audio Sync target=");
  Serial.print(target);
  Serial.print(':');
  Serial.print(wledimuudp::config::kMulticastPort);
  Serial.print(" packet_rate_hz=");
  Serial.println(wledimuudp::config::kPacketRateHz);
}

void print_commands() {
  Serial.println("Commands: d=diagnostic, l=live, r=recalibrate, ?=help; "
                 "1=Balanced, 2=Ambient, 3=Performance, 4=Percussion, 5=Orientation; "
                 "+/-=sensitivity, [/]=gain; T=start sensor trace, t=stop trace");
}

void invalidate_live_state() {
  latest_features = {};
  latest_features_valid = false;
  latest_frame = {};
  latest_frame_valid = false;
}

void begin_calibration(const char *reason) {
  calibration.reset();
  instrument.reset();
  invalidate_live_state();
  calibrated = false;
  Serial.print("Calibration started: ");
  Serial.print(reason);
  Serial.print("; hold board stationary for ");
  Serial.print(calibration.policy().minimum_samples);
  Serial.println(" valid samples.");
}

void print_calibration(const wledimuudp::motion::MotionCalibration &value) {
  Serial.print("Calibration accepted gyro_bias_dps=");
  Serial.print(value.gyro_bias_dps.x, 4);
  Serial.print(',');
  Serial.print(value.gyro_bias_dps.y, 4);
  Serial.print(',');
  Serial.print(value.gyro_bias_dps.z, 4);
  Serial.print(" gravity_g=");
  Serial.print(value.gravity_reference_g, 4);
  Serial.print(" accel_noise_g=");
  Serial.print(value.accel_noise_floor_g, 5);
  Serial.print(" gyro_noise_dps=");
  Serial.println(value.gyro_noise_floor_dps, 4);
}

void stop_trace(const char *reason) {
  if (!tracing) {
    return;
  }
  tracing = false;
  Serial.print("\n# trace-stop samples=");
  Serial.print(trace_sequence);
  Serial.print(" dropped=");
  Serial.print(trace_dropped);
  Serial.print(" reason=");
  Serial.println(reason);
}

void start_trace() {
  if (!sensor_healthy || !calibrated) {
    Serial.println("# trace-refused: wait for healthy IMU and accepted calibration");
    return;
  }
  SerialMessage message;
  const auto &cal = instrument.calibration();
  const auto &cfg = instrument.mapping_config();
  message.print("# WIMU-TRACE-V1 {\"calibration\":{\"gyro_bias_dps\":[");
  message.print(cal.gyro_bias_dps.x, 7);
  message.print(',');
  message.print(cal.gyro_bias_dps.y, 7);
  message.print(',');
  message.print(cal.gyro_bias_dps.z, 7);
  message.print("],\"gravity_reference_g\":");
  message.print(cal.gravity_reference_g, 7);
  message.print(",\"accel_noise_floor_g\":");
  message.print(cal.accel_noise_floor_g, 7);
  message.print(",\"gyro_noise_floor_dps\":");
  message.print(cal.gyro_noise_floor_dps, 7);
  message.print("},\"profile\":\"");
  message.print(wledimuudp::mapping::mapping_profile_slug(cfg.profile));
  message.print("\",\"sensitivity\":");
  message.print(cfg.sensitivity, 4);
  message.print(",\"output_gain\":");
  message.print(cfg.output_gain, 4);
  message.print(",\"response\":");
  message.print(cfg.response, 4);
  message.print(",\"spectral_motion\":");
  message.print(cfg.spectral_motion, 4);
  message.print(",\"packet_rate_hz\":");
  message.print(wledimuudp::config::kPacketRateHz);
  message.println("}");
  if (!message.send()) {
    Serial.println("# trace-refused: serial host disconnected or output busy");
    return;
  }
  trace_sequence = 0U;
  trace_dropped = 0U;
  tracing = true;
}

void handle_serial_commands() {
  // Serial input is bounded. Trace mode accepts only its explicit stop command.
  for (unsigned processed = 0U; processed < 16U && Serial.available() > 0; ++processed) {
    const int command = Serial.read();
    if (tracing) {
      if (command == 't') {
        stop_trace("operator");
        return;
      }
      continue;
    }
    if (command == 'T') {
      start_trace();
      return;
    }
    if (command >= '1' && command <= '5') {
      auto config = instrument.mapping_config();
      config.profile = static_cast<wledimuudp::mapping::MappingProfile>(command - '0');
      instrument.set_mapping_config(config);
      invalidate_live_state();
      Serial.print("Instrument=");
      Serial.println(wledimuudp::mapping::mapping_profile_name(config.profile));
    } else if (command == '+' || command == '-' || command == '[' || command == ']') {
      auto config = instrument.mapping_config();
      if (config.profile == wledimuudp::mapping::MappingProfile::kBalancedV1) {
        Serial.println("Balanced-v1 constants are fixed; select 2..5 for expressive controls.");
        continue;
      }
      if (command == '+' || command == '-') {
        if (config.profile == wledimuudp::mapping::MappingProfile::kOrientationV1) {
          Serial.println("Orientation-v1 uses pose; motion sensitivity is inactive. Use [/]=gain.");
          continue;
        }
        config.sensitivity += command == '+' ? 0.25F : -0.25F;
      } else {
        config.output_gain += command == ']' ? 0.10F : -0.10F;
      }
      instrument.set_mapping_config(config);
      invalidate_live_state();
      Serial.print("Instrument controls sensitivity=");
      Serial.print(instrument.mapping_config().sensitivity, 2);
      Serial.print(" gain=");
      Serial.println(instrument.mapping_config().output_gain, 2);
    } else if (command == 'd' || command == 'D') {
      sender_mode = SenderMode::kDiagnostic;
      Serial.println("Sender mode=diagnostic; known synthetic frame does not require IMU input.");
    } else if (command == 'l' || command == 'L') {
      sender_mode = SenderMode::kLive;
      Serial.println("Sender mode=live IMU.");
    } else if (command == 'r' || command == 'R') {
      if (sensor_healthy) {
        begin_calibration("serial request");
      } else {
        Serial.println("Recalibration unavailable: IMU is not healthy.");
      }
    } else if (command == '?') {
      print_commands();
    }
  }
}

void service_wifi(const std::uint32_t now_ms) {
  if (!credentials_configured()) {
    return;
  }
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected != wifi_was_connected) {
    wifi_was_connected = connected;
    if (!connected) {
      udp.stop();
    }
    if (connected && !tracing) {
      Serial.print("Wi-Fi connected local_ip=");
      Serial.println(WiFi.localIP());
      print_network_target();
    } else if (!connected && !tracing) {
      Serial.println("Wi-Fi disconnected; packet transmission paused.");
    }
  }
  if (reconnect_gate.should_attempt(now_ms, connected)) {
    ++counters.reconnect_attempts;
    WiFi.mode(WIFI_STA);
    WiFi.begin(wledimuudp::config::kWifiSsid, wledimuudp::config::kWifiPassword);
    if (!tracing) {
      Serial.print("Wi-Fi connect attempt #");
      Serial.println(counters.reconnect_attempts);
    }
  }
}

void mark_sensor_failed(const std::uint64_t now_us) {
  sensor_healthy = false;
  calibrated = false;
  invalidate_live_state();
  instrument.reset();
  stop_trace("sensor-failure");
  next_sensor_probe_us = now_us + kSensorRetryPeriodUs;
  Serial.print("IMU read failed status=");
  Serial.print(wledimuudp::platform::qmi8658_status_name(imu.status()));
  Serial.println("; live packets paused until re-probe and recalibration.");
}

void service_sensor(const std::uint64_t now_us) {
  if (!sensor_healthy) {
    if (now_us < next_sensor_probe_us) {
      return;
    }
    if (imu.begin()) {
      sensor_healthy = true;
      Serial.print("QMI8658 ready address=0x");
      Serial.println(imu.address(), HEX);
      begin_calibration("sensor ready");
    } else {
      next_sensor_probe_us = now_us + kSensorRetryPeriodUs;
      Serial.print("QMI8658 probe failed status=");
      Serial.println(wledimuudp::platform::qmi8658_status_name(imu.status()));
    }
    return;
  }

  if (!imu_gate.due(now_us)) {
    return;
  }

  wledimuudp::motion::ImuSample sample{};
  if (!imu.read(now_us, sample)) {
    ++counters.sensor_errors;
    mark_sensor_failed(now_us);
    return;
  }

  ++counters.sensor_samples;
  ++counters.sensor_samples_window;

  if (!calibrated) {
    calibration.add(sample);
    if (!calibration.ready()) {
      return;
    }

    wledimuudp::motion::MotionCalibration accepted{};
    const CalibrationResult result = calibration.finalize(accepted);
    if (result == CalibrationResult::kAccepted) {
      instrument.set_calibration(accepted);
      calibrated = true;
      print_calibration(accepted);
    } else {
      Serial.print("Calibration rejected reason=");
      Serial.print(calibration_result_name(result));
      Serial.println("; keep device still, retrying.");
      calibration.reset();
    }
    return;
  }

  if (tracing) {
    const auto packet = wledimuudp::firmware::encode_sensor_trace({sample, trace_sequence++});
    if (Serial && Serial.availableForWrite() >= static_cast<int>(packet.size())) {
      if (Serial.write(packet.data(), packet.size()) != packet.size()) {
        ++trace_dropped;
      }
    } else {
      ++trace_dropped;
    }
  }

  latest_features = instrument.process(sample);
  latest_features_valid = latest_features.input_valid;
}

bool transmit_frame(const wledimuudp::protocol::SyntheticAudioFrame &frame) {
  const auto packet = encode_audio_sync_v2(frame);
  const auto target = multicast_address();
  if (udp.beginPacket(target, wledimuudp::config::kMulticastPort) != 1) {
    ++counters.send_errors;
    return false;
  }

  const std::size_t written = udp.write(packet.data(), packet.size());
  if (written != packet.size()) {
    // Never endPacket a partial write: that would emit a malformed datagram.
    udp.stop();
    ++counters.send_errors;
    return false;
  }
  const int result = udp.endPacket();
  if (result != 1) {
    udp.stop();
    ++counters.send_errors;
    return false;
  }

  ++counters.packets_sent;
  ++counters.packets_sent_window;
  return true;
}

void service_sender(const std::uint64_t now_us) {
  if (!send_gate.due(now_us)) {
    return;
  }

  if (!wledimuudp::firmware::can_generate_frame(sender_mode, sensor_healthy, calibrated,
                                                latest_features_valid)) {
    latest_frame_valid = false;
    ++counters.skipped_sends;
    return;
  }

  wledimuudp::protocol::SyntheticAudioFrame live_frame{};
  const bool live_generated = instrument.generate(now_us, live_frame);
  if (sender_mode == SenderMode::kLive && !live_generated) {
    latest_frame_valid = false;
    ++counters.skipped_sends;
    return;
  }
  latest_frame = sender_mode == SenderMode::kDiagnostic
                     ? wledimuudp::firmware::make_diagnostic_frame()
                     : live_frame;
  latest_frame_valid = true;
  ++counters.packets_generated;
  ++counters.packets_generated_window;

  const bool connected = WiFi.status() == WL_CONNECTED;
  if (!wledimuudp::firmware::can_emit_packet(sender_mode, connected, sensor_healthy, calibrated,
                                             latest_features_valid)) {
    ++counters.skipped_sends;
    return;
  }

  transmit_frame(latest_frame);
  send_gate.defer_from(monotonic_clock.extend(micros()));
}

void print_feature_status(Print &output) {
  if (!latest_features_valid) {
    output.print(" features=invalid");
    return;
  }

  output.print(" still=");
  output.print(latest_features.still ? "yes" : "no");
  output.print(" still_conf=");
  output.print(latest_features.stillness_confidence, 3);
  output.print(" impact=");
  output.print(latest_features.impact ? "yes" : "no");
  output.print(" energy_raw=");
  output.print(latest_features.motion_energy_instant, 4);
  output.print(" energy_smoothed=");
  output.print(latest_features.motion_energy_smoothed, 4);
  output.print(" accel_g=");
  output.print(latest_features.linear_accel_magnitude_g, 4);
  output.print(" gyro_dps=");
  output.print(latest_features.angular_speed_dps, 2);
  output.print(" jerk_gps=");
  output.print(latest_features.jerk_g_per_s, 2);
  if (latest_features.kinetic_valid) {
    output.print(" roll_deg=");
    output.print(latest_features.roll_deg, 1);
    output.print(" pitch_deg=");
    output.print(latest_features.pitch_deg, 1);
    output.print(" oscillation_hz=");
    output.print(latest_features.oscillation_hz, 2);
    output.print(" gesture=");
    output.print(wledimuudp::motion::motion_gesture_name(latest_features.gesture));
  }
}

void print_frame_status(Print &output) {
  if (!latest_frame_valid) {
    output.print(" frame=none");
    return;
  }

  const auto spectrum = wledimuudp::firmware::summarize_spectrum(latest_frame);
  output.print(" level_raw=");
  output.print(latest_frame.sample_raw, 2);
  output.print(" level_smoothed=");
  output.print(latest_frame.sample_smoothed, 2);
  output.print(" peak=");
  output.print(latest_frame.sample_peak ? "yes" : "no");
  output.print(" magnitude=");
  output.print(latest_frame.magnitude, 2);
  output.print(" major_peak_hz=");
  output.print(latest_frame.major_peak, 1);
  output.print(" spectrum_peak_band=");
  output.print(spectrum.strongest_band);
  output.print(" spectrum_peak_value=");
  output.print(spectrum.strongest_value);
  output.print(" spectrum_sum=");
  output.print(spectrum.band_sum);
}

void service_status(const std::uint64_t now_us) {
  if (!status_gate.due(now_us)) {
    return;
  }

  // Maintain one-second windows even while trace output or no USB host hides
  // status, so reconnecting the monitor cannot relabel accumulated counts as 1s.
  if (tracing || !Serial) {
    counters.sensor_samples_window = 0U;
    counters.packets_generated_window = 0U;
    counters.packets_sent_window = 0U;
    return;
  }
  SerialMessage message;
  const bool connected = WiFi.status() == WL_CONNECTED;
  message.print("status fw=");
  message.print(wledimuudp::firmware::kFirmwareIdentity);
  message.print(" protocol=");
  message.print(wledimuudp::firmware::kProtocolIdentity);
  message.print(" instrument=");
  message.print(wledimuudp::firmware::kInstrumentIdentity);
  message.print(" mapping=");
  message.print(wledimuudp::mapping::mapping_profile_name(instrument.mapping_config().profile));
  message.print(" mode=");
  message.print(sender_mode == SenderMode::kDiagnostic ? "diagnostic" : "live");
  message.print(" imu=");
  message.print(wledimuudp::platform::qmi8658_status_name(imu.status()));
  message.print(" calibrated=");
  message.print(calibrated ? "yes" : "no");
  message.print(" imu_samples_1s=");
  message.print(counters.sensor_samples_window);
  print_feature_status(message);
  print_frame_status(message);
  message.print(" generated_1s=");
  message.print(counters.packets_generated_window);
  message.print(" sent_1s=");
  message.print(counters.packets_sent_window);
  message.print(" generated_total=");
  message.print(counters.packets_generated);
  message.print(" sent_total=");
  message.print(counters.packets_sent);
  message.print(" wifi=");
  message.print(connected ? "connected" : "offline");
  message.print(" local_ip=");
  if (connected) {
    message.print(WiFi.localIP());
  } else {
    message.print("none");
  }
  message.print(" target=");
  message.print(multicast_address());
  message.print(':');
  message.print(wledimuudp::config::kMulticastPort);
  message.print(" send_errors=");
  message.print(counters.send_errors);
  message.print(" sensor_errors=");
  message.print(counters.sensor_errors);
  message.print(" reconnects=");
  message.print(counters.reconnect_attempts);
  message.print(" status_dropped=");
  message.print(counters.status_lines_dropped);
  message.print(" skipped=");
  message.println(counters.skipped_sends);

  if (!message.send()) {
    ++counters.status_lines_dropped;
  }
  counters.sensor_samples_window = 0U;
  counters.packets_generated_window = 0U;
  counters.packets_sent_window = 0U;
}

} // namespace

void setup() {
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  Serial.setTxBufferSize(4096U);
  // Pinned HWCDC decrements an unsigned retry counter; zero is unsafe in its
  // full-queue remainder path. Complete guarded writes avoid that path normally.
  Serial.setTxTimeoutMs(1U);
#endif
  Serial.begin(kSerialBaud);
  delay(100U);

  Serial.print("WLEDIMUUDP reference sender fw=");
  Serial.println(wledimuudp::firmware::kFirmwareIdentity);
  Serial.print("protocol=");
  Serial.print(wledimuudp::firmware::kProtocolIdentity);
  Serial.print(" instrument=");
  Serial.print(wledimuudp::firmware::kInstrumentIdentity);
  Serial.print(" mapping=");
  Serial.println(wledimuudp::mapping::mapping_profile_name(instrument.mapping_config().profile));
  Serial.print("board=");
  Serial.println(wledimuudp::firmware::kWaveshareEsp32S3Matrix.name);
  Serial.print("QMI8658 I2C SDA=");
  Serial.print(wledimuudp::firmware::kWaveshareEsp32S3Matrix.i2c_sda);
  Serial.print(" SCL=");
  Serial.print(wledimuudp::firmware::kWaveshareEsp32S3Matrix.i2c_scl);
  Serial.print(" bus_hz=");
  Serial.println(wledimuudp::firmware::kWaveshareEsp32S3Matrix.i2c_frequency_hz);
  Serial.print("QMI8658 profile accel=+-8g gyro=+-1024dps effective_6dof_odr_hz=");
  Serial.println(wledimuudp::firmware::kReferenceQmi8658Config.effective_six_dof_odr_hz, 1);
  Serial.print("acquisition_period_us=");
  Serial.print(kImuAcquisitionPeriodUs);
  Serial.print(" send_period_us=");
  Serial.println(send_gate.period_us());
  print_network_target();
  print_commands();

  if (!credentials_configured()) {
    Serial.println("Wi-Fi credentials are not configured; copy config/wifi.example.hpp "
                   "to wifi.local.hpp.");
  }

  const std::uint64_t now_us = monotonic_clock.extend(micros());
  sensor_healthy = imu.begin();
  if (sensor_healthy) {
    Serial.print("QMI8658 ready address=0x");
    Serial.println(imu.address(), HEX);
    begin_calibration("startup");
  } else {
    next_sensor_probe_us = now_us + kSensorRetryPeriodUs;
    Serial.print("QMI8658 startup probe failed status=");
    Serial.println(wledimuudp::platform::qmi8658_status_name(imu.status()));
  }
}

void loop() {
  handle_serial_commands();
  service_wifi(millis());
  // Timestamp each service after potentially slow preceding work.
  service_sensor(monotonic_clock.extend(micros()));
  service_sender(monotonic_clock.extend(micros()));
  service_status(monotonic_clock.extend(micros()));
  yield();
}
