# Kinetic Light 002 — executed numerical and host-cost evidence

## Result and source custody

The integrated host qualification completed successfully on 8 December 2026. It exercised the shared
`InstrumentPipeline`, both warm motion extractors, all five mapping profiles, the generation gate,
and the canonical WLED Audio Sync V2 encoder/decoder. No network packets were transmitted.

The run covered **300 scenario/profile/rate combinations**, with each scenario replayed twice for
identical packet hashes and counts. One replay pass processed 2,904,320 post-calibration sensor
samples and produced 312,120 canonical packets. It also executed a separate **two-hour synthetic
calibration experiment** and twenty host-cost combinations with five trials each.

The full run took **18.761 seconds of actual wall time** on the available host. “Two hours” describes
the simulated sensor timeline, accelerated without waiting between samples. It is not two hours
of physical hardware operation or human observation.

Source custody is explicit:

- [numerical-qualification.json](../evidence/kinetic-light-002/numerical-qualification.json) contains
  all 300 case records, byte hashes, calibration metrics and host timing trials.
- [numerical-source.json](../evidence/kinetic-light-002/numerical-source.json) records SHA-256 hashes
  for the exact seventeen source/header files copied into an isolated build snapshot, plus compiler
  and host metadata.
- [numerical-execution.json](../evidence/kinetic-light-002/numerical-execution.json) records the actual
  elapsed wall time and successful exit status.

The snapshot was taken from a dirty worktree based on
`6ea09399deb388a5d110fbea734b5cac645bb765`; that commit alone does not identify the tested source.
The per-file SHA-256 manifest is authoritative for the executed snapshot. Later integration commits
must be compared with that manifest before reusing these numerical claims for changed core files.

The qualification JSON SHA-256 is:

`7c3d7e0a4b02349e58469ba3643073ff143086f03b0423a2e0a21d46d42b1dbf`

## Coverage and checks

The corpus contains fourteen analytical fixtures: stillness, 60-degree tilt sweep, full roll, spin,
sway, shake, tap, double tap, flick, movement followed by stillness, bias drift, a sample gap,
freefall and invalid sensor ranges. Each fixture begins with the actual startup-calibration path,
including the 256-sample quiet qualification.

Every fixture runs through Balanced-v1, AmbientFlow-v1, KineticPerformance-v1, Percussion-v1 and
Orientation-v1, at requested generation rates of 1, 10, 25 and 50 Hz. The remaining twenty cases
cover one deterministic ten-minute bounded adversarial sensor stream per profile/rate, with
additional explicit timestamp gaps and ten seconds of quiet recovery. Its nonphysical disturbances
exercise numerical robustness; they are not proposed physical hand gestures.

The adversarial stream includes finite acceleration/angular-rate disturbances, invalid flags,
NaN samples, impossible 1000 g values, reversed timestamps, 4/6 ms timing jitter and 500 ms gaps.
The common pipeline plausibility gate prevents invalid values from poisoning either warm extractor
before a later profile change.

Every generated packet was checked for:

- finite raw/smoothed values in 0–255, synthetic magnitude in 0–254 and positive finite major peak;
- all sixteen synthetic bands within 0–254;
- exactly 44 bytes and all five reserved bytes zero;
- successful canonical decode;
- minimum spacing at least the configured packet period;
- no second packet from repeated polling at the same clock value.

The four enforced minimum spacings are 1,000,000, 100,000, 40,000 and 20,000 microseconds. Missing
sensor samples do not cause a later catch-up burst. Stale sensor state beyond the pipeline age
window was rejected. Every fixture and adversarial stream returned to stillness without a retained
impact.

A same-build FNV-1a64 digest covers the exact canonical packet bytes, and the repeat pass must match
the digest, packet count, peak count and rejection count. These hashes are reproducibility checks,
not cryptographic signatures or a promise of cross-compiler floating-point identity. Artifact
custody uses the separate SHA-256 manifests.

Observed extrema across the 300 cases were:

| Quantity | Largest observed |
|---|---:|
| Raw synthetic level | 255 |
| Smoothed synthetic level | 255 |
| Synthetic band | 254 |
| Synthetic RMS magnitude | 201.728775 |
| Motion activity proxy | 128.95491 |
| Rotational proxy | 197,423.484 dps² |

The last two are internal control features, not packet fields or measured physical energies. The
packet-level bounds remain enforced even during deliberately harsh synthetic disturbances.

Low packet rates can miss short physical events: the mapper intentionally expires old event
metadata instead of replaying it late. Passing the 1 Hz case proves temporal consistency and
bounded output at that rate; it does not imply the responsiveness of the default 50 Hz instrument.

## Two-hour adaptive-calibration experiment

The experiment generated 1,440,000 sensor samples at 200 Hz. The true gyro bias changed smoothly
and independently on all three axes, with periods of 900, 1200 and 750 seconds. A matched control
used the same initial calibration with adaptation disabled.

Every five minutes, a ten-second intentional 1 dps yaw rotation was added to the sensor data. This
tests whether the estimator incorrectly learns deliberate slow motion as bias. The physical model
keeps gravity fixed under yaw; the superimposed gyro drift is explicitly synthetic.

The first 120 seconds and intentional-spin windows were excluded from the error comparison.
Error is the Euclidean three-axis gyro-bias estimation error, expressed in degrees per second.

| Metric | Executed result |
|---|---:|
| Simulated duration | 7,200 s |
| Samples | 1,440,000 |
| Quiet samples used for error comparison | 1,368,000 |
| Intentional-spin samples | 48,000 |
| Adaptation admissions during intentional spin | **0** |
| Adaptive vector RMSE | **0.0331039172 dps** |
| Frozen-calibration vector RMSE | **0.199759691 dps** |
| Largest adaptive vector error | 0.0570608012 dps |
| Largest single-sample bias change | 0.00000673532486 dps |
| Packet digest | `079075818995efd3` |

Adaptive calibration reduced vector RMSE by approximately sixfold in this specified experiment.
The test also enforced the configured maximum per-sample bias update and maximum displacement
from the initial calibration. It did not observe a bound violation.

This is a causal comparison against a matched frozen-bias control, not a physical QMI8658 thermal
calibration. It does not remove the six-axis observability limit: yaw below the strict adaptation
threshold may be indistinguishable from zero-rate bias. The limits and disable control remain
part of the instrument contract.

## Measured host cost

The host was an Intel Xeon Platinum 8370C, on x86-64 Linux, using GCC 14.2.0 with
`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`. The available execution environment was shared;
wall-time variation and nonmonotonic timings between requested packet rates should not be read as
precise scaling laws.

Each timing trial processes 100,000 sensor samples at a synthetic 200 Hz cadence. The timed work
includes both warm extractors, generation checks, selected mapping, canonical encoding and
packet hashing. It excludes fixture allocation, network transport, hardware I/O, serial output
and the separate validation assertions. Five fresh-pipeline trials run per profile/rate, and their
packet hashes must agree.

At the default 50 Hz generation rate:

| Profile | Minimum µs/sample | Median µs/sample | Maximum trial mean µs/sample |
|---|---:|---:|---:|
| Balanced-v1 | 0.496745 | 0.551034 | 0.691225 |
| AmbientFlow-v1 | 0.588108 | 0.851949 | 0.886867 |
| KineticPerformance-v1 | 0.714523 | 0.771733 | 0.874947 |
| Percussion-v1 | 0.666925 | 0.717004 | 0.901890 |
| Orientation-v1 | 0.812263 | 0.830473 | 0.838848 |

These are **trial means**, not per-sample latency percentiles. The complete rate matrix is in the
JSON. They show that this host executes the pure processing path cheaply relative to the 5 ms
synthetic sensor interval. They do not establish ESP32 execution time, real sensor cadence,
I²C timing, Wi-Fi latency, scheduler jitter or end-to-end physical light response.

The measured host object sizes were 1,304 bytes for `InstrumentPipeline` and 480 bytes for
`KineticMotionExtractor`. MCU ABI sizes and complete firmware RAM use are separate build evidence.

## Reproduce the run

The bounded runner compiles a fresh snapshot of the portable source and executes the full default
experiment:

```sh
python scripts/qualify_kinetic.py --output dist/evidence/kinetic-numerical
```

It requires a native C++17 compiler (`g++` by default, overridable with `--compiler`) and Python
3.10 or later. Compilation and benchmark execution each have a 120-second timeout. The output
must be absent or empty; a failed or completed evidence directory is never overwritten. The
runner copies only its explicit portable-source/fixture allowlist into `build/source`, compiles
there with `-O2 -Wall -Wextra -Wpedantic -Werror`, and records:

- `numerical-source.json`: every copied file's SHA-256/size, Git HEAD and committed tree when
  available, relevant working-file status, compiler, Python, platform and CPU identity;
- `numerical-execution.json`: exact commands, timeouts/exit status, actual host wall times,
  executable/report hashes and whether original working files changed during the isolated run;
- `numerical-qualification.json`: a complete passing benchmark report, created only after exit
  success, schema/full-experiment checks and verification of the unchanged source snapshot;
- compiler and benchmark logs, the copied sources and the native executable in `build`.

A failed benchmark retains `numerical-qualification.partial.json` and a failure execution record;
partial JSON is not passing evidence. Git revision/tree metadata is contextual: the copied-file
hashes identify what was actually compiled, including a dirty working source. The script does
not copy configuration headers or read credentials, flash a device, open serial or send UDP.
It identifies the accelerated 7,200-second sensor timeline separately from measured host duration.
New runs create their own source-bound evidence; they do not retroactively replace the original
measurement files and source identity documented above.

For a direct development build, compile the benchmark against the same pure source used by firmware
and the evaluator:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror \
  -Ilib/WledImuUdpCore/include \
  -Ilib/WledImuUdpMotion/include \
  -Ilib/WledImuUdpMapping/include \
  -Ilib/WledImuUdpFirmware/include \
  scripts/benchmark_kinetic.cpp \
  lib/WledImuUdpCore/src/audio_sync_v2.cpp \
  lib/WledImuUdpMotion/src/motion_features.cpp \
  lib/WledImuUdpMotion/src/kinetic_motion.cpp \
  lib/WledImuUdpMapping/src/synthetic_audio_mapper.cpp \
  lib/WledImuUdpMapping/src/kinetic_audio_mapper.cpp \
  lib/WledImuUdpFirmware/src/firmware_support.cpp \
  lib/WledImuUdpFirmware/src/instrument_pipeline.cpp \
  -o benchmark_kinetic
./benchmark_kinetic > qualification.json
```

Defaults are a 7,200-second synthetic calibration timeline, a 600-second adversarial stream,
100,000 samples per timing trial and five timing trials. The bounded options
`--long-seconds`, `--disturbance-seconds`, `--timing-samples` and `--timing-trials` can shorten
development runs. A shorter run is a different experiment and must retain its actual options
and resulting metrics.

The benchmark is read-only with respect to hardware and networking. It exits nonzero on a failed
contract and identifies the active profile/rate/scenario. Redirected partial JSON from a failed
run is not a passing report.

## Motion-core sanitizer qualification

The separate 26-test kinetic-motion suite also passed in a native build instrumented with
AddressSanitizer and UndefinedBehaviorSanitizer. It covers inversion, six stationary faces,
sampling-rate variation, timing jitter, temporal event retention, adaptive-calibration bounds,
invalid data and recovery.

LeakSanitizer could not run under the execution host's ptrace environment. The successful rerun used
`ASAN_OPTIONS=detect_leaks=0`; address and undefined-behavior instrumentation remained enabled.
This limitation is retained rather than representing the run as a full leak-sanitizer pass.

The numerical and sanitizer evidence supplements the repository's full native, replay, formatting
and firmware-build gates. Physical sensor/stock-WLED observations and perceptual evaluation remain
separate acceptance work. [KINETIC_PHYSICAL_EVALUATION.md](KINETIC_PHYSICAL_EVALUATION.md) defines
that manual work and retains an empty observation ledger. In particular, host sample cost cannot
establish physical end-to-end latency, and source compatibility cannot establish visible response.
