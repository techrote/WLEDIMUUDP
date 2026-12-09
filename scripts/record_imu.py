#!/usr/bin/env python3
"""Explicit serial IMU capture or offline WIMU decoding; never flashes or sends UDP."""
from __future__ import annotations

import argparse
import binascii
import csv
import io
import json
import math
import struct
import sys
import time
from pathlib import Path

HEADER = "timestamp_us,ax_g,ay_g,az_g,gx_dps,gy_dps,gz_dps,valid"
PACKET = struct.Struct("<4sQ6fIBBH")
MAX_SAMPLES = 30_000
MAX_DURATION_US = 120_000_000
MAX_BYTES = 16 * 1024 * 1024
METADATA_PREFIX = b"# WIMU-TRACE-V1 "


class StreamDecoder:
    """Incremental CRC-checked decoder with bounded resynchronisation memory."""

    def __init__(self):
        self.buffer = bytearray()
        self.corrupt_candidates = 0
        self.skipped_bytes = 0
        self.sequence_gaps = 0
        self.last_sequence = None
        self.last_timestamp = None
        self.limit_discarded_records = 0

    def feed(self, data: bytes):
        if len(data) > MAX_BYTES:
            raise ValueError("input chunk exceeds 16 MiB")
        self.buffer.extend(data)
        result = []
        while len(self.buffer) >= PACKET.size:
            position = self.buffer.find(b"WIMU")
            if position < 0:
                self.skipped_bytes += len(self.buffer) - 3
                self.buffer[:] = self.buffer[-3:]
                break
            if position:
                self.skipped_bytes += position
                del self.buffer[:position]
            if len(self.buffer) < PACKET.size:
                break
            raw = bytes(self.buffer[:PACKET.size])
            values = PACKET.unpack(raw)
            if (values[9] not in (0, 1) or values[10] != 1 or
                    binascii.crc_hqx(raw[:42], 0xFFFF) != values[11] or
                    not all(math.isfinite(value) for value in values[2:8])):
                self.corrupt_candidates += 1
                self.skipped_bytes += 1
                del self.buffer[0]
                continue
            timestamp, sequence = values[1], values[8]
            if self.last_timestamp is not None and timestamp <= self.last_timestamp:
                raise ValueError("serial timestamp reversed/repeated; device may have restarted")
            if self.last_sequence is not None:
                gap = (sequence - self.last_sequence - 1) & 0xFFFFFFFF
                if gap > MAX_SAMPLES:
                    raise ValueError("serial sequence discontinuity exceeds bounded capture")
                self.sequence_gaps += gap
            else:
                self.sequence_gaps += sequence
            self.last_timestamp, self.last_sequence = timestamp, sequence
            result.append((timestamp, *values[2:8], values[9]))
            del self.buffer[:PACKET.size]
        return result


def decode_file(path: Path):
    if path.stat().st_size > MAX_BYTES:
        raise ValueError("binary capture exceeds 16 MiB")
    raw = path.read_bytes()
    metadata = {}
    start = raw.find(METADATA_PREFIX)
    if start >= 0:
        end = raw.find(b"\n", start)
        if end < 0 or end - start > 4096:
            raise ValueError("invalid capture metadata header")
        metadata = json.loads(raw[start + len(METADATA_PREFIX):end])
        raw = raw[end + 1:]
    decoder = StreamDecoder()
    records = decoder.feed(raw)
    if len(records) > MAX_SAMPLES:
        raise ValueError("capture exceeds 30,000 samples")
    return records, metadata, decoder


def capture_serial(port: str, seconds: float, baud: int):
    try:
        import serial
    except ImportError as error:
        raise RuntimeError("Serial capture requires pyserial: python -m pip install pyserial==3.5") from error
    # Suppress intentional modem-control resets. Some USB/driver combinations may
    # still reset on open; no reset, erase, upload or flash command is issued here.
    connection = serial.Serial(port=None, baudrate=baud, timeout=0.1, write_timeout=1.0)
    connection.dtr = False
    connection.rts = False
    connection.port = port
    decoder = StreamDecoder()
    records, metadata = [], {}
    connection.open()
    try:
        connection.write(b"t")  # idempotently stop an earlier trace
        connection.reset_input_buffer()
        connection.write(b"T")
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            line = connection.readline(4097)
            if line.startswith(b"# trace-refused"):
                raise RuntimeError(line.decode("ascii", errors="replace").strip())
            if line.startswith(METADATA_PREFIX):
                metadata = json.loads(line[len(METADATA_PREFIX):])
                break
        if not metadata:
            raise RuntimeError("No trace header: confirm KINETIC-LIGHT-002 firmware and accepted calibration")
        started = time.monotonic()
        try:
            while time.monotonic() - started < seconds and len(records) < MAX_SAMPLES:
                records.extend(decoder.feed(connection.read(min(max(connection.in_waiting, 1), 8192))))
        except KeyboardInterrupt:
            pass  # preserve the explicitly interrupted, bounded partial recording
    finally:
        try:
            connection.write(b"t")
        finally:
            connection.close()
    # A final blocking serial read can cross the requested wall-time boundary.
    # Preserve the valid bounded recording rather than failing after acquisition.
    if records:
        last_allowed = records[0][0] + min(MAX_DURATION_US, int(seconds * 1_000_000))
        bounded = [row for row in records[:MAX_SAMPLES] if row[0] <= last_allowed]
        decoder.limit_discarded_records = len(records) - len(bounded)
        records = bounded
    return records, metadata, decoder


def public_calibration(value):
    """Validate and copy only the documented numeric calibration fields."""
    if not isinstance(value, dict):
        raise ValueError("capture calibration must be an object")
    def number(item, low, high):
        if isinstance(item, bool) or not isinstance(item, (int, float)):
            raise ValueError("capture calibration values must be finite numbers")
        if not math.isfinite(item) or not low <= item <= high:
            raise ValueError("capture calibration value is outside its supported range")
        return item
    bias = value.get("gyro_bias_dps")
    if not isinstance(bias, list) or len(bias) != 3:
        raise ValueError("capture calibration requires three gyro bias values")
    return {
        "gyro_bias_dps": [number(v, -4096.0, 4096.0) for v in bias],
        "gravity_reference_g": number(value.get("gravity_reference_g"), 0.5, 2.0),
        "accel_noise_floor_g": number(value.get("accel_noise_floor_g"), 0.0, 1.0),
        "gyro_noise_floor_dps": number(value.get("gyro_noise_floor_dps"), 0.0, 100.0),
    }


def public_instrument(metadata):
    result = {}
    if "profile" in metadata:
        profile = metadata["profile"]
        if not isinstance(profile, str) or profile not in (
                "balanced", "ambient", "performance", "percussion", "orientation"):
            raise ValueError("capture instrument profile is unsupported")
        result["profile"] = profile
    bounds = {"sensitivity": (0.25, 4.0), "output_gain": (0.0, 2.0),
              "response": (0.25, 4.0), "spectral_motion": (0.0, 1.0),
              "packet_rate_hz": (1, 50)}
    for key, (low, high) in bounds.items():
        if key not in metadata:
            continue
        value = metadata[key]
        if (isinstance(value, bool) or not isinstance(value, (int, float)) or
                not math.isfinite(value) or not low <= value <= high or
                (key == "packet_rate_hz" and not isinstance(value, int))):
            raise ValueError(f"capture instrument {key} is outside its supported numeric range")
        result[key] = value
    return result


def document(records, metadata, decoder, source):
    if not records:
        raise ValueError("no complete CRC-verified sensor records")
    if len(records) > MAX_SAMPLES or records[-1][0] - records[0][0] > MAX_DURATION_US:
        raise ValueError("capture exceeds 30,000 samples or 120 seconds")
    csv_text = io.StringIO(newline="")
    csv_text.write(HEADER + "\n")
    writer = csv.writer(csv_text, lineterminator="\n")
    for row in records:
        writer.writerow([row[0], *(format(value, ".9g") for value in row[1:7]), row[7]])
    result = {
        "schema": "wledimuudp.imu-trace.v1",
        "source": source,
        "csv": csv_text.getvalue(),
        "capture": {
            "format": "WIMU serial v1; 44 bytes; CRC16-CCITT",
            "samples": len(records),
            "sequence_gaps": decoder.sequence_gaps,
            "corrupt_candidates": decoder.corrupt_candidates,
            "skipped_bytes": decoder.skipped_bytes,
            "trailing_bytes": len(decoder.buffer),
            "limit_discarded_records": decoder.limit_discarded_records,
            "physical_lighting_observed": False,
            "replay_state": "fresh filters from recorded calibration; initial warm-up may differ",
        },
    }
    if isinstance(metadata, dict):
        calibration = metadata.get("calibration")
        if calibration is not None:
            result["calibration"] = public_calibration(calibration)
        # Copy only public instrument fields, never arbitrary device metadata.
        result["instrument"] = public_instrument(metadata)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--port", help="explicit physical serial port; sends T/start and t/stop only")
    inputs.add_argument("--decode", type=Path, help="offline WIMU binary file; origin remains unknown")
    parser.add_argument("--seconds", type=float, default=20.0)
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--output", type=Path, required=True, help="new .json trace file; never overwritten")
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or not 0.1 <= args.seconds <= 120.0:
        parser.error("--seconds must be finite in 0.1..120")
    if not 9600 <= args.baud <= 2_000_000:
        parser.error("--baud must be in 9600..2000000")
    if args.output.exists():
        parser.error("--output exists; choose a new file")
    try:
        if args.decode:
            records, metadata, decoder = decode_file(args.decode)
            source = {"kind": "unknown", "description": "CRC-verified WIMU file; physical origin not verified"}
        else:
            records, metadata, decoder = capture_serial(args.port, args.seconds, args.baud)
            source = {"kind": "captured", "description": "Explicit serial sensor acquisition",
                      "device": args.port, "baud": args.baud}
        result = document(records, metadata, decoder, source)
        # Validate JSON before creating the output. O_EXCL protects recordings
        # even if another process races the earlier existence check.
        encoded = json.dumps(result, indent=2, allow_nan=False) + "\n"
        with args.output.open("x", encoding="utf-8") as handle:
            handle.write(encoded)
        print(f"Recorded {len(records)} sensor samples -> {args.output}")
        print(f"Sequence gaps={decoder.sequence_gaps}; corrupt candidates={decoder.corrupt_candidates}")
        print("This records sensor data, not microphone audio or physical lighting observations.")
        return 0
    except (OSError, ValueError, RuntimeError) as error:
        print(f"capture: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
