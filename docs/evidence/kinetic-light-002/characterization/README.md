# Profile characterization — executed host evidence

Executed on 8 December 2026 using the compiled C++ InstrumentPipeline, both
motion extractors, selected mapping profile, canonical encoder and decoder.
No physical IMU, WLED receiver, microphone, radio or LED was observed.

## Source binding

The sibling [manifest.json](manifest.json) contains the SHA-256 of every
inspected C++ source/header, the characterization script and the exact native
executable. The tested executable SHA-256 is
`4692069a5669d112fa5987309ceeec6a060d054d7597cf99ca76091439b8809a`.

This is an executed development-worktree snapshot. It must not be relabelled
as a later PR commit's test result without rebuilding and rerunning that commit.
The source-hash check confirmed that the files did not change during the run.

Reproduce with `scripts/characterize_kinetic_mapping.py` after building
`kinetic_probe`. Its four CSV sensor stimuli are generated deterministically
with two seconds of quiet lead-in, 200 Hz input, startup calibration and
50 Hz frame generation. Input hashes and generator identity are in the manifest.
The script reports **20 profile/stimulus cases and ten profile pairs: PASS**.

## Distinct shape after removing gain

Each pair receives the same 40-second synthetic phrase: a smooth tilt to
40 degrees, translation, a turn about gravity, eight impacts, repeated motion,
a return to the neutral pose and a quiet tail.

The comparisons below use common timestamps where both emitted synthetic
magnitudes are at least 8. Each 16-band vector is divided by its sum before
the L1 distance is computed. A pure scalar gain change would have distance
zero before quantization. The full table additionally reports cosine distance,
unit-RMS matched L2, 95th-percentile L1 and one-profile-only active frames.

| New-profile pair | Shared active frames | Mean normalized L1 (0–2) |
| --- | ---: | ---: |
| Ambient / Performance | 1,397 | 1.1330 |
| Ambient / Percussion | 431 | 1.6231 |
| Ambient / Orientation | 1,456 | 1.0250 |
| Performance / Percussion | 431 | 1.4649 |
| Performance / Orientation | 1,301 | 1.1758 |
| Percussion / Orientation | 431 | 1.3065 |

All six new-profile pairs exceed the explicit regression criterion of ten
shared active frames and mean normalized L1 at least 0.10. These measurements
show distinct spectral policies on this corpus. They do not score visual
appeal or certify distinct physical outcomes for every WLED effect.

See [normalized-shape-distances.csv](normalized-shape-distances.csv) for all
ten comparisons, including the accepted Balanced reference.

## Temporal response and sustained pose

The rotation step supplies 90 degrees/s about gravity from 2.0 to 6.0 seconds.
The reference magnitude is the emitted spectral RMS mean during 5.5–6.0 seconds.
Attack is the first crossing of 90% of that reference; release is the first
crossing below 10% after the step ends.

Held-pose level is the mean raw synthetic field during 12.0–14.0 seconds of
a 60-degree roll, reached through a smooth 2.0–4.0-second ramp.

| Profile | RMS attack to 90% | RMS release to 10% | Held 60° raw level (0–255) | Peaks in common phrase |
| --- | ---: | ---: | ---: | ---: |
| Balanced reference | Same generated frame | Same generated frame | 0.000 | 8 |
| Ambient | 1.060 s | 5.620 s | 0.703 (decaying tail) | 0 |
| Performance | 0.200 s | 1.080 s | 0.000 | 8 |
| Percussion | No steady-rotation response | No steady-rotation response | 0.000 | 27 |
| Orientation | No steady-rotation response | No steady-rotation response | 59.268 | 0 |

Ambient's slower attack/release and Percussion's event-only steady-rotation
behavior are deliberate differences. Orientation sustains pose control while
the motion-excited instruments return toward silence.

The aligned synthetic tap produced one generated peak in Balanced, Performance
and Percussion, and none in Ambient or Orientation. The peak appeared in the
same 20 ms generated-frame slot as the authored onset. This is **not physical
zero-latency evidence**: sensor acquisition, radio, receiver and display latency
are excluded.

See [profile-responses.csv](profile-responses.csv) for exact values, response
windows, maximum fields and all twenty cases. Blank response cells mean that
no relevant response was measured; they do not mean an instantaneous response.

## Limits

These results establish software semantics for fixed synthetic inputs. Actual
sensor noise, board axes, thresholds, handling style, Wi-Fi delivery and WLED
effect interpretation require the physical evaluation procedure. A receiver
may use only some packet fields, and its visible brightness or color need not
be monotonic in a particular synthetic field.

The legacy Balanced frame contract and nineteen new mapping tests passed
separately before this characterization run. The repository's integrated
qualification record owns final commit-specific native, Windows and firmware
build status.
