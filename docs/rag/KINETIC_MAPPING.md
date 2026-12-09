# Kinetic light mapping: versioned synthetic instruments

## Status and evidence boundary

KINETIC-LIGHT-RENAISSANCE-002 adds four opt-in instruments to the accepted
Balanced-v1 reference. All five produce the same stock WLED Audio Sync V2
semantic frame and use the existing canonical 44-byte encoder. The new profiles
consume KineticMotion-v1 features; Balanced-v1 continues to use the accepted
WU-003 feature extractor and original mapping path.

The 16 bands, levels, magnitude and nominal frequency centroid are **synthetic
lighting control data**. They are not microphone audio, measured acoustic FFT
bins, an accelerometer frequency spectrum, or calibrated physical energy.
A receiver effect decides how these fields become light. The host illustration
does not emulate or certify that effect.

The tests in `test/test_kinetic_mapping` exercise the contracts below. Executed
test/build results belong in the mission qualification record; this document
does not turn authored tests or deterministic simulations into physical evidence.
Physical QMI8658 thresholds, axes, hand feel and stock-WLED visual response remain
pending observation on identified hardware and receiver software.

## Instrument selection

| Slug | Runtime identity | Intended interaction | Synthetic response |
| --- | --- | --- | --- |
| `balanced` | Balanced-v1 | Existing reference motion comparison | Accepted translation / rotation / shake / impact groups and original constants; unchanged numerical path. |
| `ambient` | AmbientFlow-v1 | Slow carrying, turning, gentle sway | Broad low/mid formants, slow attack, long release, restrained gesture accents and a bounded spectral drift. No one-shot peak packets. |
| `performance` | KineticPerformance-v1 | Handheld sweeps, rotation, flicks and accents | Fast low translation body, a directional rotational sweep, upper-band shake texture and gesture-dependent transient excitation. |
| `percussion` | Percussion-v1 | Deliberate taps, paired taps, flicks and repeated motion | Low decaying body plus bright transient, a separate mid accent on double tap, and a tick on actual qualified oscillation cycles. |
| `orientation` | Orientation-v1 | Quiet tilt/pose control | A low sustained level determined by trusted roll/pitch, with directional spectral placement, a neutral deadband and slow settling. No one-shot peaks. |

Orientation-v1 is an explicit position-control instrument: stationary tilt may
sustain a quiet synthetic control level. This is a deliberate opt-in semantic
difference. Static tilt alone does not excite AmbientFlow, KineticPerformance,
Percussion or the accepted Balanced reference.

Profile selection resets the previous profile's envelopes. It consumes the
current motion event counters so a held tap cannot be replayed by switching
instruments. It is not a crossfade between profiles.

## Shared controls

| MappingConfig field | Default | Accepted range | Meaning |
| --- | ---: | ---: | --- |
| `sensitivity` | 1.0 | 0.25–4.0 | Motion/gesture excitation scale in AmbientFlow, KineticPerformance and Percussion. It does not scale Orientation's pose coordinate. |
| `output_gain` | 1.0 | 0.0–2.0 | Synthetic levels and band gain for the four new instruments. Zero also suppresses one-shot peaks. Protocol limits still apply. |
| `response` | 1.0 | 0.25–4.0 | Attack/release speed multiplier; larger values settle faster. |
| `spectral_motion` | 0.70 | 0.0–1.0 | Directional sweep/tilt depth. Zero removes directional sweep/tilt; intrinsic envelopes and Percussion's falling body remain. |

These controls do not retune Balanced-v1. Its original `MappingConfig` fields,
defaults and behavior remain available as before; an evaluator should disable
the four new controls when Balanced is selected. Sensitivity should also be
disabled or identified as inapplicable for Orientation.

Finite values are clamped at configuration time. Non-finite values use the
documented defaults. The string parser accepts only the five exact lowercase
slugs; failed parsing does not change the caller's output enum. An invalid enum
passed directly to configuration falls back to Balanced-v1.

Configuration is explicit, deterministic and contains no Wi-Fi credentials.
Changing configuration with `set_config` resets mapping state; it does not
persist or transmit any network credentials.

## Core API

```cpp
using namespace wledimuudp;
mapping::MappingProfile profile;
if (!mapping::parse_mapping_profile("performance", profile)) {
  // Report invalid operator input.
}
mapping::MappingConfig config;
config.profile = profile;
config.output_gain = 0.8F;
motion::KineticMotionExtractor features;
mapping::SyntheticAudioMapper instrument(config);

const auto motion = features.process(calibrated_timestamped_sample);
const auto frame = instrument.map(motion);
const auto packet = protocol::encode_audio_sync_v2(frame);
```

`mapping_profile_name` supplies a versioned display identity;
`mapping_profile_slug` supplies the stable configuration key.
The mapper has no Arduino, UDP, LED, microphone, wall-clock or random-number
dependency. Its steady-state storage consists of fixed arrays and scalar state.

Call the mapper as valid frames are generated, even while network transmission
is unavailable. Network reconnect must not pause the synthetic instrument and
then replay a saved peak. A sensor failure has a different meaning: the four
new profiles silence an invalid snapshot and clear their envelopes.

## Temporal behavior and events

Every envelope uses elapsed timestamp time with an exponential attack/release
coefficient. Four internal excitation voices feed bounded compact spectral
lobes, followed by per-band smoothing. All state and event history are explicit.

Representative default voice time constants, before the response multiplier:

| Instrument | Attack | Release/decay | Spectral motion |
| --- | --- | --- | --- |
| AmbientFlow | 0.35–0.45 s for body/turn voices | 1.1–2.2 s | Position slews at at most 2 bands/s. |
| KineticPerformance | 0.020–0.045 s | 0.20–0.42 s | Directional rotation integrates a bounded sweep; position slews at at most 18 bands/s. |
| Percussion | Event excitation plus 0.006 s band attack | 0.075 s snap, 0.16 s middle accent, 0.24 s body | Body pitch/centroid falls with its envelope; tilt selects accents. |
| Orientation | 0.28–0.45 s | 0.60–0.80 s | Position slews at at most 6 bands/s. |

One-shot input ownership uses persistent sequence counters and timestamps,
rather than the fast sensor loop's single-sample event boolean. A 50 Hz consumer
can therefore observe a qualifying event that occurred between packet ticks.
Each event sequence is consumed once. Events older than 200 ms, events dated in
the future, and empty event timestamps cannot create a delayed strike.

Percussion rhythm follows `oscillation_cycle_sequence`, incremented by the
motion extractor only on a real accepted positive crossing with an established
cadence. Its phase may be extrapolated for visual/spectral continuity between
crossings; that extrapolation never creates another percussion hit. The mapper
requires 0.4–5 Hz cadence, at least 0.60 confidence and nonzero activity before
using a cycle as excitation.

Performance and Percussion limit output peak events to at most one every
120 ms, and at most one per mapped frame. There is no backlog or catch-up queue.
AmbientFlow and Orientation never set `sample_peak`.

The accepted configured packet range remains 1–50 Hz. Low rates intentionally
lose fast gesture detail: only the latest fresh event/cycle can be represented,
and multiple events are not queued. The envelopes still advance by elapsed
time at legitimate 1 Hz cadence. A mapper gap greater than 1.5 s clears its
temporal state. Actual sensor gaps are separately visible through the persistent
`timing_gap_sequence`, even if a one-sample gap flag was missed by the slower
consumer.

Invalid or non-finite kinetic features return silence and suspend the new
mapping path. A duplicate/reversed feature timestamp does not advance state and
cannot repeat a peak. The first valid snapshot after suspension, sensor gap or
profile reset consumes pending event counters. A later fresh event can excite
the instrument normally.

## Pose and observability

Orientation uses the normalized gravity vector, not yaw, displacement or a compass.
Directional placement uses its continuous y/-x components; amplitude uses the
inclination from the upright gravity direction. Crossing the +180/-180-degree
Euler display seam therefore cannot command an abrupt full spectral sweep.
The neutral region is 0.06 of a right angle (5.4 degrees). The amplitude reaches
its configured pose range gradually; at default gain the maximum sustained raw
level is approximately 75.2 of 255.

A gravity confidence below 0.40 removes pose excitation and lets the existing
envelope decay. This confidence reflects the motion estimator's observability
checks; it is not proof of absolute orientation during arbitrary sustained
linear acceleration. No profile is a physical heading or energy instrument.

The rotation-squared feature is an angular-speed proxy in (degrees/s)^2.
Computing true rotational kinetic energy would additionally require the body's
inertia and axis model; these instruments make no such claim.

## Packet-field contract

| Field | New-profile semantics |
| --- | --- |
| `sample_raw` | Current bounded synthetic excitation level after voice envelopes and output gain, 0–255. |
| `sample_smoothed` | Further elapsed-time envelope of that synthetic level, 0–255. |
| `sample_peak` | A fresh accepted discrete excitation for Performance/Percussion, with the temporal constraints above. |
| `bands[16]` | Quantized synthetic control bands, 0–254, produced from smoothed spectral lobes. |
| `magnitude` | RMS of the actual quantized emitted bands. |
| `major_peak` | Weighted centroid using the unchanged Balanced band-center table; quiet defaults to 1 Hz. This is a nominal control coordinate, not a measured frequency. |

All reserved bytes, endianness and field offsets remain the responsibility of
the unchanged canonical encoder. The renderer must show actual encoded fields
and packet bytes. Brightness, palette, spatial arrangement and effect response
are receiver-side behavior; a larger synthetic magnitude does not certify a
particular luminance or color.

## Qualification and physical comparison

The new mapping suite covers profile identities and config bounds, a frozen
Balanced frame, static tilt semantics, distinct attacks/distributions,
event retention across different consumer rates, no duplicate/stale peaks,
invalid/resume behavior, persistent gap notification, profile switching,
timestamp rejection, smooth release, actual-cycle rhythm, pose confidence,
mute semantics, independent controls, 1 Hz operation, 25/50 Hz consistency,
nine sensor-trace kinds across four instruments, inversion-seam continuity,
replay/reset determinism,
numeric adversaries and canonical packet decode.

For physical evaluation, first qualify the existing known-pattern diagnostic
with the selected stock WLED build. Then compare all instruments at 50 Hz with
the same receiver effect, palette, brightness and network. Use a stationary
neutral hold, left/right tilt holds, a slow roll, a continuous turn, a gentle
sway, one tap, two taps, a flick, repeated oscillation and a return to rest.
Record actual sensor/packet traces alongside observations. Repeat with a
second effect before generalizing an aesthetic result.

Check that ambient/orientation never produce one-shot peaks, percussion stops
generating new hits when motion crossings stop, and selecting a different
profile does not replay the last tap. Compare a low packet rate separately to
make its loss of fast temporal detail visible. Record disconnect/reconnect and
sensor recovery behavior without treating packet simulation as physical
network or lighting evidence.

No automated step flashes a board. Physical observations must name firmware
source revision, mapping profile/config, board/IMU, WLED release/build,
receiver effect settings and the network arrangement.

## Comparative characterization

Run the compiled evaluator and the dependency-free measurement script:

```sh
python -m platformio run -e kinetic_probe
python scripts/characterize_kinetic_mapping.py --output dist/kinetic-characterization
```

The script feeds four identical authored sensor stimuli through each of the
five real C++ profiles. It writes replayable CSV inputs and their synthetic
provenance, a 20-case response table, ten pairwise spectral comparisons, and
a manifest containing input/source/executable hashes.

Pairwise shape comparisons use only matching timestamps with emitted synthetic
RMS at least 8 in both profiles, to reduce low-bin quantization effects.
Sum-normalized L1 distance and unit-RMS matched L2 distance remove overall
gain before comparing the 16-band shapes. The six new-profile pairs require
at least ten such shared frames and mean normalized L1 of at least 0.10.
This is an explicit regression criterion against an accidentally identical
spectrum at a different gain, not a perceptual quality threshold.

The response table measures generated packet fields for a controlled rotation
step, a tap, and a held tilt. Tap delay measures authored stimulus onset to
generated `samplePeak`; it excludes physical sensor, radio, receiver and display
latency. Empty response/latency cells mean that the profile did not provide the
corresponding response, rather than an invented zero-time result.

These measurements establish algorithmic shape and temporal differences.
They cannot rank the aesthetic quality or physical responsiveness of stock
WLED effects; that requires the physical comparison procedure above.
