#!/usr/bin/env python3
"""Measure profile differences through the compiled, canonical replay path.

All authored inputs are synthetic IMU stimuli. No UDP socket, physical receiver,
microphone, flashing, or duplicate implementation of firmware DSP is involved.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import itertools
import json
import math
from pathlib import Path
import statistics
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
PROFILES = ("balanced", "ambient", "performance", "percussion", "orientation")
STEP_US = 5000
HEADER = "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid"


def ramp(t: float, start: float, end: float) -> tuple[float, float]:
    if t <= start:
        return 0.0, 0.0
    if t >= end:
        return 1.0, 0.0
    u = (t - start) / (end - start)
    return 0.5 - 0.5 * math.cos(math.pi * u), 0.5 * math.pi * math.sin(math.pi * u) / (end - start)


def window(t: float, start: float, end: float, fade: float = 0.25) -> float:
    left, _ = ramp(t, start, start + fade)
    right, _ = ramp(t, end - fade, end)
    return left * (1.0 - right)


def pose(t: float, release: float, angle_deg: float) -> tuple[list[float], list[float]]:
    rise, rise_rate = ramp(t, 2.0, 4.0)
    fall, fall_rate = ramp(t, release, release + 2.0)
    angle = math.radians(angle_deg) * rise * (1.0 - fall)
    rate = angle_deg * (rise_rate * (1.0 - fall) - rise * fall_rate)
    return [0.0, math.sin(angle), math.cos(angle)], [rate, 0.0, 0.0]


def impulse(t: float, at: float, height: float = 1.3) -> float:
    distance = abs(t - at) / 0.025
    return height * (0.5 + 0.5 * math.cos(math.pi * distance)) if distance < 1.0 else 0.0


def make_stimulus(kind: str) -> tuple[str, dict]:
    durations = {"common-phrase": 40, "rotation-step": 16, "tap": 8, "tilt-hold": 24}
    duration = durations[kind]
    rows = [HEADER]
    for timestamp_us in range(0, duration * 1_000_000 + 1, STEP_US):
        t = timestamp_us / 1_000_000
        accel = [0.0, 0.0, 1.0]
        gyro = [0.0, 0.0, 0.0]
        if kind == "common-phrase":
            accel, gyro = pose(t, 32.0, 40.0)
            gravity = list(accel)
            accel[0] += 0.18 * math.sin(math.tau * 0.8 * t) * window(t, 4.0, 10.0)
            spin = 180.0 * window(t, 11.0, 17.0)
            gyro = [gyro[i] + gravity[i] * spin for i in range(3)]
            hit = sum(impulse(t, at) for at in (18.0, 18.28, 19.0, 20.0, 21.0, 22.0, 22.28, 23.0))
            accel = [accel[i] + gravity[i] * hit for i in range(3)]
            accel[0] += 0.32 * math.sin(math.tau * 3.5 * t) * window(t, 24.0, 30.0)
        elif kind == "rotation-step":
            gyro[2] = 90.0 if 2.0 <= t < 6.0 else 0.0
        elif kind == "tap":
            accel[0] = 1.3 if 2.5 <= t < 2.52 else 0.0
        elif kind == "tilt-hold":
            accel, gyro = pose(t, 14.0, 60.0)
        values = ",".join(f"{value:.9g}" for value in (*accel, *gyro))
        rows.append(f"{timestamp_us},{values},1")
    content = "\n".join(rows) + "\n"
    return content, {
        "kind": "synthetic", "generator": "kinetic-profile-characterization-v1",
        "stimulus": kind, "sensor_hz": 200, "duration_s": duration,
        "quiet_lead_in_s": 2, "sha256": hashlib.sha256(content.encode()).hexdigest(),
        "note": "Authored calibrated-unit sensor stimulus; no physical IMU or lighting observation.",
    }


def replay(probe: Path, text: str, profile: str) -> tuple[list[dict], dict]:
    command = [str(probe), "replay", "--profile", profile, "--rate", "50",
               "--source", "synthetic", "--calibration", "startup"]
    result = subprocess.run(command, input=text, text=True, capture_output=True, timeout=60, check=False)
    if result.returncode:
        raise RuntimeError(f"{profile} replay failed: {result.stderr[-4000:]}")
    frames = []
    summary = None
    for line in result.stdout.splitlines():
        record = json.loads(line)
        if record["type"] == "frame":
            packet = record["packet"]
            if not packet["valid"] or packet["bytes"] != 44:
                raise RuntimeError("canonical packet validation failed")
            frames.append({"t_us": record["t_us"], "packet": packet})
        elif record["type"] == "summary":
            summary = record
    if not frames or not summary or not summary["calibrated"]:
        raise RuntimeError("stimulus produced no startup-qualified frame sequence")
    return frames, summary


def mean_window(frames: list[dict], field: str, start: float, end: float) -> float:
    values = [frame["packet"][field] for frame in frames if start * 1e6 <= frame["t_us"] < end * 1e6]
    if not values:
        raise RuntimeError("empty metric window")
    return statistics.fmean(values)


def first_threshold(frames: list[dict], field: str, start: float, end: float,
                    threshold: float, below: bool = False) -> float | None:
    for frame in frames:
        if not start * 1e6 <= frame["t_us"] <= end * 1e6:
            continue
        value = frame["packet"][field]
        passed = (value <= threshold) if below else (value >= threshold)
        if passed:
            return (frame["t_us"] - start * 1e6) / 1000.0
    return None


def profile_metrics(kind: str, profile: str, frames: list[dict], summary: dict) -> dict:
    magnitudes = [frame["packet"]["FFT_Magnitude"] for frame in frames]
    row = {
        "stimulus": kind, "profile": profile, "frames": len(frames),
        "peak_frames": summary["peak_frames"],
        "maximum_raw": max(frame["packet"]["sampleRaw"] for frame in frames),
        "maximum_magnitude": max(magnitudes), "mean_magnitude": statistics.fmean(magnitudes),
        "step_plateau_magnitude": None, "attack_10_ms": None, "attack_90_ms": None,
        "release_to_10_ms": None, "first_peak_delay_ms": None,
        "held_pose_raw_mean": None, "held_pose_magnitude_mean": None,
    }
    if kind == "rotation-step":
        plateau = mean_window(frames, "FFT_Magnitude", 5.5, 6.0)
        row["step_plateau_magnitude"] = plateau
        if plateau >= 1.0:
            row["attack_10_ms"] = first_threshold(frames, "FFT_Magnitude", 2.0, 6.0, plateau * 0.1)
            row["attack_90_ms"] = first_threshold(frames, "FFT_Magnitude", 2.0, 6.0, plateau * 0.9)
            row["release_to_10_ms"] = first_threshold(frames, "FFT_Magnitude", 6.0, 16.0,
                                                     plateau * 0.1, below=True)
    elif kind == "tap":
        row["first_peak_delay_ms"] = first_threshold(frames, "samplePeak", 2.5, 3.0, 1.0)
    elif kind == "tilt-hold":
        row["held_pose_raw_mean"] = mean_window(frames, "sampleRaw", 12.0, 14.0)
        row["held_pose_magnitude_mean"] = mean_window(frames, "FFT_Magnitude", 12.0, 14.0)
    return row


def percentile(values: list[float], fraction: float) -> float:
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * (len(ordered) - 1)))]


def shape_metrics(a_name: str, b_name: str, a_frames: list[dict], b_frames: list[dict]) -> dict:
    a = {frame["t_us"]: frame["packet"] for frame in a_frames}
    b = {frame["t_us"]: frame["packet"] for frame in b_frames}
    common = sorted(set(a) & set(b))
    l1_distances = []
    cosine_distances = []
    rms_matched_l2 = []
    one_active = 0
    # Suppress low-bin quantization as a false source of shape difference.
    for timestamp in common:
        aa = a[timestamp]
        bb = b[timestamp]
        a_active = aa["FFT_Magnitude"] >= 8.0
        b_active = bb["FFT_Magnitude"] >= 8.0
        one_active += a_active != b_active
        if not (a_active and b_active):
            continue
        av = aa["fftResult"]
        bv = bb["fftResult"]
        a_sum, b_sum = sum(av), sum(bv)
        a_norm = math.sqrt(sum(value * value for value in av))
        b_norm = math.sqrt(sum(value * value for value in bv))
        cosine = sum(x * y for x, y in zip(av, bv)) / (a_norm * b_norm)
        distance = max(0.0, min(1.0, 1.0 - cosine))
        cosine_distances.append(distance)
        l1_distances.append(sum(abs(x / a_sum - y / b_sum) for x, y in zip(av, bv)))
        rms_matched_l2.append(math.sqrt(2.0 * distance))
    if not l1_distances:
        raise RuntimeError(f"no shared active frames for shape comparison: {a_name}/{b_name}")
    result = {
        "profile_a": a_name, "profile_b": b_name, "common_frames": len(common),
        "shared_active_frames": len(l1_distances), "one_active_frames": one_active,
        "active_rms_floor": 8.0,
        "normalized_l1_mean": statistics.fmean(l1_distances),
        "normalized_l1_p95": percentile(l1_distances, 0.95),
        "cosine_distance_mean": statistics.fmean(cosine_distances),
        "rms_matched_l2_mean": statistics.fmean(rms_matched_l2),
    }
    # An evidence gate against an accidental same-shape/different-gain profile.
    # This is an algorithmic distinction criterion, not a perceptual-quality score.
    if a_name != "balanced" and b_name != "balanced":
        if result["shared_active_frames"] < 10 or result["normalized_l1_mean"] < 0.10:
            raise RuntimeError(f"kinetic profile shape distinction not established: {a_name}/{b_name}")
    return result


def write_csv(path: Path, rows: list[dict]) -> None:
    with path.open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def source_hashes() -> dict[str, str]:
    roots = (ROOT / "lib", ROOT / "src")
    paths = sorted(path for root in roots for path in root.rglob("*")
                   if path.is_file() and path.suffix in (".cpp", ".hpp"))
    paths.append(Path(__file__).resolve())
    return {str(path.relative_to(ROOT)): hashlib.sha256(path.read_bytes()).hexdigest() for path in paths}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, default=ROOT / ".pio/build/kinetic_probe/program")
    parser.add_argument("--output", type=Path, default=ROOT / "dist/kinetic-characterization")
    args = parser.parse_args()
    probe = args.probe.resolve()
    if not probe.is_file():
        parser.error("build the native kinetic_probe first or supply --probe")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    before = source_hashes()
    profile_rows = []
    common_frames = {}
    stimuli = []
    for kind in ("common-phrase", "rotation-step", "tap", "tilt-hold"):
        text, metadata = make_stimulus(kind)
        (output / f"{kind}.csv").write_text(text, encoding="utf-8")
        (output / f"{kind}.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
        stimuli.append(metadata)
        for profile in PROFILES:
            frames, summary = replay(probe, text, profile)
            profile_rows.append(profile_metrics(kind, profile, frames, summary))
            if kind == "common-phrase":
                common_frames[profile] = frames
    shape_rows = [shape_metrics(a, b, common_frames[a], common_frames[b])
                  for a, b in itertools.combinations(PROFILES, 2)]
    if before != source_hashes():
        raise RuntimeError("source changed during characterization; rerun on a stable candidate")
    write_csv(output / "profile-responses.csv", profile_rows)
    write_csv(output / "normalized-shape-distances.csv", shape_rows)
    manifest = {
        "schema": "wledimuudp.profile-characterization.v1", "status": "pass",
        "evidence": "synthetic host execution; no physical lighting observation",
        "profile_count": len(PROFILES), "stimulus_count": len(stimuli),
        "packet_rate_hz": 50, "probe_sha256": hashlib.sha256(probe.read_bytes()).hexdigest(),
        "source_sha256": before, "stimuli": stimuli,
        "metrics": {
            "shape": "Per-frame normalized bands on identical shared stimuli; RMS>=8 in both profiles.",
            "normalized_l1": "L1 distance between sum-normalized band vectors; range 0..2.",
            "rms_matched_l2": "RMS of band differences after each frame has been scaled to unit RMS.",
            "response": "First 10/90 percent crossings of mean synthetic RMS in 5.5..6.0s for a 2..6s rotation step.",
            "peak_latency": "From authored tap onset to first generated samplePeak at 50Hz; no sensor/network/display latency.",
            "pose": "Mean output at 12..14s of a held 60 degree roll, after the 2..4s ramp.",
            "qualification": "All 6 new-profile pairs need >=10 shared active frames and mean normalized L1>=0.10; no aesthetic claim.",
        },
    }
    (output / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(json.dumps({"status": "pass", "profile_cases": len(profile_rows),
                      "shape_pairs": len(shape_rows), "output": str(output)}))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, OSError, subprocess.TimeoutExpired, ValueError) as error:
        print(f"Profile characterization failed: {error}", file=sys.stderr)
        raise SystemExit(1) from error
