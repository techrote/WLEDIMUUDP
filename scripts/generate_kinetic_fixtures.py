#!/usr/bin/env python3
"""Materialize the C++ analytic sensor corpus; no hardware, UDP or credentials."""
from __future__ import annotations

import argparse
import csv
import hashlib
import io
import json
from pathlib import Path
import subprocess

SCHEMA = "wledimuudp.synthetic-sensor-fixtures.v1"
HEADER = [
    "timestamp_us", "ax_g", "ay_g", "az_g",
    "gx_dps", "gy_dps", "gz_dps", "valid",
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exporter", type=Path, required=True,
                        help="Compiled scripts/export_kinetic_fixtures.cpp")
    parser.add_argument("--output", type=Path, required=True,
                        help="Dedicated generated-fixture directory")
    args = parser.parse_args()
    exporter = args.exporter.resolve(strict=True)
    output = args.output.resolve()
    existing_manifest = output / "manifest.json"
    if output.exists() and any(output.iterdir()):
        if not existing_manifest.is_file():
            parser.error("Refusing to overwrite a nonempty directory without a fixture manifest")
        existing = json.loads(existing_manifest.read_text(encoding="utf-8"))
        if existing.get("schema") != SCHEMA:
            parser.error("Existing directory has a different manifest schema")
    names_result = subprocess.run(
        [str(exporter), "--list"], check=True, capture_output=True, text=True, timeout=30
    )
    names = names_result.stdout.splitlines()
    if len(names) != 14 or len(set(names)) != len(names):
        raise ValueError("Expected the complete fourteen-fixture corpus")
    output.mkdir(parents=True, exist_ok=True)
    fixtures = []
    for name in names:
        if not name or any(ch not in "abcdefghijklmnopqrstuvwxyz-" for ch in name):
            raise ValueError("Exporter returned an invalid fixture name")
        result = subprocess.run(
            [str(exporter), name], check=True, capture_output=True, text=True, timeout=30
        )
        text = result.stdout.replace("\r\n", "\n")
        rows = list(csv.DictReader(io.StringIO(text)))
        if not rows or list(rows[0]) != HEADER:
            raise ValueError(f"Invalid CSV schema for {name}")
        data = text.encode("utf-8")
        filename = name + ".csv"
        (output / filename).write_bytes(data)
        fixtures.append({
            "name": name,
            "file": filename,
            "sha256": hashlib.sha256(data).hexdigest(),
            "bytes": len(data),
            "samples": len(rows),
            "first_timestamp_us": int(rows[0]["timestamp_us"]),
            "last_timestamp_us": int(rows[-1]["timestamp_us"]),
            "provenance": "analytic-synthetic",
            "physical_observation": False,
            "nominal_sample_rate_hz": 200,
            "stationary_lead_in_s": 2,
        })
    manifest = {
        "schema": SCHEMA,
        "generator": "scripts/export_kinetic_fixtures.cpp",
        "definition": "test/fixtures/kinetic_traces.hpp",
        "motion_version": "KineticMotion-v1",
        "synthetic_only": True,
        "notes": [
            "No fixture is measured hardware or microphone audio.",
            "Sample-gap and invalid-range are deliberately adverse sensor inputs.",
            "CSV bytes are authoritative for replay; re-exporting on another math library "
            "may vary the last printed digits.",
            "Bias-drift is thirty seconds; other fixtures are eight seconds plus any "
            "explicit timestamp gap.",
        ],
        "fixtures": fixtures,
    }
    (output / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    print(f"Generated {len(fixtures)} analytic synthetic fixtures in {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
