#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>

#include "../test/fixtures/kinetic_traces.hpp"

int main(const int argc, const char *const argv[]) {
  using wledimuudp::test_fixture::KineticTraceKind;
  const auto &names = wledimuudp::test_fixture::kKineticTraceNames;
  if (argc == 2 && std::strcmp(argv[1], "--list") == 0) {
    for (const auto *name : names) {
      std::cout << name << '\n';
    }
    return 0;
  }
  if (argc != 2) {
    std::cerr << "Usage: kinetic_fixture_exporter --list | <fixture-name>\n"
              << "Outputs analytic synthetic IMU CSV, never physical recordings.\n";
    return 2;
  }
  const auto match = std::find_if(names.begin(), names.end(), [argv](const char *name) {
    return std::strcmp(name, argv[1]) == 0;
  });
  if (match == names.end()) {
    std::cerr << "Unknown fixture; use --list.\n";
    return 2;
  }
  const auto kind = static_cast<KineticTraceKind>(match - names.begin());
  const std::uint64_t duration_us = kind == KineticTraceKind::kBiasDrift ? 30000000U : 8000000U;
  constexpr std::uint64_t kStepUs = 5000U;
  std::cout << "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid\n";
  std::cout << std::fixed << std::setprecision(8);
  for (std::uint64_t index = 0U; index < duration_us / kStepUs; ++index) {
    const auto sample = wledimuudp::test_fixture::kinetic_trace_sample(kind, index, kStepUs);
    std::cout << sample.timestamp_us << ',' << sample.accel_g.x << ',' << sample.accel_g.y << ','
              << sample.accel_g.z << ',' << sample.gyro_dps.x << ',' << sample.gyro_dps.y << ','
              << sample.gyro_dps.z << ',' << (sample.valid ? 1 : 0) << '\n';
  }
  return std::cout ? 0 : 1;
}
