# Changelog

WLEDIMUUDP uses semantic project versions (`MAJOR.MINOR.PATCH`) independently from the WLED Audio Sync protocol version and the motion-mapping profile version.

- **MAJOR**: incompatible project-level configuration/runtime contract change.
- **MINOR**: backward-compatible functionality, supported hardware/profile expansion, or materially new release capability.
- **PATCH**: backward-compatible fixes, documentation, diagnostics, packaging, or tuning that does not change the declared protocol/profile contract.

Protocol and mapper identities are reported separately because a project release can change without changing `AudioSync-V2/00002` or `Balanced-v1`.

## Unreleased — KINETIC-LIGHT-RENAISSANCE-002

- Four opt-in synthetic-spectrum instruments: Ambient, Performance, Percussion and Orientation; preserved Balanced-v1 mapping and exact stock Audio Sync V2 ABI.
- Kinetic motion features, guarded tilt estimation, temporal gestures/oscillation, stillness and bounded adaptive gyro bias correction.
- Shared warm firmware/host pipeline, strict stale/invalid handling, minimum packet spacing after delays, UDP short-write abort and no reconnect catch-up.
- Actual-packet offline Kinetic Lab, profile comparisons, synthetic score/pad input, illustrative lighting and provenance-aware trace/config exports.
- Explicit serial sensor recording with CRC and sequence-loss accounting, replayable synthetic fixtures and numerical characterization.
- Corrected inherited reference-board defaults to 4 MB flash/partitions and native USB CDC; complete-message telemetry buffering and backpressure drops protect acquisition.
- Five selectable boot images, Linux/Windows qualification and source-bound experimental bundles; manual physical procedure and unperformed observation ledger.

Physical lighting, live IMU, RF recovery and end-to-end latency remain pending until recorded. This branch does not change `VERSION` or declare a new accepted release.

## 0.1.0 — 2026-09-17

Initial hardened release baseline.

- exact, host-tested WLED Audio Sync V2 encoder/decoder and deterministic host probe;
- deterministic IMU motion feature core and Balanced-v1 synthetic spectrum mapping;
- Waveshare ESP32-S3-Matrix + QMI8658/QMI8658C reference sender;
- Wi-Fi multicast sender with reconnect-safe mapper progression and bounded diagnostics;
- safe ignored local credential/configuration workflow;
- stock-WLED receiver/troubleshooting procedure and explicit pending physical compatibility matrix;
- clean-checkout bootstrap/release checks;
- reproducible CI release bundle containing firmware, Linux host tools, safe configuration template, manifest and release documentation.

Physical stock-WLED effect testing, live sensor characterization, board-axis confirmation and network-specific multicast observations remain pending evidence where marked in `docs/rag/WU006_IMPLEMENTATION.md`; they are not implied by this release version.
