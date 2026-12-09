# WLEDIMUUDP — Kinetic Light

A standalone **IMU → synthetic WLED Audio Sync V2 → stock WLED** motion instrument.

Current project release: **0.1.0**. This branch adds the experimental **KINETIC-LIGHT-RENAISSANCE-002** instrument collection. The Waveshare ESP32-S3-Matrix/QMI8658 sender supplies motion-derived control data to existing stock WLED audio-reactive effects. No microphone is sampled; the sender's RGB matrix is unused.

**Start with Kinetic Lab below.** It evaluates the actual C++ firmware pipeline and canonical packet encoder without hardware. The spectrum is synthetic and its lighting preview is explicitly illustrative. Physical receiver, sensor, perceptual and end-to-end latency acceptance remain pending until the [bench procedure](docs/rag/KINETIC_PHYSICAL_EVALUATION.md) is performed and recorded.

## Five selectable instruments

| Serial key | Profile / CLI slug | Intended playing response | Firmware environment |
|---|---|---|---|
| `1` | **Balanced-v1** / `balanced` | Accepted baseline: four semantic translation, rotation, shake and impact groups; fixed constants | `esp32s3` |
| `2` | **AmbientFlow-v1** / `ambient` | Broad moving spectral shapes, gentle gesture accents, slow attack and long release | `esp32s3_ambient` |
| `3` | **KineticPerformance-v1** / `performance` | Faster handheld response, directional rotational sweep, translation body, flick/tap accents and shake texture | `esp32s3_performance` |
| `4` | **Percussion-v1** / `percussion` | Short body/bright attack, double-tap accents and beats from qualified actual oscillation crossings | `esp32s3_percussion` |
| `5` | **Orientation-v1** / `orientation` | Quiet sustained pose control with a neutral deadband and continuous gravity-vector spectral placement | `esp32s3_orientation` |

Every image supports runtime selection of all five instruments. The build environment selects only the boot default. Balanced retains its original numerical mapping. **Orientation deliberately sustains output while a non-neutral pose is held**; this is an explicit opt-in exception to the baseline's resting-silence behavior. Ambient has a long, decaying tail. Profile selection clears accents while retaining warm motion estimates.

These are differentiated algorithms, not five gain presets. The committed [synthetic characterization](docs/rag/KINETIC_MAPPING.md#comparative-characterization) removes overall gain before comparing spectral shape. On its rotation-step stimulus, Ambient reached 90% response in 1.06 s and released to 10% in 5.62 s, versus Performance's 0.20 s and 1.08 s. These are host replay envelope measurements, not observed lighting latency.

## Run the interactive evaluator

Use Python **3.12**. Install the pinned PlatformIO **6.1.18** and clang-format **18.1.8**, then build the native engine:

```sh
python -m pip install -r requirements-dev.txt
python scripts/bootstrap.py --check
python -m platformio run -j 2 -e kinetic_probe
python tools/kinetic_lab/server.py --open
```

Open the printed `http://127.0.0.1:8765/` address if a browser does not open automatically. Windows uses the same commands and discovers `program.exe`. Qualified distributable bundles include the native engine, so their launchers require Python but no compiler; see [bundle instructions](docs/rag/KINETIC_PACKAGING.md).

Kinetic Lab provides:

- deterministic motion scores and a pointer/keyboard pad that authors **synthetic IMU samples**;
- file import, playback, scrubbing, loop/speed controls and a five-profile comparison;
- actual C++ generated level, peak, 16 bands, magnitude, major peak and the complete **44-byte packet**;
- hoverable packet offsets, engine/trace/packet provenance, calibration mode and sample age;
- an explicitly illustrative ribbon/ring preview, with no claim to emulate a WLED effect;
- an outage **eligibility model** that never sends network packets;
- trace, experiment, replay and packet exports, plus a credential-free instrument header.

The local HTTP server binds only to loopback and runs a fixed native engine with bounded inputs. It never opens an Audio Sync UDP sender, asks for Wi-Fi credentials or flashes hardware. Imported bare CSV has **unknown origin** until supplied with trustworthy provenance. Recorded calibration restarts fresh filters; it is not a snapshot of a running device's hidden state.

The detailed CLI, trace schema, bounds and browser qualification contract are in [Kinetic Lab](docs/rag/KINETIC_LAB.md).

## Build and qualify firmware

The pinned firmware platform is `espressif32@6.7.0` / Arduino-ESP32 `2.0.16`, with the reference Matrix's explicit **4 MB flash layout and native USB serial**. The packaged applications are checked for the correct ESP32-S3/4 MB image header.

```sh
python scripts/release_check.py
python scripts/check_format.py
python -m platformio test -e native
python -m platformio run -j 2 -e host_probe -e mapping_probe -e kinetic_probe
python -m unittest discover -s tools/kinetic_lab -p 'test_*.py' -v
python -m unittest discover -s scripts/tests -p 'test_*.py' -v
python -m platformio run -j 2 -e esp32s3 -e esp32s3_ambient -e esp32s3_performance -e esp32s3_percussion -e esp32s3_orientation
```

CI performs clean Linux and Windows qualification, actual native/HTTP replay checks, desktop/mobile browser checks and five firmware builds. Exact results and source-bound artifacts belong to the corresponding CI run; a source document alone does not assert that a future run passed. [Testing and evidence](docs/rag/TESTING_AND_CI.md) distinguishes automated, simulated and physical results.

## Configure and operate the reference sender

Create the ignored credential file without overwriting existing settings:

```sh
python scripts/bootstrap.py --init-config
```

Edit `config/wifi.local.hpp`: replace only your local SSID/password and, if needed, multicast target, port or rate. The default is `239.0.0.1:11988`, with a **1–50 Hz** allowed packet rate. Committed and CI-built images contain `CHANGE_ME` sentinels and intentionally do not join Wi-Fi. Build your own image with private settings before a manual upload.

Public expressive controls live separately in `config/instrument.example.hpp`. Copy it to ignored `config/instrument.local.hpp`, or export that file from Kinetic Lab. It contains sensitivity `0.25..4`, output gain `0..2`, response `0.25..4` and spectral movement `0..1`. Balanced ignores these controls; Orientation ignores motion sensitivity. The profile is selected by build environment or serial key, not the exported header.

**Manual operator step:** after checking the board, port, power and selected profile, upload explicitly. Replace `<PORT>` and choose the desired environment:

```sh
python -m platformio run -e esp32s3_performance -t upload --upload-port <PORT>
python -m platformio device monitor -p <PORT> -b 115200
```

Keep the board still until startup calibration is accepted. Runtime serial controls:

| Key | Action |
|---|---|
| `1`–`5` | Select instrument; clears pending accents, retains warm orientation/motion filters |
| `+` / `-` | Increase/decrease sensitivity where applicable |
| `[` / `]` | Decrease/increase expressive profile output gain |
| `d` / `l` | Known-frame diagnostic mode / live motion mode |
| `r` | Request fresh stationary calibration |
| `?` | Show commands |
| `T` / `t` | Start / stop optional binary sensor trace; recorder normally handles these |

Runtime controls are volatile. Default diagnostics are bounded at 1 Hz; raw tracing is opt-in and suppresses normal serial text while active. Invalid or stale sensor input suppresses live packets. Wi-Fi loss does not freeze motion/mapping state or queue old impacts for reconnection. The scheduler enforces minimum spacing from actual emission, skips backlog and never intentionally exceeds 50 packets/s.

## Prove stock WLED and the network first

Use a stock WLED build that includes Audio Reactive support. Configure Audio Sync **Receive** on port `11988` and a LAN allowing multicast between clients. Begin at low brightness and with a comfortable effect; effect, palette, speed and intensity affect the visual result.

Inspect a deterministic packet without sending it:

```sh
.pio/build/host_probe/program send --dry-run --pattern single-band --frames 4
```

On Windows the executable is `.pio/build/host_probe/program.exe`. Once the operator is ready for live lighting, send bounded known patterns:

```sh
.pio/build/host_probe/program send --pattern single-band --frames 320
.pio/build/host_probe/program send --pattern peak-pulse --frames 80
.pio/build/host_probe/program send --pattern ramp --frames 160
```

If these fail, inspect receive configuration, packet presence, firewall/AP isolation and multicast forwarding before tuning motion. Firmware serial `d` then proves its known-frame transport path; `l` returns to motion. [Host probe](docs/rag/HOST_PROBE.md) and the [physical procedure](docs/rag/KINETIC_PHYSICAL_EVALUATION.md) give the complete sequence.

## Record and replay sensor traces

The optional recorder requires `pyserial==3.5` for actual serial capture; offline decoding uses only Python's standard library. Select the port explicitly after calibration:

```sh
python -m pip install pyserial==3.5
python scripts/record_imu.py --port <PORT> --seconds 20 --output motion-session.json
```

It sends only trace start/stop commands. Opening a serial device can still reset it on some USB/driver combinations; the script does not upload or intentionally reset firmware. Capture is bounded, CRC checked, reports missing sequences and excludes credentials. Load the JSON in Kinetic Lab to replay with its recorded calibration. The serial `WIMU` format is **separate from the unchanged WLED packet format**.

Fourteen committed synthetic CSV fixtures, with hashes and explicit provenance, live in [fixtures/kinetic](fixtures/kinetic/). The invalid-range fixture is intentionally rejected by the strict host importer and is used directly in native adversarial tests. [Numerical evidence](docs/rag/KINETIC_NUMERICAL_EVIDENCE.md) includes repeatability, bounds, rate and recovery checks, plus an accelerated synthetic two-hour bias experiment. It does not claim two hours of physical operation.

## Protocol and evidence

The canonical encoder remains the sole serializer: **44 bytes**, `00002\0`, little-endian binary32 floats, peak at offset 16, sixteen `0..254` bands at 18–33, magnitude at 36 and major peak at 40. Reserved bytes stay zero. No extension, acknowledgement, proprietary receiver or raw RGB stream is added. [Protocol provenance](docs/rag/WLED_AUDIO_SYNC_V2.md) pins the inspected upstream source.

The [mission record](docs/rag/KINETIC_LIGHT_002.md) ties implementation decisions to evidence and remaining acceptance work. The [architecture](docs/rag/ARCHITECTURE.md), [motion contract](docs/rag/KINETIC_MOTION.md), [mapping contract](docs/rag/KINETIC_MAPPING.md), [packaging](docs/rag/KINETIC_PACKAGING.md), [release baseline](docs/rag/RELEASE.md) and [changelog](CHANGELOG.md) describe the complete system. `VERSION` remains `0.1.0`; this experimental branch is not a declaration of a newly accepted release.
