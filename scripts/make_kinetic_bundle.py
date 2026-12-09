#!/usr/bin/env python3
"""Assemble source-bound Kinetic Lab bundles; never flash or copy credentials.

The legacy make_release_bundle.py remains independent. These commands package
already-built binaries. CI/operator build and execution evidence remain separate
from packaging integrity checks.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import importlib.metadata
import json
import os
from pathlib import Path, PurePosixPath
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]
BUNDLE_SCHEMA = "wledimuudp.kinetic-bundle.v1"
FIRMWARE_SCHEMA = "wledimuudp.firmware-handoff.v1"
BUILD_SCHEMA = "wledimuudp.build-provenance.v1"
PROFILES = {
    "balanced": "esp32s3", "ambient": "esp32s3_ambient",
    "performance": "esp32s3_performance", "percussion": "esp32s3_percussion",
    "orientation": "esp32s3_orientation",
}
TOOLS = ("host_probe", "mapping_probe", "kinetic_probe")
LAB_ASSETS = (
    "tools/kinetic_lab/server.py", "tools/kinetic_lab/fixtures.py",
    "tools/kinetic_lab/index.html", "tools/kinetic_lab/app.js",
    "tools/kinetic_lab/style.css", "tools/kinetic_lab/launch.bat",
    "tools/kinetic_lab/launch.sh", "tools/kinetic_lab/README.md",
)
PUBLIC_FILES = (
    "README.md", "CHANGELOG.md", "VERSION", "requirements-dev.txt",
    "config/wifi.example.hpp", "config/instrument.example.hpp", "config/instrument.hpp",
    "scripts/record_imu.py", "scripts/characterize_kinetic_mapping.py",
    "scripts/make_kinetic_bundle.py",
)
CACHE_PARTS = {
    ".git", ".pio", ".pio-core", ".venv", "__pycache__", "node_modules",
    ".cache", ".pytest_cache", ".vscode", "dist",
}
SYSTEM_DLLS = {
    "advapi32.dll", "bcrypt.dll", "comdlg32.dll", "crypt32.dll", "gdi32.dll",
    "imm32.dll", "iphlpapi.dll", "kernel32.dll", "msvcrt.dll", "ncrypt.dll",
    "ntdll.dll", "ole32.dll", "oleaut32.dll", "rpcrt4.dll", "secur32.dll",
    "setupapi.dll", "shell32.dll", "shlwapi.dll", "ucrtbase.dll", "user32.dll",
    "userenv.dll", "version.dll", "winhttp.dll", "wininet.dll", "winmm.dll",
    "ws2_32.dll", "wtsapi32.dll",
}
MAX_BINARY_BYTES = 64 * 1024 * 1024


class PackagingError(RuntimeError):
    pass


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonical_json(value: object) -> bytes:
    return (json.dumps(value, sort_keys=True, indent=2, ensure_ascii=False) + "\n").encode("utf-8")


def safe_relative(value: str) -> str:
    if (not isinstance(value, str) or not value or "\\" in value or ":" in value
            or any(ord(character) < 32 or ord(character) == 127 for character in value)
            or any(part in ("", ".", "..") for part in value.split("/"))
            or PurePosixPath(value).is_absolute()):
        raise PackagingError("invalid or traversing payload path")
    return value


def forbidden_path(value: str) -> bool:
    parts = PurePosixPath(value).parts
    name = parts[-1].lower()
    return (
        any(part.lower() in CACHE_PARTS for part in parts)
        or name.endswith((".local.hpp", ".pyc", ".pyo", ".pem", ".key"))
        or name == ".env" or name.startswith(".env.")
        or name in {"credentials.json", "credentials.txt", "secrets.json"}
    )


def git(root: Path, *args: str) -> bytes:
    try:
        return subprocess.run(["git", *args], cwd=root, check=True, capture_output=True).stdout
    except (OSError, subprocess.CalledProcessError) as error:
        raise PackagingError(f"Git command failed: {' '.join(args[:2])}") from error


def assert_clean(root: Path, expected_commit: str | None = None) -> None:
    # Ignore rules may hide local headers. Inspect names, never their contents.
    config = root / "config"
    if config.is_dir() and any(config.rglob("*.local.hpp")):
        raise PackagingError("local configuration headers are present; use a clean credential-free build checkout")
    if git(root, "status", "--porcelain=v1", "-z", "--untracked-files=all"):
        raise PackagingError("source checkout is dirty or has untracked source; commit changes before packaging")
    commit = git(root, "rev-parse", "HEAD").decode().strip()
    if expected_commit is not None and commit != expected_commit:
        raise PackagingError("source HEAD changed during packaging")


class Source:
    def __init__(self, root: Path):
        self.root = root.resolve()
        assert_clean(self.root)
        self.commit = git(self.root, "rev-parse", "--verify", "HEAD").decode().strip()
        self.tree = git(self.root, "rev-parse", "HEAD^{tree}").decode().strip()
        self.commit_time = int(git(self.root, "show", "-s", "--format=%ct", "HEAD"))
        self.entries: dict[str, tuple[str, str]] = {}
        for record in git(self.root, "ls-tree", "-rz", "--full-tree", "HEAD").split(b"\0"):
            if not record:
                continue
            metadata, raw_path = record.split(b"\t", 1)
            mode, kind, sha = metadata.decode("ascii").split()
            path = safe_relative(raw_path.decode("utf-8"))
            if kind != "blob" or mode not in {"100644", "100755"}:
                raise PackagingError(f"unsupported tracked symlink/submodule: {path}")
            if forbidden_path(path):
                raise PackagingError(f"tracked credential/cache file is forbidden: {path}")
            self.entries[path] = (mode, sha)
        wifi = self.read("config/wifi.example.hpp").decode("utf-8")
        for name in ("kWifiSsid", "kWifiPassword"):
            pattern = rf'^\s*(?:inline\s+)?constexpr\s+char\s+{name}\s*\[\s*\]\s*=\s*"CHANGE_ME"\s*;'
            if len(re.findall(pattern, wifi, re.MULTILINE)) != 1:
                raise PackagingError("public Wi-Fi template must contain exact CHANGE_ME placeholders")
        self.version = self.read("VERSION").decode("utf-8").strip()
        if not re.fullmatch(r"\d+\.\d+\.\d+", self.version):
            raise PackagingError("invalid project VERSION")

    def read(self, path: str) -> bytes:
        path = safe_relative(path)
        if path not in self.entries:
            raise PackagingError(f"required tracked source file is missing: {path}")
        return git(self.root, "cat-file", "blob", self.entries[path][1])

    def identity(self) -> dict:
        return {"commit": self.commit, "tree": self.tree,
                "commit_timestamp_utc": self.commit_time,
                "version": self.version, "clean_checkout": True}


def read_regular(path: Path, allowed_root: Path, maximum: int = MAX_BINARY_BYTES) -> bytes:
    base = allowed_root.resolve()
    candidate = path.absolute()
    if not candidate.resolve().is_relative_to(base):
        raise PackagingError("payload source escapes its permitted directory")
    cursor = candidate
    while cursor != base:
        if cursor.is_symlink():
            raise PackagingError("symlinked binary or payload input is not accepted")
        if cursor.parent == cursor:
            raise PackagingError("payload source has an invalid parent")
        cursor = cursor.parent
    if not candidate.is_file() or candidate.stat().st_size > maximum:
        raise PackagingError(f"missing or oversized payload input: {candidate.name}")
    return candidate.read_bytes()


def native_info(data: bytes, target: str) -> dict:
    if target == "linux":
        if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] not in (1, 2) or data[5] not in (1, 2):
            raise PackagingError("Linux native tool is not an ELF executable")
        endian = "<" if data[5] == 1 else ">"
        machine = struct.unpack_from(endian + "H", data, 18)[0]
        return {"format": "ELF", "bits": 64 if data[4] == 2 else 32, "machine": machine}
    if target != "windows" or len(data) < 128 or data[:2] != b"MZ":
        raise PackagingError("Windows native tool is not a PE executable")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe > len(data) - 24 or data[pe:pe + 4] != b"PE\0\0":
        raise PackagingError("invalid PE executable header")
    machine, sections = struct.unpack_from("<HH", data, pe + 4)
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    if optional_size < 112 or optional + optional_size + sections * 40 > len(data):
        raise PackagingError("truncated PE section/optional header")
    magic = struct.unpack_from("<H", data, optional)[0]
    if magic not in (0x10B, 0x20B):
        raise PackagingError("unsupported PE optional header")
    directories = optional + (112 if magic == 0x20B else 96)
    count_offset = optional + (108 if magic == 0x20B else 92)
    count = struct.unpack_from("<I", data, count_offset)[0]
    if directories + min(count, 16) * 8 > optional + optional_size:
        raise PackagingError("truncated PE data directory")
    section_table = optional + optional_size

    def offset(rva: int, length: int = 1) -> int:
        for index in range(sections):
            entry = section_table + index * 40
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<IIII", data, entry + 8)
            if virtual_address <= rva < virtual_address + max(virtual_size, raw_size):
                relative = rva - virtual_address
                if relative + length > raw_size or raw_offset + relative + length > len(data):
                    break
                return raw_offset + relative
        raise PackagingError("PE import directory references unavailable bytes")

    imports = []
    if count > 1:
        import_rva, import_size = struct.unpack_from("<II", data, directories + 8)
        if import_rva:
            if import_size < 20 or import_size > 1024 * 1024:
                raise PackagingError("invalid PE import table size")
            terminated = False
            for index in range(min(import_size // 20, 1024)):
                at = offset(import_rva + index * 20, 20)
                descriptor = struct.unpack_from("<IIIII", data, at)
                if not any(descriptor):
                    terminated = True
                    break
                name_at = offset(descriptor[3])
                end = data.find(b"\0", name_at, min(name_at + 261, len(data)))
                if end < 0:
                    raise PackagingError("unterminated PE import name")
                try:
                    name = data[name_at:end].decode("ascii").lower()
                except UnicodeError as error:
                    raise PackagingError("invalid PE import name") from error
                if name not in SYSTEM_DLLS and not (
                    name.endswith(".dll") and name.startswith(("api-ms-win-", "ext-ms-win-"))
                ):
                    raise PackagingError(f"non-system Windows DLL required: {name}; rebuild with static MinGW runtimes")
                imports.append(name)
            if not terminated:
                raise PackagingError("unterminated PE import table")
    if count > 13 and any(struct.unpack_from("<II", data, directories + 13 * 8)):
        raise PackagingError("delay-imported native tools are unsupported; use the static Windows build")
    return {"format": "PE", "bits": 64 if magic == 0x20B else 32,
            "machine": machine, "system_imports": sorted(set(imports))}


def firmware_info(data: bytes) -> dict:
    if len(data) < 32 or data[0] != 0xE9 or not 1 <= data[1] <= 16:
        raise PackagingError("firmware is not a recognizable ESP application image")
    chip_id = struct.unpack_from("<H", data, 12)[0]
    if chip_id != 9:
        raise PackagingError("firmware image is not tagged for ESP32-S3")
    # esptool v4.5.1: common-header byte 3 stores flash size in its high
    # nibble. ESP32ROM.FLASH_SIZES maps 4MB to 0x20; ESP32S3ROM inherits it.
    flash_size_code = data[3] >> 4
    if flash_size_code != 2:
        raise PackagingError("firmware flash-size header must be 4MB for the reference ESP32-S3-Matrix")
    return {"format": "ESP application image", "chip_id": chip_id, "segments": data[1],
            "flash_size_code": flash_size_code, "flash_size_bytes": 4 * 1024 * 1024}


def validate_build_provenance(stamp: dict, source: Source, environment: str,
                              filename: str, content: bytes, target: str) -> dict:
    if not isinstance(stamp, dict) or stamp.get("schema") != BUILD_SCHEMA:
        raise PackagingError("missing or invalid build provenance schema; rebuild from the clean source")
    expected_platform = "espressif32" if target == "firmware" else "native"
    if stamp.get("environment") != environment or stamp.get("platform") != expected_platform:
        raise PackagingError("build provenance environment/platform mismatch")
    if target in {"linux", "windows"} and stamp.get("host_platform") != target.capitalize():
        raise PackagingError("native build provenance host platform mismatch")
    identity = stamp.get("source")
    if (not isinstance(identity, dict) or identity.get("commit") != source.commit
            or identity.get("tree") != source.tree):
        raise PackagingError("build provenance commit/tree is stale; rebuild from the current source HEAD")
    if (identity.get("tracked_clean") is not True
            or identity.get("local_configuration_headers_absent") is not True):
        raise PackagingError("build provenance records dirty or private configuration; rebuild in a clean checkout")
    artifact = stamp.get("artifact")
    if (not isinstance(artifact, dict) or artifact.get("name") != filename
            or artifact.get("sha256") != digest(content) or artifact.get("bytes") != len(content)):
        raise PackagingError("build provenance artifact name/checksum/size mismatch; rebuild the actual binary")
    for name in ("compiler_version", "platformio_version", "host_platform"):
        if not isinstance(stamp.get(name), str) or not stamp[name].strip():
            raise PackagingError("build provenance tool/platform version is missing")
    return stamp


def read_build_provenance(source: Source, environment: str, filename: str,
                          content: bytes, target: str) -> dict:
    path = source.root / ".pio" / "build" / environment / "BUILD_PROVENANCE.json"
    try:
        stamp = json.loads(read_regular(path, source.root, 1024 * 1024))
    except ValueError as error:
        raise PackagingError("invalid build provenance JSON") from error
    return validate_build_provenance(stamp, source, environment, filename, content, target)


def tool_versions() -> dict:
    versions: dict[str, object] = {
        "python": platform.python_version(),
        "packaging_host": {"system": platform.system(), "machine": platform.machine()},
    }
    for package in ("platformio", "clang-format"):
        try:
            versions[package] = importlib.metadata.version(package)
        except importlib.metadata.PackageNotFoundError:
            versions[package] = "not installed in packaging interpreter"
    for name in ("git", "g++"):
        executable = shutil.which(name)
        if executable:
            try:
                result = subprocess.run([executable, "--version"], capture_output=True, text=True,
                                        check=True, timeout=10)
                versions[name] = result.stdout.splitlines()[0]
            except (OSError, subprocess.SubprocessError, IndexError):
                versions[name] = "version unavailable"
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR", str(Path.home() / ".platformio")))
    packages = {}
    for name in ("framework-arduinoespressif32", "toolchain-xtensa-esp32s3", "tool-esptoolpy"):
        info = core / "packages" / name / "package.json"
        if info.is_file():
            try:
                packages[name] = json.loads(info.read_text())["version"]
            except (ValueError, KeyError, OSError):
                packages[name] = "version unavailable"
    versions["embedded_packages"] = packages
    return versions


@contextmanager
def new_output(root: Path, output: Path):
    destination = output.expanduser().absolute()
    if destination.exists() or destination.is_symlink():
        raise PackagingError("output already exists; choose a new directory (nothing was deleted)")
    resolved = destination.resolve()
    if resolved.is_relative_to(root.resolve()):
        relative = str(resolved.relative_to(root.resolve()))
        result = subprocess.run(["git", "check-ignore", "--quiet", "--no-index", relative], cwd=root)
        if result.returncode:
            raise PackagingError("output inside the source checkout must be ignored, for example dist/...")
    destination.parent.mkdir(parents=True, exist_ok=True)
    stage = Path(tempfile.mkdtemp(prefix=destination.name + ".stage-", dir=destination.parent))
    try:
        yield stage
        if destination.exists() or destination.is_symlink():
            raise PackagingError("output appeared during assembly; refusing replacement")
        stage.rename(destination)
    finally:
        # This private staging directory was created by this invocation.
        # Never recursively delete a user-selected existing output directory.
        if stage.exists():
            shutil.rmtree(stage)


def put(stage: Path, path: str, data: bytes, files: dict, kind: str,
        executable: bool = False, metadata: dict | None = None) -> None:
    path = safe_relative(path)
    if path in files or forbidden_path(path):
        raise PackagingError("duplicate, credential, or cache payload path")
    target = stage / path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(data)
    target.chmod(0o755 if executable else 0o644)
    files[path] = {"sha256": digest(data), "bytes": len(data), "kind": kind,
                   "mode": "0755" if executable else "0644"}
    if metadata is not None:
        files[path]["binary"] = metadata


def finish(stage: Path, manifest: dict) -> None:
    content = canonical_json(manifest)
    (stage / "MANIFEST.json").write_bytes(content)
    checksums = {path: value["sha256"] for path, value in manifest["files"].items()}
    checksums["MANIFEST.json"] = digest(content)
    (stage / "SHA256SUMS").write_text(
        "".join(f"{checksum}  {path}\n" for path, checksum in sorted(checksums.items())),
        encoding="utf-8", newline="\n",
    )


def local_firmware(source: Source, stage: Path, files: dict) -> dict:
    images = {}
    build = source.root / ".pio" / "build"
    for profile, environment in PROFILES.items():
        content = read_regular(build / environment / "firmware.bin", source.root, 4 * 1024 * 1024)
        provenance = read_build_provenance(source, environment, "firmware.bin", content, "firmware")
        info = firmware_info(content)
        path = f"firmware/{profile}/firmware.bin"
        put(stage, path, content, files, "firmware", metadata=info)
        images[profile] = {"environment": environment, "path": path,
                           "sha256": digest(content), "bytes": len(content),
                           "build_provenance": provenance}
    return images


def firmware_manifest(source: Source, images: dict, files: dict) -> dict:
    return {
        "schema": FIRMWARE_SCHEMA, "source": source.identity(), "profiles": images, "files": files,
        "board": "Waveshare ESP32-S3-Matrix", "board_flash_bytes": 4 * 1024 * 1024,
        "sensor": "QMI8658/QMI8658C",
        "protocol": "AudioSync-V2/00002", "tool_versions": tool_versions(),
        "public_build_policy": {
            "wifi_placeholders": "CHANGE_ME", "local_configuration_headers_absent": True,
            "template_sha256": digest(source.read("config/wifi.example.hpp")),
            "requires_manual_local_configuration_and_rebuild": True,
            "binary_origin": "already-built artifacts; build provenance and binary hashes are checked, execution evidence remains separate",
        },
        "physical_observation": False,
    }


def export_firmware(root: Path, output: Path) -> dict:
    source = Source(root)
    with new_output(source.root, output) as stage:
        files: dict = {}
        images = local_firmware(source, stage, files)
        manifest = firmware_manifest(source, images, files)
        finish(stage, manifest)
        assert_clean(source.root, source.commit)
        verify_directory(stage, FIRMWARE_SCHEMA)
    return manifest


def provided_firmware(source: Source, directory: Path, stage: Path, files: dict) -> dict:
    directory = directory.resolve()
    handoff = verify_directory(directory, FIRMWARE_SCHEMA)
    if handoff.get("source", {}).get("commit") != source.commit or handoff["source"].get("tree") != source.tree:
        raise PackagingError("firmware handoff commit/tree does not match the current source HEAD")
    policy = handoff.get("public_build_policy", {})
    if (policy.get("wifi_placeholders") != "CHANGE_ME"
            or policy.get("local_configuration_headers_absent") is not True
            or policy.get("template_sha256") != digest(source.read("config/wifi.example.hpp"))):
        raise PackagingError("firmware handoff does not match the public placeholder configuration")
    images = handoff.get("profiles")
    if not isinstance(images, dict) or set(images) != set(PROFILES):
        raise PackagingError("firmware handoff must contain exactly all five profiles")
    expected_paths = set()
    for profile, environment in PROFILES.items():
        record = images[profile]
        path = f"firmware/{profile}/firmware.bin"
        if record.get("path") != path or record.get("environment") != environment:
            raise PackagingError("firmware handoff profile paths/environments are inconsistent")
        content = read_regular(directory / path, directory, 4 * 1024 * 1024)
        if record.get("sha256") != digest(content) or record.get("bytes") != len(content):
            raise PackagingError("firmware profile checksum/size mismatch")
        validate_build_provenance(record.get("build_provenance"), source, environment,
                                  "firmware.bin", content, "firmware")
        put(stage, path, content, files, "firmware", metadata=firmware_info(content))
        expected_paths.add(path)
    if set(handoff["files"]) != expected_paths:
        raise PackagingError("firmware handoff contains unexpected payloads")
    put(stage, "firmware/BUILD_MANIFEST.json", canonical_json(handoff), files, "firmware-provenance")
    return handoff


def verify_fixtures(source: Source) -> None:
    try:
        manifest = json.loads(source.read("fixtures/kinetic/manifest.json"))
    except ValueError as error:
        raise PackagingError("invalid replay fixture manifest") from error
    if manifest.get("synthetic_only") is not True or not manifest.get("fixtures"):
        raise PackagingError("synthetic replay fixture provenance is missing")
    expected = set()
    for fixture in manifest["fixtures"]:
        path = "fixtures/kinetic/" + safe_relative(fixture["file"])
        if path in expected:
            raise PackagingError("duplicate replay fixture entry")
        content = source.read(path)
        if digest(content) != fixture.get("sha256") or len(content) != fixture.get("bytes"):
            raise PackagingError(f"fixture checksum/size mismatch: {path}")
        expected.add(path)
    actual = {path for path in source.entries if path.startswith("fixtures/kinetic/") and path.endswith(".csv")}
    if actual != expected:
        raise PackagingError("replay fixture manifest does not cover every packaged CSV")


def add_source_archive(source: Source, stage: Path, files: dict) -> str:
    path = f"source/WLEDIMUUDP-{source.commit}.zip"
    archive = stage / path
    archive.parent.mkdir(parents=True, exist_ok=True)
    stamp = time.gmtime(max(source.commit_time, 315532800))[:6]
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as bundle:
        for name, (mode, _) in sorted(source.entries.items()):
            entry = zipfile.ZipInfo(name, date_time=stamp)
            entry.create_system = 3
            entry.external_attr = int(mode, 8) << 16
            entry.compress_type = zipfile.ZIP_DEFLATED
            bundle.writestr(entry, source.read(name))
    content = archive.read_bytes()
    files[path] = {"sha256": digest(content), "bytes": len(content),
                   "kind": "exact-tracked-source-archive", "mode": "0644"}
    return path



def start_here(source: Source, target: str, source_archive: str | None) -> str:
    launcher = "START_KINETIC_LAB.bat" if target == "windows" else "sh START_KINETIC_LAB.sh"
    return f"""# WLEDIMUUDP Kinetic Lab — {target}

Source commit: {source.commit}
Source tree: {source.tree}
Project version: {source.version}

## Start the evaluator

Install Python 3.12 (the supported evaluation baseline; the lab requires 3.10+),
extract the complete bundle, then run {launcher}.
The supplied native tools are for {target}; keep the directory layout intact.
The evaluator listens only on 127.0.0.1 and sends no UDP lighting packets.
An existing browser is required. Linux also requires its normal system C/C++ runtime.

The lighting panel is illustrative, not an emulation or physical observation of
a WLED effect. All spectra are synthetic control data, including captured-IMU replay.
Python is a prerequisite and is not bundled. Serial capture additionally needs
pyserial==3.5; simulation and offline replay use only Python's standard library.

## Firmware and credentials

Five compiled ESP32-S3 application images for the reference 4MB-flash Matrix
board are under firmware/.
They use the public CHANGE_ME Wi-Fi placeholders and do not join a Wi-Fi network.
For a physical sender, manually configure a local credential header in a source
checkout and rebuild the selected profile. Do not publish the resulting private
configuration or credential-bearing firmware. No bundle command flashes a board.

These application images are not merged whole-flash images. Use the documented
manual PlatformIO build/upload workflow from the exact source, board and profile.
Physical lighting compatibility remains pending until observed on named hardware
and WLED software; compilation and host tests do not establish it.

## Contents and integrity

- tools/: three native probes and the Kinetic Lab browser evaluator.
- scripts/record_imu.py: explicit serial recording and offline trace decoding.
- fixtures/kinetic/: synthetic sensor inputs with provenance and hashes.
- config/: public examples only.
- docs/: architecture, protocol, mapping, laboratory, evaluation and evidence records.
- MANIFEST.json and SHA256SUMS: source identities and every payload's size/hash.
- Source: {source_archive or f'https://github.com/techrote/WLEDIMUUDP/tree/{source.commit}'}

Run "python scripts/make_kinetic_bundle.py verify --input ." after extraction to
check payload hashes. This is an integrity manifest, not a digital signature.
Build execution and final CI status are recorded separately from package assembly.
"""


def bundle(root: Path, output: Path, target: str, firmware_dir: Path | None = None,
           include_source: bool = False) -> dict:
    if target not in {"linux", "windows"}:
        raise PackagingError("platform must be linux or windows")
    source = Source(root)
    verify_fixtures(source)
    with new_output(source.root, output) as stage:
        files: dict = {}
        if firmware_dir is None:
            images = local_firmware(source, stage, files)
            firmware_files = {path: dict(value) for path, value in files.items()}
            handoff = firmware_manifest(source, images, firmware_files)
            put(stage, "firmware/BUILD_MANIFEST.json", canonical_json(handoff), files, "firmware-provenance")
        else:
            handoff = provided_firmware(source, firmware_dir, stage, files)
        suffix = ".exe" if target == "windows" else ""
        native = {}
        for name in TOOLS:
            program = source.root / ".pio" / "build" / name / ("program" + suffix)
            content = read_regular(program, source.root)
            provenance = read_build_provenance(source, name, "program" + suffix, content, target)
            info = native_info(content, target)
            path = f"tools/{name}{suffix}"
            put(stage, path, content, files, "native-tool", executable=True, metadata=info)
            native[name] = {"path": path, **info, "build_provenance": provenance}
        if len({(info["bits"], info["machine"]) for info in native.values()}) != 1:
            raise PackagingError("native tools do not share one target architecture")
        selected = set(PUBLIC_FILES) | set(LAB_ASSETS)
        selected |= {path for path in source.entries if path.startswith(("docs/", "fixtures/kinetic/"))}
        for path in sorted(selected):
            if path.startswith("config/"):
                kind = "public-config"
            elif path.startswith("docs/"):
                kind = "documentation"
            elif path.startswith("fixtures/"):
                kind = "replay-fixture"
            else:
                kind = "evaluator-asset"
            mode = source.entries.get(path, ("100644", ""))[0]
            put(stage, path, source.read(path), files, kind, executable=(mode == "100755"))
        archive = add_source_archive(source, stage, files) if include_source else None
        if target == "windows":
            launch = '@echo off\r\ncall "%~dp0tools\\kinetic_lab\\launch.bat" %*\r\n'
            put(stage, "START_KINETIC_LAB.bat", launch.encode(), files, "launcher")
        else:
            launch = '#!/bin/sh\nset -eu\nexec sh "$(dirname -- "$0")/tools/kinetic_lab/launch.sh" "$@"\n'
            put(stage, "START_KINETIC_LAB.sh", launch.encode(), files, "launcher", executable=True)
        put(stage, "START_HERE.md", start_here(source, target, archive).encode(), files, "instructions")
        manifest = {
            "schema": BUNDLE_SCHEMA, "source": source.identity(), "platform": target,
            "native_tools": native, "firmware_profiles": handoff["profiles"],
            "firmware_source": handoff["source"], "tool_versions": tool_versions(),
            "firmware_tool_versions": handoff["tool_versions"],
            "protocol": "AudioSync-V2/00002", "synthetic_spectrum": True,
            "physical_observation": False, "automatic_flashing": False,
            "wifi_placeholders": "CHANGE_ME", "python_prerequisite": "3.12 supported baseline; minimum 3.10",
            "files": files,
        }
        finish(stage, manifest)
        assert_clean(source.root, source.commit)
        verify_directory(stage, BUNDLE_SCHEMA)
    return manifest


def verify_directory(directory: Path, expected_schema: str | None = None) -> dict:
    directory = directory.resolve()
    content = read_regular(directory / "MANIFEST.json", directory, 4 * 1024 * 1024)
    try:
        manifest = json.loads(content)
    except ValueError as error:
        raise PackagingError("invalid package manifest") from error
    if not isinstance(manifest, dict) or manifest.get("schema") not in {BUNDLE_SCHEMA, FIRMWARE_SCHEMA}:
        raise PackagingError("unknown package manifest schema")
    if expected_schema is not None and manifest["schema"] != expected_schema:
        raise PackagingError("unexpected package manifest schema")
    files = manifest.get("files")
    if not isinstance(files, dict) or not files:
        raise PackagingError("manifest payload list is missing")
    expected = set()
    checksums = {"MANIFEST.json": digest(content)}
    for path, record in files.items():
        path = safe_relative(path)
        if forbidden_path(path) or not isinstance(record, dict):
            raise PackagingError("forbidden or malformed payload record")
        data = read_regular(directory / path, directory)
        if digest(data) != record.get("sha256") or len(data) != record.get("bytes"):
            raise PackagingError(f"payload checksum/size mismatch: {path}")
        expected.add(path)
        checksums[path] = record["sha256"]
    actual = set()
    for path in directory.rglob("*"):
        if path.is_symlink():
            raise PackagingError("symlink in packaged output")
        if path.is_file():
            actual.add(path.relative_to(directory).as_posix())
    if actual != expected | {"MANIFEST.json", "SHA256SUMS"}:
        raise PackagingError("unlisted or missing files in packaged output")
    sums = read_regular(directory / "SHA256SUMS", directory, 4 * 1024 * 1024).decode("utf-8")
    canonical = "".join(f"{checksum}  {path}\n" for path, checksum in sorted(checksums.items()))
    if sums != canonical:
        raise PackagingError("SHA256SUMS does not match the manifest and payloads")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, default=ROOT, help="source checkout (defaults to this script's repository)")
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser("export-firmware", help="export all five images for same-source Windows CI handoff")
    export.add_argument("--output", type=Path, required=True)
    assemble = commands.add_parser("bundle", help="assemble a new platform evaluator directory")
    assemble.add_argument("--platform", choices=("linux", "windows"), required=True)
    assemble.add_argument("--output", type=Path, required=True)
    assemble.add_argument("--firmware-dir", type=Path, help="verified export-firmware output from the same commit/tree")
    assemble.add_argument("--include-source", action="store_true")
    verify = commands.add_parser("verify", help="check extracted payloads without requiring Git")
    verify.add_argument("--input", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "export-firmware":
        manifest = export_firmware(args.repo, args.output)
    elif args.command == "bundle":
        manifest = bundle(args.repo, args.output, args.platform, args.firmware_dir, args.include_source)
    else:
        manifest = verify_directory(args.input)
    print(json.dumps({"status": "pass", "schema": manifest["schema"],
                      "source_commit": manifest["source"]["commit"], "payloads": len(manifest["files"])}))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (PackagingError, OSError, ValueError, KeyError, TypeError, UnicodeError) as error:
        print(f"kinetic-bundle: {error}", file=sys.stderr)
        raise SystemExit(1) from error

