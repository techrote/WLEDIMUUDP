# Kinetic Lab — host evaluation and replay contract

Kinetic Lab runs the shared C++ `InstrumentPipeline` and canonical Audio Sync V2
encoder on timestamped sensor traces, then displays their actual outputs in a
local browser. It does not reproduce the firmware's motion or mapping algorithms
in JavaScript. It does not send Audio Sync traffic.

## Start the evaluator

The host requires Python 3.10 or later and a native `kinetic_probe` compiled for
its operating system. The running Python application has no third-party package
dependency. Building from source uses the repository's pinned development tools.

```powershell
python -m pip install -r requirements-dev.txt
python -m platformio run -e kinetic_probe
python tools/kinetic_lab/server.py --open
```

Windows output is `.pio/build/kinetic_probe/program.exe`; Linux/macOS output is
`.pio/build/kinetic_probe/program`. The bundle layout also supports
`tools/kinetic_probe.exe` or `tools/kinetic_probe`. The helper scripts in
`tools/kinetic_lab/` start the same server. They do not install dependencies,
connect to an IMU, change host networking or flash hardware.

The default URL is `http://127.0.0.1:8765/`. `--port 0` selects an available
port and prints the resulting address. `--engine PATH` is an explicit operator
command-line override, never a browser API.

If the native executable is absent or has an incompatible schema, startup fails
with build instructions. There is no JavaScript approximation presented as a
working firmware evaluator.

## What the instrument view shows

The five profile choices are `balanced`, `ambient`, `performance`, `percussion`
and `orientation`. Their names and version identities come from the native
engine. Profile mechanisms are described in `MOTION_MAPPING.md`.

| Control | Range | Meaning |
|---|---:|---|
| Sensitivity | 0.25–4 | Motion/gesture excitation scale in applicable new profiles |
| Output gain | 0–2 | Bounded emitted level and spectral gain in new profiles |
| Response | 0.25–4 | Higher values give faster attack/release behavior |
| Spectral movement | 0–1 | Depth of continuous spectral positioning |

Balanced-v1 ignores these four controls to preserve the accepted legacy output;
the UI disables them there. Orientation-v1 uses absolute tilt, so sensitivity
is additionally disabled for that profile. Its static tilt response is
intentional position control, not false microphone volume or a motion-energy
measurement. Gain zero is a mute only where the gain control is active.

The main panels expose:

- sixteen actual `fftResult` bytes on their `0..254` scale;
- native acceleration, angular speed, tilt, cadence and gesture features;
- raw/smoothed generated levels and sample/gesture/calibration timing;
- all Audio Sync fields, documented offsets, exact 44-byte hex and reserved bytes;
- generated-frame count, modelled emission eligibility and actual packets sent
  (always zero in this evaluator);
- exact CSV, native-executable and generated-packet SHA-256 identities.

Packet readouts are produced by decoding the canonical encoded bytes in C++.
They therefore include encoder sanitisation/clamping. The displayed spectrum
is not a frequency analysis performed by the browser.

When scrubbing through a gap, the last generated packet remains inspectable.
The UI labels it as historical once the cursor passes the expected packet
interval, and shows `NO CURRENT FRAME` and `LAST PEAK` instead of implying a
fresh transmission. Gesture recency advances with the cursor. This is a trace
inspection convention; it does not model a receiver's hold or fade behaviour.

The lighting panel is a generic ribbon or ring drawing from generated fields.
Its palette, geometry, brightness and motion are illustrative. It is not a
stock-WLED effect implementation, does not predict a particular receiver's
appearance and is not physical validation.

## Synthetic scores and gesture recording

`tools/kinetic_lab/fixtures.py` authors deterministic **sensor stimuli** only.
A counter-based seed controls small synthetic sensor noise. Metadata records
generator identity, seed, units and nominal sample period.

| Score | Stimulus |
|---|---|
| Tidal arc | Slow tilting, gentle translation and quiet release |
| Handheld phrase | Rotation, flick-like movements, spin and impacts |
| Pulse study | Accented impacts and paired taps at an editable tempo |
| Pose orbit | Tilt movement, a held orientation and return to neutral |
| Quiet reference | Low deterministic noise around a stationary level pose |
| Interrupted gesture | Invalid input interval and a timestamp gap |
| Four movements | Composite input for comparisons across all profiles |

Roll/pitch and angular rates are authored consistently with body-frame gravity.
These remain idealised stimuli, not calibrated biomechanical or rigid-body
experiments. Intensity/tempo edits create new input; mapping-control edits
replay the same input through a changed mapping.

The gesture pad records pointer/keyboard-authored tilt, optional spin around
gravity and explicit impact pulses at a nominal 200 Hz. It inserts a two-second
synthetic stationary lead-in. The hypothetical angular rate is bounded; all
subsequent feature extraction remains native C++.

Recording stops at 30 seconds or when the browser tab becomes hidden. A delayed
browser does not manufacture a backlog of observed input: long scheduling
pauses retain timestamp gaps. Pad recordings always have `source.kind =
"synthetic"`. No device-orientation or microphone permission is requested.

## Trace schema and provenance

The CSV header is exact:

```csv
timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid
```

Timestamps are monotonic integer microseconds. Acceleration is in g and angular
rate in degrees per second. `valid` is exactly `0` or `1`; invalid rows remain
explicit failures, not replacements with invented motion.

CSV must have at most 30,000 sensor rows and span at most 120 seconds. Timestamps
must fit browser numbers' exact integer range (`0..9007199254740991`).
Components must be finite, with acceleration in `[-32,32] g` and gyro in
`[-4096,4096] deg/s`, matching the portable kinetic input guard. These are
parser/core bounds, not a claim that the reference sensor's configured
±8 g / ±1024 dps hardware can measure that range.

Empty/comment lines beginning with `#` are permitted, with a total bound of
256. Individual lines are limited to 512 bytes. Extra columns, duplicate or
backwards timestamps, invalid flags, NaN/Infinity and an invalid header reject
the entire replay before any output is emitted.

For source identity and recorded calibration, use a JSON wrapper:

```json
{
  "schema": "wledimuudp.imu-trace.v1",
  "title": "A recorded motion study",
  "source": {
    "kind": "captured",
    "description": "Describe the sensor, firmware revision and capture conditions."
  },
  "calibration": {
    "gyro_bias_dps": [0.1, -0.05, 0.03],
    "gravity_reference_g": 1.0,
    "accel_noise_floor_g": 0.003,
    "gyro_noise_floor_dps": 0.15
  },
  "csv": "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid\n0,0,0,1,0,0,0,1\n"
}
```

This is a schema illustration, not physical capture evidence. Source kinds are
`synthetic`, `captured` and `unknown`. An imported wrapper carries supplied
provenance but is not authenticated. Raw CSV import remains `unknown`.

Importing a sensor trace keeps the currently selected profile and response
controls, so the same capture can be compared across instruments. Use its
recorded public configuration when you want those original settings. Importing
a saved experiment restores its profile, controls, calibration policy and
transport model together.

`scripts/record_imu.py` provides bounded binary serial recording through the
firmware's explicit trace mode. Recording/replay retain sensor data independently
of Wi-Fi credentials. Recorded IMU input still generates a **synthetic** spectrum;
recording a sensor does not turn its control signal into microphone audio.

## Calibration, clocks and validity

Every replay starts with fresh motion/mapping state. It evaluates supplied
samples repeatably; it does not reconstruct hidden filter history before capture.

The default `auto` policy uses recorded calibration if present, otherwise the
same qualified 256-sample startup calibration as firmware. The UI also permits
explicit startup or reference calibration. Reference calibration is labelled
and is never represented as successful physical calibration.

The native output records the **effective** calibration after the selected
extractor's bounded sanitisation. Final calibration exposes any adaptive change.
A capture can begin after the live firmware has warmed its filters; fresh replay
can therefore produce an initial transient. This limitation accompanies exports.

Replay merges an ideal packet clock with the supplied sensor clock:

- period is `ceil(1,000,000 / configured_rate_hz)` microseconds, at 1–50 Hz;
- a packet tick preceding a sample sees only earlier accepted sensor state;
- a coincident sample is processed first, matching firmware service ordering;
- shared pipeline validity/freshness gates remain active;
- features older than 100 ms cannot generate a packet;
- sensor gaps retain real timestamps and appear in the event log.

Packet and feature/sensor timestamps are exported separately. A 224 Hz input
does not accidentally reduce a 50 Hz replay to approximately 44.8 Hz by
rounding each packet deadline up to the next sensor sample.

This is a labelled software scheduling model, not a measurement of ESP32
latency, I2C rate, serial completeness or Wi-Fi delivery. Captured sample
timestamps survive replay, while packet-clock phase starts fresh at trace origin.

## Outage model and stock-WLED boundary

The optional outage interval changes only the shared firmware emission-
eligibility decision. Mapping still progresses, so reconnect cannot delay an
old impact into a later packet. Generated packet bytes are identical with and
without the model; eligible/suppressed counts differ.

There is no UDP sender in the evaluator. `host_probe` remains the separate,
explicitly invoked network diagnostic tool. The evaluator does not change the
44-byte ABI or add private sequence fields, acknowledgements, retransmission,
custom effects or receiver patches.

ABI and upstream provenance remain in `WLED_AUDIO_SYNC_V2.md` and `SOURCES.md`.
LAN delivery, receiver configuration and visible response require named
physical observations. The procedures in `HOST_PROBE.md` and the kinetic
physical evaluation document establish that boundary.

## Save, replay and transfer settings

**Save experiment** downloads `wledimuudp.kinetic-experiment.v1`: the exact
sensor trace/source metadata, controls, calibration policy, outage model and
hashes from the completed run. Import restores those controls and replays the
source. The JSON experiment is the canonical evaluator save.

**Save sensor trace** downloads input JSON. **Save replay evidence** downloads
native fields, events, summary and exact packet hex. **Save packets** downloads
concatenated 44-byte generated packets for the existing decoder. That stream
includes packets suppressed by the optional model; it is generation evidence,
not a transmission claim. Replay JSON retains per-packet timing and eligibility.

**Firmware settings** downloads only the four validated public controls in
`namespace wledimuudp::instrument_settings`:

```cpp
inline constexpr float kSensitivity = 1.0F;
inline constexpr float kOutputGain = 1.0F;
inline constexpr float kResponse = 1.0F;
inline constexpr float kSpectralMotion = 0.7F;
```

Copy the download to ignored `config/instrument.local.hpp` and rebuild the
chosen PlatformIO profile. The selected profile is a comment; boot profile
selection remains in the build environment, with serial keys 1–5 also available.
The file contains no Wi-Fi credentials and never installs or flashes firmware.

The native CLI also works without a browser:

```powershell
.\.pio\build\kinetic_probe\program.exe --describe
.\.pio\build\kinetic_probe\program.exe replay --input fixtures\kinetic\sway.csv --profile ambient --source synthetic
```

Without `--input`, CSV is read from standard input. Output is newline-delimited
JSON containing `meta`, `event`, `frame` and `summary` records. Recorded
calibration is supplied with
`--calibration-values bx,by,bz,gravity_g,accel_noise_g,gyro_noise_dps`.
Do not combine it with `--calibration startup` or `--calibration reference`.

## Host resource and credential boundaries

The server binds only to `127.0.0.1`, validates Host and Origin, rejects
cross-site requests, requires a per-launch token for POST, serves a fixed
static-file allowlist and sets same-origin/CSP protections. No browser-selected
file paths, executables or shell commands are accepted. Uploads remain in memory
and are not automatically persisted.

Requests are capped at 4 MiB, CSV at 3 MiB, native work at 15 seconds per replay
and output at 32 MiB. Sequential handling bounds subprocess concurrency.
Comparison performs five bounded runs over one validated trace; plotted curves
may be downsampled to 600 recorded points. Inspect a profile for full replay.

The application does not read `wifi.local.hpp`, collect credentials, connect to
cloud services, request sensor/audio permission, change host networking, open
an Audio Sync socket or flash hardware. Its token is not a remote-access
authentication scheme; the server is designed for loopback use only.

## Reproducible verification

After compiling the native engine:

```sh
python -m unittest discover -s tools/kinetic_lab -p 'test_*.py' -v
```

`KINETIC_PROBE` selects an explicit binary. Tests require the actual engine;
there is no mocked mapping. Coverage includes exact fields/bytes, determinism,
all profiles, dual clocks/no future samples, bounded cadence, outages,
invalid/stale inputs, calibration, parser limits and real loopback HTTP security.

Optional browser qualification requires Playwright in the test environment:

```sh
KINETIC_PROBE=.pio/build/kinetic_probe/program node tools/kinetic_lab/browser_smoke.cjs --spawn dist/evidence/kinetic-browser
```

`--spawn` starts a temporary loopback server with the selected native engine and
stops it when qualification finishes. An existing evaluator URL can be supplied
instead. `KINETIC_PYTHON` selects the test server interpreter.

`KINETIC_BROWSER=firefox` selects Firefox; Chromium is the default.
`KINETIC_PLAYWRIGHT_MODULE` and `KINETIC_BROWSER_EXECUTABLE` support explicit
installed test dependencies. The script exercises playback/scrubbing, inactive
controls, native gain changes, profile comparison, exact byte equivalence,
packet-export hashes, settings/experiment exports and experiment reimport,
outage modelling, historical-frame labels, gesture recording, imports, invalid-input handling,
JavaScript/CSP errors and 1920×1080 / narrow layout.

Screenshots can exist from intermediate steps; a PASS report is written only
after all checks finish. Linux browser automation is Linux software evidence,
not Windows desktop or physical WLED observation. Test counts, source identities
and artifact hashes belong in the mission/CI evidence record.
