#!/usr/bin/env python3
"""Check pinned clang-format; emit reviewable replacement chunks on failure."""
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
failed = False
for folder in ("lib", "src", "test", "config", "scripts"):
    for path in sorted((ROOT / folder).rglob("*")):
        if path.suffix not in (".cpp", ".hpp") or not path.is_file():
            continue
        source = path.read_text(encoding="utf-8")
        formatted = subprocess.run(["clang-format", str(path)], check=True, capture_output=True,
                                   text=True).stdout
        if source == formatted:
            continue
        failed = True
        print("FORMAT_FILE " + path.relative_to(ROOT).as_posix())
        for start in range(0, len(formatted), 3000):
            print("FORMAT_CHUNK " + json.dumps(formatted[start:start + 3000]))
        print("FORMAT_END")
if failed:
    raise SystemExit("Formatting differs. Commit the formatter output; this gate is not bypassed.")
print("Formatting is clean.")
