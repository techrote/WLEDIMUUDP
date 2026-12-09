"""PlatformIO post-link provenance for distributable binaries, never credentials.

This is a build record, not a cryptographic attestation. The packager requires a
matching clean source identity, no local configuration headers and exact bytes.
Attach only to the actual produced file: a no-op build must not bless an old
binary with a new source identity.
"""
Import("env")

import hashlib
import importlib.metadata
import json
from pathlib import Path
import platform
import subprocess


def source_state(root):
    def git(*args):
        return subprocess.run(["git", *args], cwd=root, check=True,
                              capture_output=True, text=True).stdout.strip()
    local_absent = not any((root / "config").rglob("*.local.hpp"))
    try:
        return {"commit": git("rev-parse", "HEAD"),
                "tree": git("rev-parse", "HEAD^{tree}"),
                "tracked_clean": not git("status", "--porcelain=v1", "--untracked-files=all"),
                "local_configuration_headers_absent": local_absent}
    except (OSError, subprocess.CalledProcessError):
        # A user may build the distributed source ZIP without a Git checkout.
        # The binary remains buildable, but cannot be packaged as source-bound.
        return {"commit": None, "tree": None, "tracked_clean": False,
                "local_configuration_headers_absent": local_absent}


ROOT = Path(env.subst("$PROJECT_DIR"))
START_SOURCE = source_state(ROOT)


def record_build(source, target, env):
    artifact = Path(target[0].get_abspath())
    final_source = source_state(ROOT)
    if final_source != START_SOURCE:
        final_source["tracked_clean"] = False
    final_source["local_configuration_headers_absent"] = (
        START_SOURCE["local_configuration_headers_absent"] and
        final_source["local_configuration_headers_absent"])
    content = artifact.read_bytes()
    try:
        compiler = subprocess.run([env.subst("$CXX"), "--version"], check=True,
                                  capture_output=True, text=True, timeout=10).stdout.splitlines()[0]
    except (OSError, subprocess.SubprocessError, IndexError):
        compiler = "unavailable; inspect CI build log"
    record = {
        "schema": "wledimuudp.build-provenance.v1",
        "environment": env.subst("$PIOENV"),
        "platform": env.PioPlatform().name,
        "host_platform": platform.system(),
        "source": final_source,
        "artifact": {"name": artifact.name, "sha256": hashlib.sha256(content).hexdigest(),
                     "bytes": len(content)},
        "compiler_version": compiler,
        "platformio_version": importlib.metadata.version("platformio"),
    }
    path = Path(env.subst("$BUILD_DIR")) / "BUILD_PROVENANCE.json"
    temporary = path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    temporary.replace(path)
    print("Recorded binary provenance:", path.name, record["environment"])


if env.PioPlatform().name == "native":
    env.AddPostAction("$PROGPATH", record_build)
else:
    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", record_build)
