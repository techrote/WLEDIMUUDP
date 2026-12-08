"""Deterministic synthetic IMU scores for Kinetic Lab.

Only the sensor stimulus is authored here. Motion extraction, gesture recognition,
mapping and packet encoding always run in the compiled firmware C++ libraries.
"""
from __future__ import annotations

import math

CSV_HEADER = "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid"
TRACE_SCHEMA = "wledimuudp.imu-trace.v1"
GENERATOR = "kinetic-scores-v1"
SAMPLE_PERIOD_US = 4460
SCORES = (
    {"id": "ambient", "name": "Tidal arc", "description": "Slow tilting, gentle translation and a long quiet release.", "profile": "ambient"},
    {"id": "performance", "name": "Handheld phrase", "description": "Flicks, a spin, taps and broad gestures in one expressive phrase.", "profile": "performance"},
    {"id": "percussion", "name": "Pulse study", "description": "Accented impacts and paired taps at an editable tempo.", "profile": "percussion"},
    {"id": "orientation", "name": "Tilt compass", "description": "An orientation orbit, a held tilt and an unforced return to stillness.", "profile": "orientation"},
    {"id": "still", "name": "Quiet reference", "description": "Seeded low sensor noise around level stationary gravity.", "profile": "balanced"},
    {"id": "recovery", "name": "Interrupted gesture", "description": "Motion interrupted by invalid samples and a timestamp gap.", "profile": "performance"},
    {"id": "showcase", "name": "Four movements", "description": "Ambient motion, handheld rotation, percussion and a quiet finale.", "profile": "performance"},
)


def _number(value: object, name: str, low: float, high: float) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a number")
    value = float(value)
    if not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"{name} must be within {low:g}..{high:g}")
    return value


def _smooth(value: float) -> float:
    x = max(0.0, min(1.0, value))
    return x * x * (3.0 - 2.0 * x)


def _window(t: float, start: float, end: float, fade: float = 0.65) -> float:
    return _smooth((t - start) / fade) * _smooth((end - t) / fade)


def _noise(seed: int, index: int, channel: int) -> float:
    # Counter-based integer mixer: no mutable RNG or platform random module.
    x = (seed ^ (index * 0x9E3779B9) ^ ((channel + 1) * 0x85EBCA6B)) & 0xFFFFFFFF
    x ^= x >> 16
    x = (x * 0x7FEB352D) & 0xFFFFFFFF
    x ^= x >> 15
    x = (x * 0x846CA68B) & 0xFFFFFFFF
    x ^= x >> 16
    return (x / 0xFFFFFFFF) * 2.0 - 1.0


def _angles(score: str, t: float, end: float, intensity: float, tempo: float) -> tuple[float, float]:
    """Return authored roll and pitch in radians, with a quiet calibration lead-in."""
    active_end = max(4.0, end - 3.0)
    window = _window(t, 2.0, active_end)
    u = max(0.0, t - 2.0)
    if score == "still":
        return 0.0, 0.0
    if score == "ambient":
        roll = 32.0 * math.sin(math.tau * 0.14 * u)
        pitch = 20.0 * math.sin(math.tau * 0.09 * u)
    elif score == "orientation":
        hold_start = max(4.0, active_end * 0.58)
        blend = _smooth((t - hold_start) / 0.6)
        roll = (1.0 - blend) * 42.0 * math.sin(math.tau * 0.17 * u) + blend * 32.0
        pitch = (1.0 - blend) * 27.0 * math.sin(math.tau * 0.11 * u) - blend * 24.0
    elif score == "percussion":
        roll = 9.0 * math.sin(math.tau * tempo / 120.0 * u)
        pitch = 7.0 * math.sin(math.tau * 0.2 * u)
    elif score in ("performance", "recovery"):
        roll = 24.0 * math.sin(math.tau * 0.48 * u)
        pitch = 18.0 * math.sin(math.tau * 0.31 * u)
        roll += 18.0 * math.sin(math.tau * 1.15 * u) * _window(t, 3.0, 5.5, 0.22)
    else:
        # The four score sections use absolute fractions of the active interval.
        span = max(1.0, active_end - 2.0)
        q = u / span
        ambient = _window(q, 0.0, 0.35, 0.06)
        handheld = _window(q, 0.24, 0.68, 0.06)
        roll = ambient * 32.0 * math.sin(math.tau * 0.2 * u)
        roll += handheld * 25.0 * math.sin(math.tau * 0.7 * u)
        pitch = ambient * 22.0 * math.sin(math.tau * 0.13 * u)
        pitch += handheld * 18.0 * math.sin(math.tau * 0.46 * u)
    scale = math.pi / 180.0 * intensity * window
    return roll * scale, pitch * scale


def _impulse(t: float, at: float, strength: float, width: float = 0.026) -> float:
    d = abs(t - at) / width
    if d >= 1.0:
        return 0.0
    return strength * (0.5 + 0.5 * math.cos(math.pi * d))


def _sample(score: str, t: float, end: float, intensity: float, tempo: float) -> tuple[list[float], list[float]]:
    roll, pitch = _angles(score, t, end, intensity, tempo)
    epsilon = 0.0001
    before = _angles(score, t - epsilon, end, intensity, tempo)
    after = _angles(score, t + epsilon, end, intensity, tempo)
    rd = (after[0] - before[0]) / (2.0 * epsilon)
    pd = (after[1] - before[1]) / (2.0 * epsilon)
    sr, cr, sp, cp = math.sin(roll), math.cos(roll), math.sin(pitch), math.cos(pitch)
    gravity = [-sp, sr * cp, cr * cp]
    # Body rates for roll/pitch with zero world yaw. This agrees with body-frame
    # gravity derivative g_dot = g cross omega; it is not a measured trajectory.
    gyro = [math.degrees(rd), math.degrees(pd * cr), math.degrees(-pd * sr)]
    active_end = max(4.0, end - 3.0)
    window = _window(t, 2.0, active_end)
    u = max(0.0, t - 2.0)
    accel = list(gravity)
    if score in ("ambient", "showcase"):
        accel[0] += 0.07 * intensity * window * math.sin(math.tau * 0.38 * u)
        accel[1] += 0.04 * intensity * window * math.sin(math.tau * 0.26 * u)
    if score in ("performance", "recovery", "showcase"):
        accel[0] += 0.15 * intensity * window * math.sin(math.tau * 1.4 * u)
        spin = 180.0 * intensity * _window(t, 5.6, min(8.5, active_end), 0.6)
        # Added spin is about the gravity axis, so it does not change tilt.
        gyro = [gyro[i] + gravity[i] * spin for i in range(3)]
        accel[2] += _impulse(t, 9.1, 1.0 * intensity)
        accel[2] += _impulse(t, 9.34, 0.85 * intensity)
    if score in ("percussion", "showcase"):
        period = 60.0 / tempo
        start = 2.8 if score == "percussion" else max(7.0, active_end * 0.62)
        beat = math.floor((t - start) / period)
        for offset in (-1, 0, 1):
            n = beat + offset
            at = start + n * period
            if n < 0 or at >= active_end - 0.3:
                continue
            accent = 1.3 if n % 4 == 0 else 0.85
            pulse = _impulse(t, at, accent * intensity)
            pulse += _impulse(t, at + min(0.22, period * 0.4), 0.72 * intensity) if n % 4 == 2 else 0.0
            accel[2] += pulse
            accel[0] += pulse * (0.22 if n % 2 else -0.22)
    return accel, gyro


def make_trace(options: dict | None = None) -> dict:
    options = {} if options is None else options
    if not isinstance(options, dict):
        raise ValueError("score options must be an object")
    unknown = set(options) - {"score", "duration_s", "intensity", "tempo_bpm", "seed"}
    if unknown:
        raise ValueError("unknown score option")
    score = options.get("score", "showcase")
    if score not in {entry["id"] for entry in SCORES}:
        raise ValueError("unknown synthetic score")
    duration = _number(options.get("duration_s", 18), "duration_s", 8, 120)
    intensity = _number(options.get("intensity", 1), "intensity", 0.1, 1.5)
    tempo = _number(options.get("tempo_bpm", 108), "tempo_bpm", 40, 180)
    seed_value = _number(options.get("seed", 17), "seed", 0, 4294967295)
    if not seed_value.is_integer():
        raise ValueError("seed must be an integer")
    seed = int(seed_value)
    rows = [CSV_HEADER]
    count = math.floor(duration * 1_000_000 / SAMPLE_PERIOD_US) + 1
    for index in range(count):
        timestamp = index * SAMPLE_PERIOD_US
        t = timestamp / 1_000_000
        if score == "recovery" and 10.0 < t < 10.7:
            continue
        accel, gyro = _sample(score, t, duration, intensity, tempo)
        for axis in range(3):
            accel[axis] += _noise(seed, index, axis) * 0.0007
            gyro[axis] += _noise(seed, index, axis + 3) * 0.025
        valid = 0 if score == "recovery" and 6.0 < t < 6.16 else 1
        values = ",".join(f"{value:.6f}" for value in (*accel, *gyro))
        rows.append(f"{timestamp},{values},{valid}")
    definition = next(entry for entry in SCORES if entry["id"] == score)
    return {
        "schema": TRACE_SCHEMA,
        "title": definition["name"],
        "source": {
            "kind": "synthetic",
            "description": definition["description"],
            "generator": GENERATOR,
            "sample_period_us": SAMPLE_PERIOD_US,
            "axes": "Right-handed body axes; +Z stationary gravity at the level reference.",
            "units": {"accel": "g", "gyro": "deg/s", "timestamp": "us"},
            "note": "Authored sensor stimulus; no physical IMU, microphone or WLED observation.",
        },
        "generator": {
            "score": score, "duration_s": duration, "intensity": intensity,
            "tempo_bpm": tempo, "seed": seed,
        },
        "csv": "\n".join(rows) + "\n",
    }
