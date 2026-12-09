# KINETIC-LIGHT-RENAISSANCE-002 — implementation and evidence

## Mission and acceptance boundary

This user-directed extension develops the accepted 0.1.0 IMU-to-stock-WLED bridge into a collection of motion instruments. Work is reviewed in [PR #15](https://github.com/techrote/WLEDIMUUDP/pull/15), based on `9ea807c52ae5170ef568a3bc4114dd11e198ebab`. Exactly three actual specialists cover motion analysis, synthetic-spectrum mapping and evaluator/replay qualification, with a parent integrating firmware, protocol, network, provenance and delivery.

The deliverables are selectable instruments, the real shared C++ host/firmware pipeline, an interactive evaluator showing canonical packet fields, bounded recording/replay, replay fixtures, compiled firmware/host artifacts and a manual physical evaluation procedure. Synthetic spectra are never microphone measurements. The browser's ribbon/ring is illustrative and is not a stock-WLED renderer. No device has been flashed in this engineering session and no physical lighting behavior has been observed or claimed.

`VERSION` remains 0.1.0. `KINETIC-LIGHT-002` is the experimental instrument identity. Keep this branch reviewable pending the physical acceptance record; a compiled image is not evidence that an effect looks or feels right.

## Instrument choices

| Instrument | Motion interpretation | Temporal/spectral response | Deliberate limits |
|---|---|---|---|
| Balanced-v1 | Accepted legacy features | Four semantic four-band groups | Frozen numerical mapping; extra expressive controls inactive |
| AmbientFlow-v1 | Broad motion/tilt shaping, restrained gestures | Slow attack, long release, broad moving formants | No one-shot peak flags; a tail is expected after motion |
| KineticPerformance-v1 | Translation, directional rotation, shake and gestures | Faster envelopes, moving spectral emphasis, tap/flick accents | Bounded fresh-event excitation; no stale accents on recovery |
| Percussion-v1 | Impacts, double-tap and qualified actual oscillation crossings | Separate low body/bright attack, controlled decay and rhythmic excitation | Extrapolated phase never invents a new beat; peak refractory gate |
| Orientation-v1 | Confidence-qualified normalized gravity vector | Quiet sustained held-pose response and continuous spectral placement | No absolute heading; motion sensitivity inactive; no peak flags |

All boot images contain every profile. Serial keys 1–5 select them; build environments select the boot default. Selection resets mapper envelopes/event consumption, retains both warm extractors, and requires the next valid sample before exposing features. Public controls are bounded and credential-free. Runtime changes are volatile.

## Motion analysis and physical meaning

The new extractor predicts gravity using gyro integration and corrects it only when accelerometer evidence is suitable. It derives linear acceleration, jerk, angular speed/acceleration and squared angular-speed activity, impacts, tap/double-tap/flick/spin/shake/sway heuristics, stillness/confidence and oscillation timing. Persistent event sequences and timestamps let a slower packet clock distinguish a new event from an old latch. A qualified oscillation crossing has its own identity; spectral phase can evolve smoothly without becoming an invented strike.

Gravity-derived roll/pitch are tilt estimates. There is no magnetometer or externally referenced yaw. The rotation-energy field is a feature proxy, not measured mechanical energy in joules. Accelerometer gravity and sustained translation are not fully identifiable during arbitrary motion. These limitations are carried into the UI and physical procedure.

Conservative adaptive calibration uses quiet raw corrected gyro, linear acceleration, jerk and angular-acceleration gates, a two-second dwell, a 30-second time constant, bounded correction rate and a bounded offset from startup calibration. Deliberate one-degree-per-second spin is excluded in the synthetic bias experiment. Sub-threshold very slow yaw can still be indistinguishable from bias; the implementation does not claim to solve that observability limit.

Input is finite, range checked and monotonic. The kinetic extractor rejects intervals below 250 microseconds, clears temporal history after a gap above 100 milliseconds and publishes persistent gap identity. The integration pipeline separately suppresses generation when selected features are invalid, in the future or more than 100 milliseconds old. Its common validation protects both the selected and inactive warm extractor.

Detailed equations, constants and tests are in `KINETIC_MOTION.md` and `KINETIC_MAPPING.md`.

## Network and exact stock protocol

The sole canonical encoder still emits Audio Sync V2: 44 bytes, `00002` plus NUL, explicit little-endian IEEE-754 floats, five zero reserved bytes and sixteen bounded synthetic bands. No sequence, timestamp, acknowledgement, retransmission or proprietary receiver extension is added. WLED main commit `1369d27be2e85d309f78e6c11e021ffde767f97e` was inspected on 2026-12-08; `WLED_AUDIO_SYNC_V2.md` and `SOURCES.md` record the exact upstream file/blob and official documentation.

An existing scheduling edge case was corrected: anchoring to an ideal phase could allow a delayed send followed closely by the next phase tick. The rate gate now anchors to actual elapsed time, and firmware defers from transmission completion. The period uses ceiling division at non-divisor rates. Slow work skips backlog instead of producing catch-up packets. The host sender follows the same minimum-spacing policy. A partial UDP write is aborted and cannot be finalized as a short Audio Sync datagram.

Wi-Fi disconnection suppresses emission, not motion or mapper progression. Profile/recalibration changes retain the outer send cadence. Invalid samples notify mapping even on a tick where no packet is generated. Diagnostic mode is explicit and uses a known frame; the live pipeline continues to consume motion so returning live cannot replay a queued impact. Real RF delivery and receiver processing remain observable bench questions.

The hardware-source audit also corrected two inherited generic-board defaults: the Matrix requires the documented 4 MB flash layout and native USB serial, while the generic N8 target used 8 MB and UART Serial. Actual initial image headers confirmed the size mismatch. Final images are checked for 4 MB in packaging. The USB path uses fixed complete-message buffers, capacity/connection guards and a small positive driver timeout; its physical throughput/latency remains unobserved.

## Host evaluator and trace truth

The C++ `kinetic_probe` is compiled from the same portable pipeline as the firmware. Replay merges independent ideal sensor and packet clocks: packet ticks before a sample use only past data, and equal-time ticks process the sample first. Every displayed field is decoded from the actual canonical packet bytes. The engine, input trace and packet stream have hashes; the server rejects replacing its engine binary during a session without restart.

The evaluator supports deterministic synthetic scores, an authoring pad, imported sensor data, profile comparison, playback/scrubbing, illustrative response, public configuration exports and a modelled outage window. It binds only to localhost. Fixed engine selection, request/CSV/output/time bounds, strict host/origin checks and a per-launch token constrain its process boundary. It sends zero Audio Sync packets. Bare CSV provenance stays unknown; the UI does not upgrade it into a captured physical trace.

The optional serial recorder uses a separate 44-byte WIMU v1 record with CRC16-CCITT, timestamp, six floats, sequence and validity. It reports dropped/corrupt records and records public calibration/control metadata. It sends trace commands only and refuses to overwrite a recording. Capture requires an explicitly named port; no flashing is performed. Replays restart filters from the supplied calibration. They do not reconstruct prior hidden device state, packet phase, host scheduling or the WLED receiver's state. See `KINETIC_LAB.md` and the physical procedure.

Fourteen committed synthetic fixtures contain 26,800 samples with a SHA-256/provenance manifest. They cover rest, pose, translation, rotation, taps, impacts, oscillation, discontinuities and numeric adversity. The invalid-range CSV is a deliberate rejection input for the strict importer and is processed directly only in the native adversarial harness.

## Executed development evidence

The committed evidence is explicitly a development-worktree record with exact source/executable hashes. Formatting and subsequent integration revisions are not silently relabelled as that tested snapshot. The final CI run and bundle manifest bind their own exact source head/tree.

| Evidence | Executed development result | What it establishes |
|---|---|---|
| Native suites | Original 61 plus 26 kinetic-motion, 19 kinetic-mapping and 17 pipeline cases | Deterministic core regressions; final unified count in source-head CI |
| Motion sanitizers | Motion suite passed AddressSanitizer and UndefinedBehaviorSanitizer; leak detection disabled in the constrained executor | No detected memory/undefined-behavior faults in that executed motion suite; not a leak check |
| Numerical corpus | 300 scenario/profile/rate combinations, replayed twice; 312,120 canonical packets and 2,904,320 sensor samples per pass | Repeatability, finite/bounded fields, reserved bytes, rate spacing, decoder agreement and recovery on the corpus |
| Bias experiment | Two simulated hours / 1,440,000 samples; adaptive vector RMSE 0.0331039172 dps versus frozen 0.199759691 dps | About 6.03-fold lower error on that synthetic drift model; zero adaptation admissions in 48,000 deliberate-spin samples |
| Mapping characterization | 20 profile/stimulus cases; ten profile pairs; six new-profile pair distances 1.025–1.623 after gain normalization | Differentiated spectral shape on fixed input; distance scale 0–2 |
| Envelope characterization | Ambient attack/release 1.060/5.620 s; Performance 0.200/1.080 s | Host synthetic response to the defined rotation-step stimulus; no physical latency claim |
| Native/HTTP evaluator | Actual engine/HTTP tests executed, including exact bytes, strict parser, independent clocks and no network emission | Functional host correctness at the recorded engine hash; current count in CI |

Repeatability is scoped to the same executable, input and controls. Floating-point math and final packet bits can differ across compiler/libm/architecture builds; the canonical layout and per-build invariants remain locked. Host CPU measurements are separately labelled by CPU/compiler. A simulated two-hour experiment ran in about 19 seconds of host wall time. It is neither a two-hour physical soak nor ESP32 CPU profiling.

## Qualification and delivery

The required final source-head gates are formatting/credential hygiene, all native suites, all three native host tools, actual evaluator/HTTP tests, recorder/package tests, desktop/mobile Chromium and Firefox checks, five ESP32-S3 builds, portable Windows execution and complete Linux/Windows source-bound bundles. CI uploads browser reports/screenshots and firmware/evaluator artifacts. Missing artifacts fail packaging; a browser screenshot without its final PASS report is partial evidence.

`KINETIC_PACKAGING.md` defines exact commands, manifest/source binding, credential exclusions and Python requirements. Firmware contains placeholder credentials; operators privately rebuild before a deliberate manual upload. All five firmware images are target-specific for the documented reference board. No guessed flash offsets or unattended flashing are supplied.

`KINETIC_PHYSICAL_EVALUATION.md` contains receiver-first setup, controlled motion/effect trials, axes/calibration checks, packet timing and outage tests, trace recording, observation templates and stop conditions. Its rows begin **UNPERFORMED**. Actual IMU noise/rates, effect quality, comfortable responsiveness, LED latency, multicast loss/recovery and multiple receivers require those observations before physical acceptance.
