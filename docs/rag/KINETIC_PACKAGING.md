# Source-bound kinetic bundles

The kinetic packager assembles Linux or Windows evaluator bundles from the
current committed source, three already-built native tools, and five already-built
ESP32-S3 application images for the reference Matrix board with 4 MB flash.
It does not compile, flash, send UDP, modify Git refs,
or overwrite an existing output directory. The legacy
[single-profile release packager](../../scripts/make_release_bundle.py) retains
its existing interface.

All generated spectra are synthetic control data. The browser lighting panel is
illustrative. Package integrity, host execution and firmware compilation do not
establish a physical lighting response; use the
[physical evaluation procedure](KINETIC_PHYSICAL_EVALUATION.md) to record that
separately.

## Inputs and source binding

Use a clean, credential-free checkout with the desired commit checked out. The
packager takes the actual Git HEAD and tree; it has no source-revision override.
Tracked changes and untracked source files cause a refusal. Ignored generated
outputs, such as .pio and dist, are allowed. Any config/*.local.hpp file causes a
refusal even when ignored, and tracked credential/cache files are rejected.

Build all of the following environments before packaging:

| Deliverable | PlatformIO environment | Artifact |
| --- | --- | --- |
| Protocol diagnostic tool | host_probe | program or program.exe |
| Legacy mapping replay | mapping_probe | program or program.exe |
| Kinetic pipeline replay | kinetic_probe | program or program.exe |
| Balanced boot profile | esp32s3 | firmware.bin |
| Ambient flow boot profile | esp32s3_ambient | firmware.bin |
| Handheld performance boot profile | esp32s3_performance | firmware.bin |
| Percussion boot profile | esp32s3_percussion | firmware.bin |
| Orientation boot profile | esp32s3_orientation | firmware.bin |

Each actual build must also produce BUILD_PROVENANCE.json beside its binary.
The PlatformIO build hook records the source commit and tree, clean-source and
local-configuration checks, environment, host/build platform, compiler and
PlatformIO versions, artifact filename, size and SHA256. The packager requires
every stamp to match the current source and the actual binary bytes. Missing
stamps, changed binaries, a previous source commit, dirty-build stamps or
private-configuration stamps cause a refusal.

Removing a private local header after a build does not make that firmware
eligible for a public bundle. Rebuild in the clean public checkout. Reusing a
stale binary beside a fresh source checkout also fails the provenance checks.
Do not hand-author or copy build stamps to relabel artifacts.

These checks prevent accidental source/credential mismatches. The stamps and
package checksums are local integrity records, not signed attestations against
a malicious producer. Build execution and test results remain separate CI
evidence. Binary header checks screen target formats; they do not prove that a
binary will execute correctly.

The firmware header must identify ESP32-S3 and 4 MB flash. This rejects the
inherited 8 MB DevKit default before a reference-board bundle can be published.
The check follows the pinned toolchain's image format: esptool v4.5.1 reads the
size/frequency field from common-header byte 3, and its ESP32-S3 target inherits
the ESP32 flash-size encoding in which 4 MB is 0x20. The high nibble must therefore
equal 2. Every firmware payload's manifest metadata records that code and
4,194,304 flash bytes. The firmware source uses the corresponding 4 MB partition
layout; actual board identity remains part of manual hardware qualification.
Primary references: [image-header reader](https://github.com/espressif/esptool/blob/v4.5.1/esptool/bin_image.py#L158-L169),
[flash-size encoding](https://github.com/espressif/esptool/blob/v4.5.1/esptool/targets/esp32.py#L66-L76),
[ESP32-S3 target inheritance](https://github.com/espressif/esptool/blob/v4.5.1/esptool/targets/esp32s3.py#L9-L18),
and [PlatformIO 6.7.0 tool selection](https://github.com/platformio/platform-espressif32/blob/v6.7.0/platform.json).

## Build and package on Linux

Use the pinned development requirements and PlatformIO environments from the
same source checkout. Python 3.12 is the supported evaluation baseline.

~~~sh
python -m pip install -r requirements-dev.txt
python -m platformio run -e host_probe -e mapping_probe -e kinetic_probe
python -m platformio run -e esp32s3 -e esp32s3_ambient \
  -e esp32s3_performance -e esp32s3_percussion -e esp32s3_orientation
python scripts/make_kinetic_bundle.py bundle \
  --platform linux --output dist/kinetic-linux --include-source
python scripts/make_kinetic_bundle.py verify --input dist/kinetic-linux
~~~

The output directory must not already exist. Select a new directory for each
assembly; the command never recursively removes a user-selected output. Assembly
uses a private temporary sibling and publishes the completed directory only
after its payload checks pass. On a failed assembly, only that invocation's
private staging directory is removed.

An output inside the source checkout must be ignored by Git, such as dist/....
An output outside the checkout is also accepted. The global --repo option can
select another clean checkout:

~~~sh
python scripts/make_kinetic_bundle.py --repo /path/to/checkout bundle \
  --platform linux --output /path/to/new-output --include-source
~~~

When compressing the final Linux directory for distribution, use a tar archive
that preserves executable modes. Windows bundles can use ZIP. Extract the
complete directory before launching the evaluator.

## Exact-source Linux-to-Windows firmware handoff

Export the five Linux-built firmware images after their successful build:

~~~sh
python scripts/make_kinetic_bundle.py export-firmware \
  --output dist/kinetic-firmware
python scripts/make_kinetic_bundle.py verify --input dist/kinetic-firmware
~~~

The handoff has exactly this public payload layout:

~~~text
MANIFEST.json
SHA256SUMS
firmware/balanced/firmware.bin
firmware/ambient/firmware.bin
firmware/performance/firmware.bin
firmware/percussion/firmware.bin
firmware/orientation/firmware.bin
~~~

Its manifest includes each profile's build provenance and binary hash. Upload
this directory as a CI artifact, then download it in the Windows job. The
Windows checkout must have exactly the same commit and tree. A branch name,
similar source tree or an earlier successful firmware build is not sufficient.

Build the three native tools on Windows from that exact checkout, then assemble:

~~~powershell
python -m pip install -r requirements-dev.txt
python -m platformio run -e host_probe -e mapping_probe -e kinetic_probe
python scripts/make_kinetic_bundle.py bundle --platform windows --firmware-dir downloaded-firmware --output dist/kinetic-windows --include-source
python scripts/make_kinetic_bundle.py verify --input dist/kinetic-windows
~~~

The --firmware-dir argument names the directory containing MANIFEST.json.
The importer verifies every file hash, exact source identity, all five expected
profiles, placeholder policy and each embedded build-provenance record. It
rejects additional handoff payloads.

Windows native tools must be PE executables built for one architecture using
the project's static MinGW runtime settings. The packager checks the PE import
table and rejects non-system DLL dependencies, including a dynamic MinGW C++
runtime. CI separately executes the tools with the MinGW directories removed
from PATH. Python remains an explicit prerequisite.

## Bundle contents and launchers

The final bundle includes:

- All five ESP32-S3 application images and firmware/BUILD_MANIFEST.json.
- The actual host_probe, mapping_probe and kinetic_probe executables for the
  selected host platform, with their build stamps embedded in MANIFEST.json.
- The Kinetic Lab HTML, JavaScript, stylesheet, Python backend and launchers.
- A root START_KINETIC_LAB.sh or START_KINETIC_LAB.bat launcher and START_HERE.md.
- The sensor recorder, mapping characterization tool and standalone verifier.
- All committed synthetic replay fixtures and their provenance manifest.
- Public configuration examples, VERSION, requirements and repository overview.
- All committed docs/, including the source-labelled numerical evidence and
  physical evaluation procedure.
- Optionally, an exact archive of every tracked regular source file at HEAD.

The optional source archive uses Git blob contents, so worktree newline
conversion does not alter its source snapshot. It includes tracked build/test
files and GitHub workflow definitions. It excludes Git history, ignored outputs,
local configuration, caches and untracked files. Its filename contains the full
source commit, and its SHA256 is in the outer manifest.

On Windows, install Python, extract the complete bundle, and run
START_KINETIC_LAB.bat. On Linux, run sh START_KINETIC_LAB.sh. The evaluator opens
a browser and binds to 127.0.0.1. It does not send lighting packets. Keep the
directory layout intact so the Python backend can find kinetic_probe.

Python 3.10 or later is required; 3.12 is the supported baseline. Simulation and
offline replay use the Python standard library. Optional serial recording
requires pyserial==3.5. Python and a browser are not included. Linux executables
also require the normal system C/C++ runtime compatible with their build host;
the manifest records the build-host and compiler versions.

## Credentials and manual hardware use

Public firmware images are built with the exact CHANGE_ME Wi-Fi placeholders
from config/wifi.example.hpp and no local configuration headers. They do not
connect to a real network. Their purpose in this bundle is to provide the
compiled public profile artifacts and a reproducible starting point.

A real sender requires the user to configure a local credential header in a
source checkout and rebuild the desired profile. Keep that header and the
resulting credential-bearing firmware private. Build/flash instructions are in
the hardware and physical evaluation documents.

The packaged firmware.bin files target the reference board's 4 MB flash and are
application images, not merged whole-flash
images. Use the documented manual PlatformIO workflow for the exact board and
profile. No packaging or evaluator command performs an upload. Physical
operation remains unobserved until recorded on named hardware, firmware and WLED
settings.

## Manifest and verification

MANIFEST.json identifies the bundle schema, source commit/tree, project version,
host platform, tool versions, native target information, firmware build
provenance and the size/SHA256 of every payload file. It labels the spectrum
synthetic and physical observation false. SHA256SUMS covers every payload plus
MANIFEST.json. Neither checksum file is a digital signature.

Verification is standalone and does not require Git or PlatformIO:

~~~sh
python scripts/make_kinetic_bundle.py verify --input .
~~~

The verifier rejects missing, changed, additional, symlinked, forbidden or
traversing payload paths and an inconsistent checksum list. It checks bytes;
it does not run code, connect to hardware or assert the truth of reported CI
results. Historical evidence in docs/ retains its own source labels rather than
being silently relabelled as results for the bundle commit.

## Focused packaging tests

Run the packaging contract suite independently of PlatformIO:

~~~sh
python -m unittest discover -s scripts/tests -p test_make_kinetic_bundle.py -v
~~~

Tests create isolated temporary Git repositories, clearly labelled dummy
ELF/PE/ESP parser fixtures, synthetic fixture data and dummy provenance records.
These bytes are never executed, committed as deliverables or shipped. They
exercise source and build-stamp binding, credential isolation, same-source
firmware handoff, native-target/runtime checks, fixture integrity, source
archive contents, payload verification and output preservation. Production
binary execution and firmware compilation belong to the separate qualification
jobs.

