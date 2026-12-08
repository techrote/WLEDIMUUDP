#!/usr/bin/env python3
"""Loopback-only Kinetic Lab server; the native firmware core performs all DSP.

This server never opens an Audio Sync socket, reads Wi-Fi credentials, writes
uploaded files, runs a shell command, or accepts a browser-selected executable.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer
import webbrowser

from fixtures import CSV_HEADER, SCORES, TRACE_SCHEMA, make_trace

ROOT = Path(__file__).resolve().parent
MAX_BODY_BYTES = 4 * 1024 * 1024
MAX_OUTPUT_BYTES = 32 * 1024 * 1024
MAX_CSV_BYTES = 3 * 1024 * 1024
MAX_SAMPLES = 30000
MAX_DURATION_US = 120000000
REPLAY_TIMEOUT_S = 15
PROFILE_SLUGS = ("balanced", "ambient", "performance", "percussion", "orientation")
CONFIG_DEFAULTS = {
    "profile": "performance",
    "sensitivity": 1.0,
    "gain": 1.0,
    "response": 1.0,
    "spectral_motion": 0.7,
    "rate_hz": 50,
    "calibration": "auto",
}
STATIC_FILES = {
    "/": ("index.html", "text/html; charset=utf-8"),
    "/index.html": ("index.html", "text/html; charset=utf-8"),
    "/app.js": ("app.js", "text/javascript; charset=utf-8"),
    "/style.css": ("style.css", "text/css; charset=utf-8"),
}
CSP = (
    "default-src 'self'; script-src 'self'; style-src 'self'; "
    "img-src 'self' data:; connect-src 'self'; object-src 'none'; "
    "frame-ancestors 'none'; base-uri 'none'; form-action 'none'"
)


class LabError(ValueError):
    """A bounded input or engine failure safe to present to the local operator."""


def strict_json(text: str | bytes) -> object:
    def reject(value: str) -> None:
        raise LabError("non-finite JSON numbers are not accepted")

    try:
        return json.loads(text, parse_constant=reject)
    except (ValueError, UnicodeError, RecursionError) as exc:
        raise LabError("invalid JSON") from exc


def numeric(value: object, name: str, low: float, high: float, integer: bool = False) -> float | int:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise LabError(f"{name} must be a number")
    if not math.isfinite(value) or not low <= value <= high:
        raise LabError(f"{name} must be within {low:g}..{high:g}")
    if integer:
        if int(value) != value:
            raise LabError(f"{name} must be an integer")
        return int(value)
    return float(value)


def validate_config(value: object) -> dict:
    if not isinstance(value, dict):
        raise LabError("config must be an object")
    if set(value) - CONFIG_DEFAULTS.keys():
        raise LabError("unknown config field")
    result = {**CONFIG_DEFAULTS, **value}
    if result["profile"] not in PROFILE_SLUGS:
        raise LabError("unknown profile")
    if result["calibration"] not in ("auto", "startup", "reference"):
        raise LabError("calibration must be auto, startup or reference")
    for key, low, high in (
        ("sensitivity", 0.25, 4), ("gain", 0, 2),
        ("response", 0.25, 4), ("spectral_motion", 0, 1),
    ):
        result[key] = numeric(result[key], key, low, high)
    result["rate_hz"] = numeric(result["rate_hz"], "rate_hz", 1, 50, integer=True)
    return result


def validate_calibration(value: object) -> list[float]:
    if not isinstance(value, dict):
        raise LabError("trace calibration must be an object")
    bias = value.get("gyro_bias_dps")
    if not isinstance(bias, list) or len(bias) != 3:
        raise LabError("gyro_bias_dps must contain exactly three numbers")
    numbers = [numeric(entry, "gyro bias", -10, 10) for entry in bias]
    for key, low, high in (
        ("gravity_reference_g", 0.5, 1.5),
        ("accel_noise_floor_g", 0, 1),
        ("gyro_noise_floor_dps", 0, 10),
    ):
        numbers.append(numeric(value.get(key), key, low, high))
    return numbers


def validate_trace(value: object) -> dict:
    if not isinstance(value, dict) or value.get("schema") != TRACE_SCHEMA:
        raise LabError("expected wledimuudp.imu-trace.v1 trace")
    csv = value.get("csv")
    if not isinstance(csv, str) or not csv or len(csv) > MAX_CSV_BYTES:
        raise LabError("CSV must be non-empty and at most 3 MiB")
    try:
        csv.encode("ascii")
    except UnicodeError as exc:
        raise LabError("CSV must contain ASCII numbers and its exact header") from exc
    if "\0" in csv or csv.count("\n") > MAX_SAMPLES + 257:
        raise LabError("trace has too many rows or a NUL byte")
    source = value.get("source", {"kind": "unknown"})
    if not isinstance(source, dict) or source.get("kind") not in ("synthetic", "captured", "unknown"):
        raise LabError("trace source.kind must be synthetic, captured or unknown")
    if len(json.dumps(source, ensure_ascii=True)) > 8192:
        raise LabError("trace source metadata is too large")
    title = value.get("title", "Imported trace")
    if not isinstance(title, str) or len(title) > 160:
        raise LabError("trace title must be text of at most 160 characters")
    calibration = value.get("calibration")
    if calibration is not None:
        validate_calibration(calibration)
    return {
        "schema": TRACE_SCHEMA, "csv": csv, "source": source,
        "title": title, "calibration": calibration,
    }


def validate_network(value: object) -> dict:
    if not isinstance(value, dict) or set(value) - {"outage_start_s", "outage_end_s"}:
        raise LabError("network model accepts only outage_start_s and outage_end_s")
    start = numeric(value.get("outage_start_s", 0), "outage_start_s", 0, 120)
    end = numeric(value.get("outage_end_s", 0), "outage_end_s", 0, 120)
    if (end == 0 and start != 0) or (end != 0 and start >= end):
        raise LabError("simulated outage must have start < end; use 0,0 to disable")
    return {"outage_start_s": start, "outage_end_s": end}


def find_engine(override: str | None = None) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    candidates = [Path(override)] if override else [
        ROOT.parents[1] / ".pio" / "build" / "kinetic_probe" / f"program{suffix}",
        ROOT.parents[1] / "host" / f"kinetic_probe{suffix}",
        ROOT / f"kinetic_probe{suffix}",
        ROOT.parent / f"kinetic_probe{suffix}",
    ]
    for path in candidates:
        if path.is_file():
            return path.resolve()
    raise LabError(
        "Native kinetic_probe is missing. Build with 'python -m platformio run -e kinetic_probe' "
        "or use the supplied compiled evaluator bundle. There is no substitute JavaScript DSP."
    )


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(65536):
            digest.update(chunk)
    return digest.hexdigest()


class NativeEngine:
    def __init__(self, path: Path):
        self.path = path.resolve()
        self.sha256 = sha256_file(self.path)
        try:
            process = subprocess.run(
                [str(self.path), "--describe"], check=False, capture_output=True,
                timeout=5, stdin=subprocess.DEVNULL,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise LabError("Could not start the compiled kinetic_probe for this operating system") from exc
        if process.returncode != 0 or len(process.stdout) > 32768:
            raise LabError("Native engine --describe failed")
        description = strict_json(process.stdout)
        if not isinstance(description, dict) or description.get("schema") != "wledimuudp.kinetic-replay.v1":
            raise LabError("Native engine schema is not supported")
        if description.get("network_emission") is not False:
            raise LabError("Native engine did not identify itself as an offline evaluator")
        self.description = description

    def replay(self, trace: dict, config: dict, network: dict) -> dict:
        if sha256_file(self.path) != self.sha256:
            raise LabError("Native engine changed since startup; restart Kinetic Lab to use the rebuilt executable")
        args = [str(self.path), "replay", "--profile", config["profile"]]
        for key, flag in (
            ("rate_hz", "--rate"), ("sensitivity", "--sensitivity"),
            ("gain", "--gain"), ("response", "--response"), ("spectral_motion", "--spectral-motion"),
        ):
            args.extend((flag, str(config[key])))
        args.extend(("--source", trace["source"]["kind"]))
        if config["calibration"] == "auto" and trace["calibration"] is not None:
            values = validate_calibration(trace["calibration"])
            args.extend(("--calibration-values", ",".join(str(number) for number in values)))
        else:
            mode = "startup" if config["calibration"] == "auto" else config["calibration"]
            args.extend(("--calibration", mode))
        args.extend((
            "--outage-start-us", str(round(network["outage_start_s"] * 1_000_000)),
            "--outage-end-us", str(round(network["outage_end_s"] * 1_000_000)),
        ))
        try:
            process = subprocess.run(
                args, input=trace["csv"].encode("ascii"), capture_output=True,
                check=False, timeout=REPLAY_TIMEOUT_S,
            )
        except subprocess.TimeoutExpired as exc:
            raise LabError("Native replay exceeded the 15 second work limit") from exc
        except OSError as exc:
            raise LabError("Could not execute the native replay engine") from exc
        if sha256_file(self.path) != self.sha256:
            raise LabError("Native engine changed during replay; restart Kinetic Lab and repeat the experiment")
        if len(process.stdout) > MAX_OUTPUT_BYTES:
            raise LabError("Native output exceeded the 32 MiB work limit")
        if process.returncode != 0:
            error = process.stderr.decode("utf-8", "replace").strip()[:400]
            raise LabError(error or "Native replay rejected the trace")
        result = {"frames": [], "events": [], "requested_config": config, "network": network}
        for line in process.stdout.splitlines():
            record = strict_json(line)
            if not isinstance(record, dict):
                raise LabError("Invalid native replay output")
            kind = record.get("type")
            if kind == "frame":
                result["frames"].append(record)
            elif kind == "event":
                result["events"].append(record)
            elif kind in ("meta", "summary") and kind not in result:
                result[kind] = record
            else:
                raise LabError("Unexpected native replay record")
        if "meta" not in result or "summary" not in result:
            raise LabError("Native replay was incomplete")
        if result["summary"].get("generated_frames") != len(result["frames"]):
            raise LabError("Native frame count did not match its summary")
        result["trace_sha256"] = hashlib.sha256(trace["csv"].encode("ascii")).hexdigest()
        result["engine_sha256"] = self.sha256
        result["trace_title"] = trace["title"]
        result["source"] = trace["source"]
        result["packet_sha256"] = hashlib.sha256(
            b"".join(bytes.fromhex(frame["packet"]["hex"]) for frame in result["frames"])
        ).hexdigest()
        return result


class LabServer(HTTPServer):
    # Sequential work bounds both CPU subprocess concurrency and upload memory.
    request_queue_size = 4
    allow_reuse_address = True

    def __init__(self, port: int, engine: NativeEngine):
        self.engine = engine
        self.token = secrets.token_urlsafe(32)
        super().__init__(("127.0.0.1", port), LabHandler)
        self.allowed_hosts = {
            f"127.0.0.1:{self.server_port}", f"localhost:{self.server_port}",
        }
        self.allowed_origins = {f"http://{host}" for host in self.allowed_hosts}

    def get_request(self):
        connection, address = super().get_request()
        connection.settimeout(5.0)
        return connection, address


class LabHandler(BaseHTTPRequestHandler):
    server_version = "KineticLab/1"
    sys_version = ""
    protocol_version = "HTTP/1.0"

    def log_message(self, format, *args):
        # Do not log sensor uploads, tokens, local paths or request contents.
        return

    def reply(self, status: int, payload: bytes, media_type: str) -> None:
        self.send_response(status)
        self.send_header("Content-Type", media_type)
        self.send_header("Content-Length", str(len(payload)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy", CSP)
        self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError, socket.timeout):
            pass

    def json_reply(self, status: int, value: object) -> None:
        self.reply(status, json.dumps(value, separators=(",", ":"), allow_nan=False).encode("utf-8"),
                   "application/json; charset=utf-8")

    def failure(self, status: int, message: str) -> None:
        self.json_reply(status, {"error": message})

    def valid_host(self) -> bool:
        hosts = self.headers.get_all("Host", [])
        origin = self.headers.get("Origin")
        return (
            len(hosts) == 1 and hosts[0] in self.server.allowed_hosts
            and (origin is None or origin in self.server.allowed_origins)
            and self.headers.get("Sec-Fetch-Site") not in ("cross-site", "same-site")
        )

    def do_GET(self) -> None:
        if not self.valid_host():
            self.failure(403, "This evaluator accepts only its own loopback origin")
            return
        if self.path == "/api/info":
            self.json_reply(200, {
                "token": self.server.token,
                "engine": self.server.engine.description,
                "engine_sha256": self.server.engine.sha256,
                "scores": SCORES,
                "defaults": CONFIG_DEFAULTS,
                "csv_header": CSV_HEADER,
                "limits": {"samples": MAX_SAMPLES, "duration_s": 120, "upload_bytes": MAX_BODY_BYTES},
                "network_emission": False,
            })
            return
        entry = STATIC_FILES.get(self.path)
        if entry is None:
            self.failure(404, "Unknown evaluator resource")
            return
        filename, media_type = entry
        try:
            data = (ROOT / filename).read_bytes()
        except OSError:
            self.failure(500, "Evaluator static asset is missing")
            return
        self.reply(200, data, media_type)

    def do_POST(self) -> None:
        if not self.valid_host() or self.headers.get("Origin") not in self.server.allowed_origins:
            self.failure(403, "This evaluator accepts only its own loopback origin")
            return
        token = self.headers.get("X-Kinetic-Token", "")
        if not secrets.compare_digest(token, self.server.token):
            self.failure(403, "Evaluator session token is missing or expired; reload this page")
            return
        if self.path not in ("/api/generate", "/api/replay", "/api/compare"):
            self.failure(404, "Unknown evaluator operation")
            return
        lengths = self.headers.get_all("Content-Length", [])
        if len(lengths) != 1 or self.headers.get("Transfer-Encoding"):
            self.failure(400, "A single bounded Content-Length is required")
            return
        try:
            length = int(lengths[0])
        except ValueError:
            self.failure(400, "Invalid Content-Length")
            return
        if not 0 < length <= MAX_BODY_BYTES:
            self.failure(413, "Request exceeds the 4 MiB upload limit")
            return
        if self.headers.get_content_type() != "application/json":
            self.failure(415, "Use application/json")
            return
        try:
            raw = self.rfile.read(length)
            if len(raw) != length:
                raise LabError("Incomplete request")
            data = strict_json(raw)
            if not isinstance(data, dict):
                raise LabError("Request must be a JSON object")
            if self.path == "/api/generate":
                self.json_reply(200, {"trace": make_trace(data)})
                return
            if set(data) - {"trace", "config", "network"}:
                raise LabError("Unknown replay request field")
            trace = validate_trace(data.get("trace"))
            config = validate_config(data.get("config", {}))
            network = validate_network(data.get("network", {}))
            if self.path == "/api/replay":
                self.json_reply(200, self.server.engine.replay(trace, config, network))
                return
            runs = []
            for profile in PROFILE_SLUGS:
                run = self.server.engine.replay(trace, {**config, "profile": profile}, network)
                # Exact fields/packets are retained at up to 600 time points per
                # curve; full fidelity is available by selecting that profile.
                step = max(1, math.ceil(len(run["frames"]) / 600))
                run["frames"] = run["frames"][::step]
                run["comparison_stride"] = step
                runs.append(run)
            self.json_reply(200, {"runs": runs, "source": trace["source"], "network_emission": False})
        except (LabError, ValueError, TypeError, OverflowError) as exc:
            self.failure(400, str(exc)[:400])
        except (socket.timeout, TimeoutError):
            self.failure(408, "Timed out reading the bounded request")
        except (OSError, KeyError):
            self.failure(500, "Evaluator operation failed; restart it and check the compiled engine")

    def do_OPTIONS(self) -> None:
        self.failure(403, "Cross-origin access is disabled")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Local Kinetic Lab; no Audio Sync network emission.")
    parser.add_argument("--port", type=int, default=8765, help="loopback HTTP port; 0 chooses a free port")
    parser.add_argument("--engine", help="explicit compiled kinetic_probe path (operator command line only)")
    parser.add_argument("--open", action="store_true", help="open the local evaluator in the default browser")
    args = parser.parse_args(argv)
    if not 0 <= args.port <= 65535:
        parser.error("port must be within 0..65535")
    try:
        engine = NativeEngine(find_engine(args.engine))
        server = LabServer(args.port, engine)
    except (LabError, OSError) as exc:
        print(f"Kinetic Lab: {exc}", file=sys.stderr)
        return 2
    url = f"http://127.0.0.1:{server.server_port}/"
    print(f"Kinetic Lab: {url}", flush=True)
    print(f"Native engine SHA-256: {engine.sha256}", flush=True)
    print("Offline evaluator. Synthetic spectra; illustrative lighting. Ctrl+C stops it.", flush=True)
    if args.open:
        webbrowser.open(url)
    try:
        server.serve_forever(poll_interval=0.25)
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
