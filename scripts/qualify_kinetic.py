#!/usr/bin/env python3
"""Compile and qualify an isolated snapshot of the portable kinetic core.

The benchmark uses synthetic sensor timelines and performs no network, sensor,
serial, LED or flashing operation. Host cost is not an ESP32 timing measurement.
Only the explicit source allowlist below is copied; local configuration and
credentials are neither read nor included in qualification artifacts.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import signal
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[1]
TIMEOUT_SECONDS = 120
MAX_REPORT_BYTES = 16 * 1024 * 1024
INCLUDES = (
    "lib/WledImuUdpCore/include",
    "lib/WledImuUdpMotion/include",
    "lib/WledImuUdpMapping/include",
    "lib/WledImuUdpFirmware/include",
)
UNITS = (
    "scripts/benchmark_kinetic.cpp",
    "lib/WledImuUdpCore/src/audio_sync_v2.cpp",
    "lib/WledImuUdpMotion/src/motion_features.cpp",
    "lib/WledImuUdpMotion/src/kinetic_motion.cpp",
    "lib/WledImuUdpMapping/src/synthetic_audio_mapper.cpp",
    "lib/WledImuUdpMapping/src/kinetic_audio_mapper.cpp",
    "lib/WledImuUdpFirmware/src/firmware_support.cpp",
    "lib/WledImuUdpFirmware/src/instrument_pipeline.cpp",
    "lib/WledImuUdpFirmware/src/sensor_trace.cpp",
)
HEADERS = (
    "lib/WledImuUdpCore/include/wledimuudp/audio_sync_v2.hpp",
    "lib/WledImuUdpMotion/include/wledimuudp/motion_features.hpp",
    "lib/WledImuUdpMotion/include/wledimuudp/kinetic_motion.hpp",
    "lib/WledImuUdpMapping/include/wledimuudp/synthetic_audio_mapper.hpp",
    "lib/WledImuUdpFirmware/include/wledimuudp/firmware_support.hpp",
    "lib/WledImuUdpFirmware/include/wledimuudp/instrument_pipeline.hpp",
    "lib/WledImuUdpFirmware/include/wledimuudp/sensor_trace.hpp",
    "test/fixtures/kinetic_traces.hpp",
)
SOURCE_PATHS = tuple(sorted((*UNITS, *HEADERS, "scripts/qualify_kinetic.py")))
BENCHMARK_ARGUMENTS = (
    "--long-seconds", "7200",
    "--disturbance-seconds", "600",
    "--timing-samples", "100000",
    "--timing-trials", "5",
)
SIMULATION = {
    "evidence": "synthetic-host-only",
    "calibration_timeline_seconds": 7200,
    "disturbance_timeline_seconds_per_case": 600,
    "profile_count": 5,
    "generation_rates_hz": [1, 10, 25, 50],
    "timing_samples_per_trial": 100000,
    "timing_trials": 5,
    "clock_note": "Sensor timelines are accelerated; elapsed host wall time is recorded separately.",
    "physical_observations": False,
    "udp_packets_transmitted": 0,
}


def digest(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def write_json(path: Path, value: dict) -> None:
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n", encoding="utf-8")


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def cpu_name() -> str:
    if sys.platform.startswith("linux"):
        try:
            for line in Path("/proc/cpuinfo").read_text().splitlines():
                if line.startswith("model name"):
                    return line.partition(":")[2].strip()
        except OSError:
            pass
    return platform.processor() or "unavailable"


def git_metadata() -> dict:
    commands = {
        "head": ["git", "rev-parse", "HEAD"],
        "tree": ["git", "rev-parse", "HEAD^{tree}"],
        "source_status": ["git", "status", "--porcelain=v1", "--untracked-files=all",
                          "--", *SOURCE_PATHS],
    }
    result = {"available": True}
    try:
        for name, command in commands.items():
            completed = subprocess.run(command, cwd=ROOT, capture_output=True, text=True,
                                       timeout=10, check=True)
            result[name] = completed.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return {"available": False, "head": None, "tree": None,
                "source_status": None, "relevant_worktree_dirty": None,
                "note": "Git metadata unavailable; copied-file SHA-256 identities remain authoritative."}
    result["relevant_worktree_dirty"] = bool(result["source_status"])
    result["note"] = "HEAD/tree are repository context; copied-file hashes identify the compiled snapshot."
    return result


def claim_output(path: Path) -> Path:
    output = path.resolve()
    if output.exists():
        if not output.is_dir() or any(output.iterdir()):
            raise ValueError(f"output must be absent or empty; refusing to overwrite {output}")
    else:
        output.mkdir(parents=True)
    # Exclusive creation also prevents two runners claiming the same empty directory.
    with (output / "numerical-execution.json").open("x", encoding="utf-8") as handle:
        handle.write('{"status":"initializing"}\n')
    return output


def snapshot_sources(destination: Path) -> list[dict]:
    files = []
    for relative in SOURCE_PATHS:
        origin = ROOT / relative
        if origin.is_symlink():
            raise ValueError(f"qualification source must be a regular repository file: {relative}")
        content = origin.read_bytes()
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as handle:
            handle.write(content)
        files.append({"path": relative, "sha256": digest(content), "bytes": len(content),
                      "role": "runner" if relative.endswith("qualify_kinetic.py") else
                      ("translation-unit" if relative in UNITS else "header")})
    return files


def verify_snapshot(snapshot: Path, files: list[dict]) -> None:
    for item in files:
        if digest((snapshot / item["path"]).read_bytes()) != item["sha256"]:
            raise RuntimeError(f"isolated source changed during qualification: {item['path']}")


def changed_working_sources(files: list[dict]) -> list[str]:
    changed = []
    for item in files:
        try:
            current = digest((ROOT / item["path"]).read_bytes())
        except OSError:
            current = None
        if current != item["sha256"]:
            changed.append(item["path"])
    return changed


def stop_process(process: subprocess.Popen) -> None:
    try:
        if os.name == "posix":
            os.killpg(process.pid, signal.SIGKILL)
        else:
            process.kill()
    except ProcessLookupError:
        pass
    process.wait()


def run_phase(command: list[str], cwd: Path, stdout: Path, stderr: Path) -> dict:
    started = time.monotonic()
    timed_out = False
    with stdout.open("xb") as out, stderr.open("xb") as err:
        process = subprocess.Popen(command, cwd=cwd, stdout=out, stderr=err,
                                   start_new_session=(os.name == "posix"))
        try:
            process.wait(timeout=TIMEOUT_SECONDS)
        except subprocess.TimeoutExpired:
            timed_out = True
            stop_process(process)
        except BaseException:
            stop_process(process)
            raise
    return {"command": command, "timeout_seconds": TIMEOUT_SECONDS,
            "timed_out": timed_out, "exit_code": process.returncode,
            "wall_seconds": time.monotonic() - started,
            "stdout": stdout.name, "stderr": stderr.name}


def require_phase(result: dict, name: str) -> None:
    if result["timed_out"] or result["exit_code"] != 0:
        reason = "timed out" if result["timed_out"] else f"exited {result['exit_code']}"
        raise RuntimeError(f"{name} {reason}; inspect {result['stderr']}")


def reject_nonfinite(text: str):
    raise ValueError(f"non-finite JSON number: {text}")


def validate_report(path: Path) -> dict:
    if path.stat().st_size > MAX_REPORT_BYTES:
        raise ValueError("benchmark output exceeds the 16 MiB report limit")
    report = json.loads(path.read_text(encoding="utf-8"), parse_constant=reject_nonfinite)
    if (report.get("schema") != "wledimuudp.kinetic-qualification.v1" or
            report.get("evidence") != "synthetic-host-only" or report.get("status") != "pass"):
        raise ValueError("benchmark did not produce a complete passing qualification report")
    if len(report.get("cases", [])) != 300:
        raise ValueError("benchmark report does not contain the full 300-case qualification")
    if report.get("adaptive_calibration", {}).get("synthetic_duration_s") != 7200:
        raise ValueError("benchmark report has a different calibration timeline")
    timing = report.get("host_timing", {})
    if (timing.get("samples_per_trial") != 100000 or timing.get("trials") != 5 or
            len(timing.get("cases", [])) != 20):
        raise ValueError("benchmark report has a different host-cost experiment")
    return report


def qualify(output: Path, compiler_name: str) -> int:
    started = time.monotonic()
    execution = {"schema": "wledimuudp.qualification-execution.v1", "status": "running",
                 "started_utc": utc_now(), "simulation": SIMULATION, "phases": {}}
    write_json(output / "numerical-execution.json", execution)
    result_code = 1
    try:
        compiler = shutil.which(compiler_name)
        if compiler is None:
            raise ValueError(f"C++ compiler not found: {compiler_name}")
        version = subprocess.run([compiler, "--version"], capture_output=True, text=True,
                                 timeout=10, check=True).stdout.splitlines()
        snapshot = output / "build" / "source"
        files = snapshot_sources(snapshot)
        source = {"schema": "wledimuudp.qualification-source.v1",
                  "compiler": version[0] if version else "unreported",
                  "compiler_path": compiler, "python": sys.version,
                  "platform": platform.platform(), "machine": platform.machine(),
                  "cpu": cpu_name(), "git": git_metadata(), "files": files,
                  "snapshot_directory": "build/source",
                  "source_note": "Explicit portable source snapshot; no config or credential files copied.",
                  "host_timing_note": "Host trial means; not MCU cost, radio latency or physical lighting evidence."}
        write_json(output / "numerical-source.json", source)
        binary_name = "benchmark_kinetic.exe" if os.name == "nt" else "benchmark_kinetic"
        binary = output / "build" / binary_name
        command = [compiler, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                   *(f"-I{path}" for path in INCLUDES), *UNITS, "-o", str(binary)]
        print("Compiling isolated portable core (120 s limit)...", flush=True)
        execution["phases"]["compile"] = run_phase(
            command, snapshot, output / "compile.stdout.log", output / "compile.stderr.log")
        require_phase(execution["phases"]["compile"], "compiler")
        execution["binary"] = {"path": f"build/{binary_name}",
                               "sha256": digest(binary.read_bytes()), "bytes": binary.stat().st_size}
        write_json(output / "numerical-execution.json", execution)
        print("Running 300 cases and accelerated two-hour calibration (120 s limit)...", flush=True)
        partial = output / "numerical-qualification.partial.json"
        execution["phases"]["benchmark"] = run_phase(
            [str(binary), *BENCHMARK_ARGUMENTS], snapshot, partial, output / "benchmark.stderr.log")
        require_phase(execution["phases"]["benchmark"], "benchmark")
        report = validate_report(partial)
        verify_snapshot(snapshot, files)
        execution["working_sources_changed_during_run"] = changed_working_sources(files)
        execution["snapshot_verified_after_run"] = True
        final = output / "numerical-qualification.json"
        with final.open("xb") as handle:
            handle.write(partial.read_bytes())
        partial.unlink()
        execution["phases"]["benchmark"]["stdout"] = final.name
        execution["report"] = {"path": final.name, "sha256": digest(final.read_bytes()),
                               "bytes": final.stat().st_size, "case_count": len(report["cases"])}
        execution["status"] = "pass"
        result_code = 0
    except KeyboardInterrupt:
        execution["status"] = "interrupted"
        execution["error"] = "Operator interrupted qualification."
        result_code = 130
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        execution["status"] = "fail"
        execution["error"] = str(error)
    finally:
        execution["finished_utc"] = utc_now()
        execution["total_wall_seconds"] = time.monotonic() - started
        write_json(output / "numerical-execution.json", execution)
    if result_code == 0:
        run_seconds = execution["phases"]["benchmark"]["wall_seconds"]
        print(f"PASS: 300 synthetic cases; benchmark wall time {run_seconds:.3f} s.")
        print(f"Evidence: {output}")
        print("No physical observation, UDP transmission or ESP32 timing measurement was performed.")
    else:
        print(f"Qualification {execution['status']}: {execution.get('error', 'unknown failure')}",
              file=sys.stderr)
        print(f"Preserved failure evidence: {output}", file=sys.stderr)
    return result_code


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path("dist/evidence/kinetic-numerical"),
                        help="absent or empty evidence directory; existing artifacts are never overwritten")
    parser.add_argument("--compiler", default="g++", help="explicit C++ compiler executable (default: g++)")
    args = parser.parse_args()
    try:
        output = claim_output(args.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    return qualify(output, args.compiler)


if __name__ == "__main__":
    raise SystemExit(main())
