"""Packaging contract tests use labelled, temporary, non-executable dummy images.

The byte arrays below are parser fixtures, never compiled deliverables. Production
bundles are built and exercised separately in CI from the source-bound artifacts.
"""
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch
import zipfile

MODULE_PATH = Path(__file__).resolve().parents[1] / "make_kinetic_bundle.py"
SPEC = importlib.util.spec_from_file_location("make_kinetic_bundle", MODULE_PATH)
packager = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(packager)

MARKER = b"PACKAGING_TEST_ONLY_NOT_A_COMPILED_DELIVERABLE"


def dummy_elf(machine=62):
    data = bytearray(128)
    data[:7] = b"\x7fELF\x02\x01\x01"
    struct.pack_into("<H", data, 18, machine)
    data[64:64 + len(MARKER)] = MARKER
    return bytes(data)


def dummy_esp(chip=9, flash_size_code=2):
    data = bytearray(128)
    data[0:2] = b"\xe9\x01"
    data[3] = flash_size_code << 4
    struct.pack_into("<H", data, 12, chip)
    data[64:64 + len(MARKER)] = MARKER
    return bytes(data)


def dummy_pe(dll="KERNEL32.dll", machine=0x8664):
    data = bytearray(1536)
    data[:2] = b"MZ"
    pe = 0x80
    struct.pack_into("<I", data, 0x3C, pe)
    data[pe:pe + 4] = b"PE\0\0"
    struct.pack_into("<HH", data, pe + 4, machine, 1)
    struct.pack_into("<H", data, pe + 20, 240)
    optional = pe + 24
    struct.pack_into("<H", data, optional, 0x20B)
    struct.pack_into("<I", data, optional + 108, 16)
    struct.pack_into("<II", data, optional + 112 + 8, 0x1000, 40)
    section = optional + 240
    data[section:section + 8] = b".idata\0\0"
    struct.pack_into("<IIII", data, section + 8, 0x200, 0x1000, 0x200, 0x200)
    struct.pack_into("<IIIII", data, 0x200, 0, 0, 0, 0x1030, 0x1060)
    name = dll.encode("ascii") + b"\0"
    data[0x230:0x230 + len(name)] = name
    data[0x500:0x500 + len(MARKER)] = MARKER
    return bytes(data)


class KineticPackagingTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="kinetic-packaging-test-")
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.root = self.base / "source"
        self.root.mkdir()
        self.run_git("init", "--quiet")
        self.run_git("config", "user.email", "packaging-test@example.invalid")
        self.run_git("config", "user.name", "Packaging Test Fixture")
        self.run_git("config", "core.autocrlf", "false")
        self.write(".gitignore", ".pio/\ndist/\n__pycache__/\nconfig/*.local.hpp\n")
        for name in set(packager.PUBLIC_FILES) | set(packager.LAB_ASSETS):
            self.write(name, "PACKAGING TEST FIXTURE ONLY\n")
        self.write("scripts/make_kinetic_bundle.py", MODULE_PATH.read_bytes())
        self.write("VERSION", "0.0.0\n")
        self.write("config/wifi.example.hpp",
                   'inline constexpr char kWifiSsid[] = "CHANGE_ME";\n'
                   'inline constexpr char kWifiPassword[] = "CHANGE_ME";\n')
        self.write("docs/rag/PACKAGING_TEST_ONLY.md", "Parser fixture, no physical observations.\n")
        self.write("docs/evidence/PACKAGING_TEST_ONLY.json", '{"physical_observation":false}\n')
        fixture = b"timestamp_us,ax,ay,az,gx,gy,gz,valid\n0,0,0,1,0,0,0,1\n"
        self.write("fixtures/kinetic/test_only.csv", fixture)
        self.write("fixtures/kinetic/manifest.json", packager.canonical_json({
            "schema": "wledimuudp.synthetic-sensor-fixtures.v1",
            "synthetic_only": True,
            "fixtures": [{"file": "test_only.csv", "bytes": len(fixture),
                          "sha256": packager.digest(fixture)}],
        }))
        self.commit()
        for environment in packager.PROFILES.values():
            self.write_artifact(environment, "firmware.bin", dummy_esp(), "firmware")
        self.write_native("linux")
        self.versions = patch.object(packager, "tool_versions", return_value={
            "python": "PACKAGING-TEST", "packaging_host": {"system": "test", "machine": "test"},
            "embedded_packages": {},
        })
        self.versions.start()
        self.addCleanup(self.versions.stop)

    def write(self, name, content):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content.encode() if isinstance(content, str) else content)
        return path

    def run_git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True,
                              capture_output=True).stdout.decode().strip()

    def commit(self):
        self.run_git("add", "--all")
        self.run_git("commit", "--quiet", "-m", "Temporary packaging test fixture")

    def write_native(self, platform):
        suffix = ".exe" if platform == "windows" else ""
        for name in packager.TOOLS:
            content = dummy_pe() if platform == "windows" else dummy_elf()
            self.write_artifact(name, "program" + suffix, content, platform)

    def write_artifact(self, environment, filename, content, target):
        self.write(f".pio/build/{environment}/{filename}", content)
        stamp = {
            "schema": packager.BUILD_SCHEMA, "environment": environment,
            "platform": "espressif32" if target == "firmware" else "native",
            "host_platform": "Windows" if target == "windows" else "Linux",
            "source": {"commit": self.run_git("rev-parse", "HEAD"),
                       "tree": self.run_git("rev-parse", "HEAD^{tree}"),
                       "tracked_clean": True, "local_configuration_headers_absent": True},
            "artifact": {"name": filename, "sha256": packager.digest(content), "bytes": len(content)},
            "compiler_version": "PACKAGING TEST ONLY: dummy bytes, not a compiler",
            "platformio_version": "PACKAGING TEST ONLY",
        }
        self.write(f".pio/build/{environment}/BUILD_PROVENANCE.json", packager.canonical_json(stamp))

    def edit_stamp(self, environment, update):
        path = f".pio/build/{environment}/BUILD_PROVENANCE.json"
        stamp = json.loads((self.root / path).read_text())
        update(stamp)
        self.write(path, packager.canonical_json(stamp))

    def assemble(self, target="linux", output=None, **options):
        destination = output or self.base / "bundle"
        manifest = packager.bundle(self.root, destination, target, **options)
        return destination, manifest

    def export(self):
        destination = self.base / "handoff"
        manifest = packager.export_firmware(self.root, destination)
        return destination, manifest

    def test_complete_linux_bundle_binds_source_and_exact_archive(self):
        destination, manifest = self.assemble(include_source=True)
        self.assertEqual(self.run_git("rev-parse", "HEAD"), manifest["source"]["commit"])
        self.assertEqual(self.run_git("rev-parse", "HEAD^{tree}"), manifest["source"]["tree"])
        self.assertTrue(manifest["source"]["clean_checkout"])
        self.assertTrue(manifest["synthetic_spectrum"])
        self.assertFalse(manifest["physical_observation"])
        self.assertFalse(manifest["automatic_flashing"])
        self.assertEqual(set(packager.PROFILES), set(manifest["firmware_profiles"]))
        for profile in packager.PROFILES:
            header = manifest["files"][f"firmware/{profile}/firmware.bin"]["binary"]
            self.assertEqual(2, header["flash_size_code"])
            self.assertEqual(4 * 1024 * 1024, header["flash_size_bytes"])
        self.assertEqual(set(packager.TOOLS), set(manifest["native_tools"]))
        self.assertIn("docs/evidence/PACKAGING_TEST_ONLY.json", manifest["files"])
        self.assertIn("START_KINETIC_LAB.sh", manifest["files"])
        self.assertEqual(manifest, packager.verify_directory(destination))
        archive = next(destination.glob("source/*.zip"))
        with zipfile.ZipFile(archive) as source:
            tracked = self.run_git("ls-files").splitlines()
            self.assertEqual(set(tracked), set(source.namelist()))
            self.assertEqual(b"0.0.0\n", source.read("VERSION"))
            self.assertFalse(any(".pio/" in name or name.endswith(".local.hpp")
                                 for name in source.namelist()))
        self.assertEqual("0755", manifest["files"]["tools/kinetic_probe"]["mode"])

    def test_windows_bundle_uses_verified_same_source_linux_firmware(self):
        handoff, firmware_manifest = self.export()
        self.write_native("windows")
        destination, manifest = self.assemble("windows", firmware_dir=handoff)
        self.assertEqual(firmware_manifest["source"], manifest["firmware_source"])
        self.assertEqual(firmware_manifest["profiles"], manifest["firmware_profiles"])
        for tool in packager.TOOLS:
            self.assertTrue((destination / "tools" / (tool + ".exe")).is_file())
            self.assertEqual(["kernel32.dll"], manifest["native_tools"][tool]["system_imports"])
        self.assertIn("START_KINETIC_LAB.bat", manifest["files"])
        self.assertEqual(manifest, packager.verify_directory(destination))

    def test_existing_output_is_preserved(self):
        destination = self.base / "existing"
        destination.mkdir()
        sentinel = destination / "keep.txt"
        sentinel.write_text("do not delete")
        with self.assertRaisesRegex(packager.PackagingError, "already exists"):
            self.assemble(output=destination)
        self.assertEqual("do not delete", sentinel.read_text())

    def test_missing_image_does_not_publish_partial_output(self):
        (self.root / ".pio/build/esp32s3_orientation/firmware.bin").unlink()
        with self.assertRaisesRegex(packager.PackagingError, "missing"):
            self.assemble()
        self.assertFalse((self.base / "bundle").exists())
        self.assertEqual([], list(self.base.glob("bundle.stage-*")))

    def test_dirty_tracked_source_is_rejected(self):
        self.write("VERSION", "9.9.9\n")
        with self.assertRaisesRegex(packager.PackagingError, "dirty"):
            self.assemble()

    def test_untracked_source_is_rejected(self):
        self.write("untracked_source.txt", "uncommitted input")
        with self.assertRaisesRegex(packager.PackagingError, "untracked"):
            self.assemble()

    def test_ignored_generated_files_are_allowed_and_excluded(self):
        self.write(".pio/build/cache/private.tmp", "not packaged")
        self.write("dist/old-result.txt", "not packaged")
        self.write("__pycache__/ignored.pyc", "not packaged")
        destination, manifest = self.assemble(output=self.root / "dist/new-bundle")
        self.assertTrue(destination.is_dir())
        self.assertFalse(any(packager.forbidden_path(name) for name in manifest["files"]))

    def test_unignored_output_inside_source_is_rejected(self):
        with self.assertRaisesRegex(packager.PackagingError, "must be ignored"):
            self.assemble(output=self.root / "new-bundle")
        self.assertFalse((self.root / "new-bundle").exists())

    def test_ignored_local_configuration_is_rejected_without_copying(self):
        self.write("config/wifi.local.hpp", "private test sentinel")
        with self.assertRaisesRegex(packager.PackagingError, "local configuration"):
            self.assemble()
        self.assertFalse((self.base / "bundle").exists())

    def test_tracked_secret_filename_is_rejected(self):
        self.write("config/credentials.json", '{"test_only":true}')
        self.commit()
        with self.assertRaisesRegex(packager.PackagingError, "credential/cache"):
            self.assemble()

    def test_non_placeholder_public_wifi_is_rejected(self):
        self.write("config/wifi.example.hpp",
                   'inline constexpr char kWifiSsid[] = "TEST_ONLY_PUBLIC_NAME";\n'
                   'inline constexpr char kWifiPassword[] = "CHANGE_ME";\n')
        self.commit()
        with self.assertRaisesRegex(packager.PackagingError, "CHANGE_ME"):
            self.assemble()

    def test_firmware_handoff_tamper_is_rejected(self):
        handoff, _ = self.export()
        (handoff / "firmware/ambient/firmware.bin").write_bytes(dummy_esp() + b"tamper")
        with self.assertRaisesRegex(packager.PackagingError, "checksum/size"):
            self.assemble(firmware_dir=handoff)

    def test_firmware_handoff_from_different_commit_is_rejected(self):
        handoff, _ = self.export()
        self.write("README.md", "Next source snapshot\n")
        self.commit()
        with self.assertRaisesRegex(packager.PackagingError, "commit/tree"):
            self.assemble(firmware_dir=handoff)

    def test_firmware_handoff_tree_mismatch_is_rejected(self):
        handoff, manifest = self.export()
        manifest["source"]["tree"] = "0" * 40
        packager.finish(handoff, manifest)
        with self.assertRaisesRegex(packager.PackagingError, "commit/tree"):
            self.assemble(firmware_dir=handoff)

    def test_firmware_handoff_missing_profile_is_rejected(self):
        handoff, manifest = self.export()
        del manifest["profiles"]["orientation"]
        packager.finish(handoff, manifest)
        with self.assertRaisesRegex(packager.PackagingError, "all five"):
            self.assemble(firmware_dir=handoff)

    def test_firmware_handoff_extra_payload_is_rejected(self):
        handoff, manifest = self.export()
        packager.put(handoff, "extra.txt", b"PACKAGING TEST ONLY",
                     manifest["files"], "unexpected")
        packager.finish(handoff, manifest)
        with self.assertRaisesRegex(packager.PackagingError, "unexpected payloads"):
            self.assemble(firmware_dir=handoff)

    def test_wrong_platform_native_tool_is_rejected(self):
        self.write_artifact("kinetic_probe", "program", dummy_pe(), "linux")
        with self.assertRaisesRegex(packager.PackagingError, "ELF"):
            self.assemble()

    def test_mixed_native_architectures_are_rejected(self):
        self.write_artifact("kinetic_probe", "program", dummy_elf(machine=183), "linux")
        with self.assertRaisesRegex(packager.PackagingError, "one target architecture"):
            self.assemble()

    def test_windows_non_system_runtime_dependency_is_rejected(self):
        self.write_native("windows")
        self.write_artifact("kinetic_probe", "program.exe", dummy_pe("libstdc++-6.dll"), "windows")
        with self.assertRaisesRegex(packager.PackagingError, "non-system Windows DLL"):
            self.assemble("windows")

    def test_truncated_windows_import_table_is_rejected(self):
        data = bytearray(dummy_pe())
        struct.pack_into("<I", data, 0x80 + 24 + 112 + 8, 0x7FFFFFFF)
        with self.assertRaisesRegex(packager.PackagingError, "unavailable bytes"):
            packager.native_info(bytes(data), "windows")

    def test_wrong_esp_target_is_rejected(self):
        self.write_artifact("esp32s3", "firmware.bin", dummy_esp(chip=0), "firmware")
        with self.assertRaisesRegex(packager.PackagingError, "ESP32-S3"):
            self.assemble()

    def test_wrong_esp_flash_capacity_is_rejected(self):
        self.write_artifact("esp32s3", "firmware.bin", dummy_esp(flash_size_code=3), "firmware")
        with self.assertRaisesRegex(packager.PackagingError, "flash-size header must be 4MB"):
            self.assemble()

    def test_firmware_input_symlink_is_rejected(self):
        target = self.root / ".pio/build/esp32s3/firmware.bin"
        other = self.root / ".pio/build/esp32s3/dummy-test-only.bin"
        target.rename(other)
        try:
            target.symlink_to(other)
        except OSError:
            self.skipTest("creating symlinks is unavailable for this Windows account")
        with self.assertRaisesRegex(packager.PackagingError, "symlink"):
            self.assemble()

    def test_fixture_hash_mismatch_is_rejected(self):
        self.write("fixtures/kinetic/test_only.csv", "changed test fixture\n")
        self.commit()
        with self.assertRaisesRegex(packager.PackagingError, "fixture checksum/size"):
            self.assemble()

    def test_unlisted_fixture_is_rejected(self):
        self.write("fixtures/kinetic/unlisted.csv", "PACKAGING TEST ONLY\n")
        self.commit()
        with self.assertRaisesRegex(packager.PackagingError, "every packaged CSV"):
            self.assemble()

    def test_verifier_detects_modified_payload(self):
        destination, _ = self.assemble()
        (destination / "tools/kinetic_probe").write_bytes(b"altered test fixture")
        with self.assertRaisesRegex(packager.PackagingError, "checksum/size"):
            packager.verify_directory(destination)

    def test_verifier_rejects_unlisted_payload(self):
        destination, _ = self.assemble()
        (destination / "unexpected.txt").write_text("not in manifest")
        with self.assertRaisesRegex(packager.PackagingError, "unlisted"):
            packager.verify_directory(destination)

    def test_verifier_rejects_checksum_file_tampering(self):
        destination, _ = self.assemble()
        (destination / "SHA256SUMS").write_text("incorrect checksums\n")
        with self.assertRaisesRegex(packager.PackagingError, "SHA256SUMS"):
            packager.verify_directory(destination)

    def test_verifier_rejects_manifest_traversal_without_reading_outside(self):
        destination, manifest = self.assemble()
        manifest["files"]["../outside.bin"] = {"sha256": "0" * 64, "bytes": 0}
        packager.finish(destination, manifest)
        with self.assertRaisesRegex(packager.PackagingError, "traversing"):
            packager.verify_directory(destination)

    def test_path_rules_reject_checksum_line_injection(self):
        for name in ("../out", "/out", "a//b", "a/./b", r"a\b", "C:payload", "a\nb"):
            with self.subTest(name=name):
                with self.assertRaises(packager.PackagingError):
                    packager.safe_relative(name)

    def test_missing_firmware_build_stamp_is_rejected(self):
        (self.root / ".pio/build/esp32s3/BUILD_PROVENANCE.json").unlink()
        with self.assertRaisesRegex(packager.PackagingError, "BUILD_PROVENANCE"):
            self.assemble()

    def test_missing_native_build_stamp_is_rejected(self):
        (self.root / ".pio/build/kinetic_probe/BUILD_PROVENANCE.json").unlink()
        with self.assertRaisesRegex(packager.PackagingError, "BUILD_PROVENANCE"):
            self.assemble()

    def test_binary_replaced_after_build_stamp_is_rejected(self):
        self.write(".pio/build/esp32s3/firmware.bin", dummy_esp() + b"changed")
        with self.assertRaisesRegex(packager.PackagingError, "build provenance artifact"):
            self.assemble()

    def test_stale_native_source_stamp_is_rejected(self):
        self.edit_stamp("kinetic_probe", lambda stamp: stamp["source"].update(commit="0" * 40))
        with self.assertRaisesRegex(packager.PackagingError, "commit/tree is stale"):
            self.assemble()

    def test_private_build_cannot_be_relabelled_by_removing_local_header(self):
        self.edit_stamp("esp32s3", lambda stamp: stamp["source"].update(
            local_configuration_headers_absent=False))
        self.assertFalse((self.root / "config/wifi.local.hpp").exists())
        with self.assertRaisesRegex(packager.PackagingError, "private configuration"):
            self.assemble()

    def test_dirty_build_stamp_is_rejected_even_when_current_source_is_clean(self):
        self.edit_stamp("esp32s3", lambda stamp: stamp["source"].update(tracked_clean=False))
        with self.assertRaisesRegex(packager.PackagingError, "dirty or private"):
            self.assemble()

    def test_wrong_build_environment_stamp_is_rejected(self):
        self.edit_stamp("esp32s3", lambda stamp: stamp.update(environment="esp32s3_ambient"))
        with self.assertRaisesRegex(packager.PackagingError, "environment/platform"):
            self.assemble()

    def test_wrong_native_host_stamp_is_rejected(self):
        self.edit_stamp("kinetic_probe", lambda stamp: stamp.update(host_platform="Windows"))
        with self.assertRaisesRegex(packager.PackagingError, "host platform"):
            self.assemble()

    def test_handoff_rechecks_embedded_build_provenance(self):
        handoff, manifest = self.export()
        manifest["profiles"]["ambient"]["build_provenance"]["source"]["tracked_clean"] = False
        packager.finish(handoff, manifest)
        with self.assertRaisesRegex(packager.PackagingError, "dirty or private"):
            self.assemble(firmware_dir=handoff)

    def test_standalone_bundle_verifier_needs_no_git_checkout(self):
        destination, _ = self.assemble()
        result = subprocess.run(
            [os.sys.executable, str(destination / "scripts/make_kinetic_bundle.py"),
             "verify", "--input", str(destination)], cwd=self.base,
            check=True, capture_output=True, text=True,
        )
        self.assertEqual("pass", json.loads(result.stdout)["status"])


if __name__ == "__main__":
    unittest.main()

