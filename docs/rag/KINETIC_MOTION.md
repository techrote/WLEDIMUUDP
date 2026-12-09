# KineticMotion-v1 — motion interpretation for Kinetic Light 002

## Scope and evidence

`KineticMotionExtractor` is an opt-in, deterministic C++ motion interpreter. It consumes the same
`ImuSample` data as WU-003 and returns the same `MotionFeatures` structure with additive temporal
fields. WU-003's `MotionFeatureExtractor` and the accepted Balanced-v1 numerical path are retained.
The new fields remain zero/false on the legacy extractor.

This layer contains no WLED packet code, network access, hardware drivers, hidden random generator
or steady-state dynamic allocation. All timing comes from accepted sensor timestamps. It interprets
six-axis IMU data; it does not measure microphone audio or calculate an acoustic FFT.

The accompanying fixtures are analytical synthetic sensor sequences. Automated qualification,
including firmware compilation, is separate from physical QMI8658, network and stock-WLED
observations. The integrated mission evidence report and CI run identify the actual tested source.
This document defines the contract and reproducible checks; it does not assert physical acceptance.

## Input validity and time

The input units remain acceleration in **g**, angular velocity in **degrees per second**, and
monotonic timestamps in **microseconds**. Board axes and register scaling remain in the hardware
adapter. The kinetic defaults reject a sample if:

- `valid` is false or any component is NaN/infinite;
- any acceleration component exceeds ±32 g or gyro component exceeds ±4096 dps;
- its timestamp is not strictly newer than the last accepted timestamp;
- the accepted timestamp interval is shorter than 250 microseconds.

These are software plausibility ceilings, not a claim about the configured sensor's full-scale range.
Configuration is finite/clamped before use, including dependent latch/refractory constraints.
Rejected samples return the last numerical snapshot with `input_valid=false`,
`kinetic_valid=false`, `gesture_event=false` and adaptation inactive. They do not advance state.

An interval **greater than 100 ms** is a discontinuity. The next sample initializes gravity from its
current acceleration, clears derivative, oscillator, stillness, impact and gesture histories, and
sets `timing_gap=true`. It does not differentiate across missing samples. The persistent
`timing_gap_sequence` also increments so a slower packet consumer cannot miss a one-sample flag.
Event counters survive a discontinuity, but their timestamps and strengths clear. A complete reset
or new explicit calibration resets counters too.

Consumers must use validity, sequence and age together. The kinetic mapper rejects an old event
rather than delivering a burst after interruption. Networking does not control motion-clock progress.

## Tilt and gravity

Gravity is a unit vector expressed in the sender's body axes. The algorithm predicts how that
world-fixed vector moves as the body rotates:

`g_predicted = Rodrigues(g_previous, normalized(gyro), -|gyro| * dt)`

The angular rate is the average of the previous and current calibrated gyro sample. The negative
angle is deliberate: a fixed world vector rotates oppositely to the sensor's axes.

An accelerometer correction then blends toward normalized acceleration. Its elapsed-time
coefficient is `1 - exp(-dt / 1.2 s)`, weighted by both:

- agreement of acceleration magnitude with the calibrated gravity reference (0.25 g tolerance);
- agreement with the gyro-predicted gravity vector (0.35 g residual limit).

Normalization after prediction/correction prevents orientation-norm drift, including through an
inverted pose. The reported roll is `atan2(g.y, g.z)`; pitch is
`atan2(-g.x, sqrt(g.y² + g.z²))`, in degrees. The normalized vector is the preferred continuous
control around roll's ±180-degree display wrap.

The confidence field is a bounded acceleration-magnitude plausibility heuristic. It is not a
statistical confidence interval. Freefall lowers it to zero. Strong translational acceleration
reduces/blocks correction rather than immediately dragging the tilt estimate along with a tap.

**Limits:** six-axis data do not provide absolute yaw. Sustained linear acceleration and tilted
gravity are not always distinguishable. Large inconsistent acceleration/gyro orientation errors
are deliberately not snapped into a new pose by the residual gate; use an explicit stationary
recalibration or a discontinuity restart to reinitialize after changed mounting/axes. Body-axis
signs still require physical confirmation. No position, displacement or true mechanical energy is
claimed.

## Continuous temporal features

Linear acceleration is measured acceleration minus the predicted/corrected gravity vector, with
the same calibrated noise-floor concept as the legacy core. Jerk and angular acceleration use
accepted elapsed time and a 25 ms exponential smoothing time constant.

| Feature | Meaning |
|---|---|
| `rotational_energy_dps2` | Angular-speed squared, smoothed over 0.20 s; an artistic rotation proxy in dps², **not joules** |
| `angular_accel_dps2` | Smoothed magnitude of the angular-velocity derivative |
| `motion_energy_instant` | Nonnegative activity proxy: linear magnitude + 0.025 × jerk + 0.0125 × angular speed |
| `motion_energy_smoothed` | Activity proxy with a 0.18 s time constant |
| `activity_envelope` | Activity divided by 3 and clamped to 0–1, with 35 ms attack and 0.80 s release |
| `stationary_duration_s` | Accumulated quiet time under stillness hysteresis, bounded to one hour |
| `impact_strength` | Bounded transient strength, decaying over 0.25 s |

The word “energy” in the inherited field names identifies a control proxy. It does not imply an
acoustic measurement, calibrated power, kinetic-energy estimate or measured force.

Stillness requires raw residual acceleration below 0.025 g (or three calibrated noise floors),
corrected gyro magnitude below 0.60 dps, plausible gravity magnitude and no active impact. The quiet
hold is 0.50 s; 1.5× acceleration/gyro thresholds reset the hold to provide hysteresis. Static tilt
does not manufacture dynamic motion. The Orientation mapping profile can deliberately use tilt
as a separate, explicitly selected static control.

## Oscillation and observed cycles

The oscillator examines six signed channels: linear acceleration X/Y/Z and angular rates X/Y/Z
scaled by 180 dps. Each channel has a 35 ms low-pass and a 0.70 s decaying peak. Dominant-axis
selection has hysteresis, preventing small changes in amplitude from repeatedly resetting cadence.

Alternating signed crossings use a minimum 0.025 threshold and 15% of the channel's recent peak.
Accepted half periods span 40 ms to 2.0 s, corresponding to nominal cadence between 0.25 and
12.5 Hz. Consistent intervals increase a bounded confidence score; inconsistent intervals reduce it.
The estimated frequency and phase are descriptive temporal features, not spectral audio bins.
Quiet input, weak amplitude or stale crossings clear the estimate.

Two event fields distinguish **observed cycles** from extrapolated display phase:

- `oscillation_cycle_sequence` increments only on an actual negative-to-positive hysteretic crossing
  with an established period and confidence of at least 0.45;
- `oscillation_cycle_timestamp_us` records that accepted sensor time.

A mapper can therefore emit one rhythmic accent per observed cycle without continuing to invent
beats while the phase estimate winds down. Sequence/timestamp metadata persists between samples
and follows the same gap/reset rules as gesture metadata.

## Gesture events and impacts

These are explicit, deterministic heuristics intended for expressive control. They are not a
trained recognition system and have not been physically characterized on every grip, mounting,
sample cadence or user. The event name describes the qualified pattern, not a guaranteed semantic
interpretation of human intent.

| Event | Admission |
|---|---|
| Tap | Residual acceleration ≥0.65 g, raw jerk ≥8 g/s, measured acceleration magnitude ≥0.60× gravity, outside the 0.14 s refractory interval |
| Double tap | A second admitted tap within 0.45 s; each pair is consumed |
| Flick | Angular speed ≥100 dps and smoothed angular acceleration ≥1800 dps², with a 0.40 s event cooldown |
| Spin | Angular speed ≥75 dps held for 0.35 s, without qualified oscillation; rearms below 45 dps |
| Shake | Qualified oscillation ≥2.5 Hz held for 0.15 s |
| Sway | Qualified oscillation from 0.30 to below 2.5 Hz held for 0.15 s |

Tap/double tap has priority, then flick, shake, spin and sway. Shake/sway admission uses additional
confidence/frequency hysteresis so a single ongoing oscillation does not repeatedly create “new”
gestures as confidence decays slightly between crossings.

Impact's latch is 80 ms, separate from the event sequence and 250 ms strength decay. A constant
large acceleration does not repeatedly become a new impact once its derivative settles. Freefall
alone cannot satisfy the measured-acceleration floor and is not labelled a tap.

`gesture_event` is true only on the accepting sensor sample. `gesture_sequence`,
`gesture_timestamp_us`, the latest `gesture` and `gesture_strength` persist for slower consumers.
`impact_sequence` and `impact_timestamp_us` do the same for transients. A consumer compares sequence
values rather than treating the retained name/strength as a continuously active command.
`motion_gesture_name()` exposes stable lowercase display names.

## Conservative adaptive calibration

The startup calibrator remains the source of the initial gyro bias, gravity reference and noise
floors. Optional kinetic adaptation updates only the **gyro bias** after a stricter continuous quiet
window. It never learns away acceleration by changing gravity magnitude or inflating noise floors.

Default adaptation admission requires:

- at least two seconds of strict quiet;
- corrected gyro magnitude ≤0.35 dps;
- residual acceleration ≤0.015 g;
- raw jerk ≤3 g/s and angular acceleration ≤20 dps².

Admitted bias changes use a 30 s time constant, at most 0.02 dps change per second per axis, and a
maximum deviation of ±0.75 dps per axis from the explicit calibration. Recalibration establishes a
new baseline. `adaptive_calibration_active` reports current admission. Setting
`adaptive_calibration=false` freezes the bias.

A sustained 1 dps yaw rotation is not admitted as quiet and is not absorbed. Very slow yaw below the
strict threshold is fundamentally indistinguishable from bias in a six-axis IMU; use disabled
adaptation where that distinction matters. The bounds constrain this ambiguity rather than
claiming to solve it.

## Reproducible fixture corpus

`test/fixtures/kinetic_traces.hpp` defines fourteen reusable analytic fixtures. Each begins with
two seconds of stillness for startup calibration:

| Fixture | Purpose |
|---|---|
| still | Quiet baseline |
| tilt-sweep | Gyro-consistent 0→60-degree pitch |
| full-roll | Complete rotation through inversion |
| spin | Smooth 180 dps rotational burst |
| sway | 1.25 Hz translation |
| shake | Dominant 5 Hz shake plus a smaller 7 Hz component |
| tap | One short transverse acceleration pulse |
| double-tap | Two pulses 280 ms apart |
| flick | Short 300 dps half-sine angular pulse |
| motion-then-still | Combined movement followed by recovery |
| bias-drift | Thirty-second low gyro-bias drift fixture |
| sample-gap | 500 ms timing discontinuity |
| freefall | Half-second zero-acceleration interval |
| invalid-range | Impossible acceleration/rate values and invalid flags |

Compile the small exporter with the same C++ toolchain used for native tests:

```sh
g++ -std=c++17 -Wall -Wextra -Wpedantic -Werror \
  -Ilib/WledImuUdpMotion/include scripts/export_kinetic_fixtures.cpp \
  -o kinetic_fixture_exporter
python scripts/generate_kinetic_fixtures.py \
  --exporter ./kinetic_fixture_exporter --output dist/kinetic-fixtures
```

On Windows use the compiler's executable suffix and the corresponding exporter path.
The Python wrapper creates CSV files with the exact evaluator schema and a SHA-256 manifest.
CSV bytes are authoritative for replay: minor last-digit differences after recompiling against
another math library do not justify claiming cross-platform byte-identical fixture generation.

The generated files are synthetic fixtures. They must never be relabelled as physical recordings.
The invalid-range fixture deliberately exercises sample rejection; its presence is not a hardware
fault observation.

## Automated and physical qualification

The kinetic native suite exercises every corpus member, six stationary faces, gyro-consistent
tilt, inversion, squared-rate behavior at 50/100/200/400 Hz, cadence/class separation, tap pairing,
bounce rejection, no repeated sustained-force impacts, flick isolation, event persistence, gap
recovery, malformed inputs, timestamp edge cases, adaptive admission/bounds, freefall confidence,
configuration sanitization, exact replay and deterministic adversarial inputs. It also checks that
the legacy extractor keeps the new path disabled.

Use the integrated native, replay, formatting and ESP32 build gates. Do not infer a physical pass
from them. [KINETIC_PHYSICAL_EVALUATION.md](KINETIC_PHYSICAL_EVALUATION.md) provides the manual
bench sequence, capture/replay instructions and an explicitly unperformed observation ledger.
The physical procedure records board and sensor identity, firmware source,
mounting/axis signs, sample cadence, calibration status, chosen instrument, packet rate and WLED
release/effect/topology. Start with gentle stationary poses, a slow tilt, controlled rotation,
sway and light taps; compare the trace/packet evidence with observed lighting. Record unexpected
gestures, noise, clipping, missed samples and perceptual failures as adverse evidence.
