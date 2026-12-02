# T-Watch Ultra Field

Experimental, watch-first native firmware for the **LILYGO T-Watch S3 Ultra**.
It combines a touchscreen watch interface, opt-in wardriving, GNSS diagnostics,
SD-backed observation workflows, and separate ESP32-S3 SDR and SX1262 LoRa views.

This is an independent adaptation of selected
[Wardrive Go](https://github.com/RocketGod-git/wardrive-go) behavior, not an
official LILYGO or Wardrive Go release and not an Android runtime.

**Status: v0.1.0-alpha.1 — source-only prerelease.** Full upstream parity,
production power management and OTA recovery acceptance are not complete.

## Quick navigation

- [Get the source](#get-the-source)
- [Host build and tests](#host-build-and-tests)
- [Board build](#board-build)
- [Flashing an already-compatible watch](#flashing-an-already-compatible-watch)
- [Configure home Wi-Fi and upload logs](#configure-home-wi-fi-and-upload-logs)
- [Test core functionality](#test-core-functionality)
- [Troubleshooting](#troubleshooting)
- [SD identification data](#sd-identification-data)

## License

The native project is **GPL-3.0-only**; see [LICENSE](LICENSE) and [NOTICE](NOTICE).
You may use, study, modify and redistribute it, including commercially, subject
to GPLv3's conditions. Upstream references retain their original attribution.

The repository does not make the complete vendor stack open source: board builds
use external ESP32 SDK components, including binary-only radio libraries, under
their own licenses. No vendor SDK or combined firmware binary is included in this
initial release. See [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES).

## Implemented

- Native watch home/launcher, alarms, countdown, stopwatch and manual time.
- Unified Wardrive dashboard with shared Back/Home controls, lazy screens,
  explicit readiness states and generation-scoped worker acknowledgements.
- Passive Wi-Fi/BLE acquisition and a Piglet-compatible iosESP BLE bridge.
- Live observations plus persistent SD queries, history, statistics, sessions,
  CSV import/export, privacy rules and an offline raster-map owner.
- Live receiver/satellite diagnostics and 24/48-hour routine GNSS time policy.
- Separate LoRa receive-only survey and experimental real ESP32-S3 ADC/IQ FFT
  capture, with guarded radio/memory ownership and stop/release handling.
- Masked provider/network settings, encrypted passphrase vault or explicit
  RAM-only credentials, and confirmed upload workflows.
- Twelve public display themes and compiled 100/125/150% text sizes.

Capabilities depend on the fitted hardware, build profile, SD media, current
privacy policy, credentials and trusted time. Missing capabilities are not
substituted with simulated results.

## Validation and limits

The unified UI milestone passed **86 AddressSanitizer/UndefinedBehaviorSanitizer
host suites** and both 915-MHz board builds. The ESP-SDR-enabled build used
3,011,361 of 3,145,728 application bytes; its capture-bank linker reservation and
negative overlap check passed. The disabled profile used 2,983,533 bytes.

On one physical watch, a five-minute filtered telemetry session recorded
**299 validated ESP-SDR frames**, zero capture/SDK errors and successful stop/
resource release. LoRa mode entry/exit was recorded; changing receiver displays
and the new dashboard/GNSS/Back/Home touch controls were confirmed by the operator.
These are development observations, not calibrated RF accuracy, over-the-air
packet reception, authenticated provider, broad hardware or long-duration power
acceptance. Private device logs and flash backups are intentionally not published.

Known gaps include private encrypted backups, whole-store sorting and additional
aggregates, zone labels/enabled state, logged satellite history/peaks, advanced
LoRa controls, external chipset drivers, full upstream settings/onboarding,
MCU sleep/wrist raise and production OTA/power acceptance. The detailed inventory
is in `config/feature_inventory.json`.

## Get the source

For a fresh checkout in a directory that does not already contain the project:

```sh
git clone --branch v0.1.0-alpha.1 https://github.com/Hamspiced/twatch-ultra-field.git
cd twatch-ultra-field
```

If you already have a checkout, run the remaining commands from its root.
The release is source-only: build your own board image rather than expecting
a downloadable ready-to-flash firmware file.

## Host build and tests

Requirements: CMake 3.20+, a C++17 compiler, Python 3, OpenSSL 3 development files
and Git. On Debian/Ubuntu, the relevant packages are `cmake`, `ninja-build`,
`g++`, `python3`, `git` and `libssl-dev`. On macOS, install equivalent tooling;
OpenSSL from Homebrew is supported by the CMake configuration.

Core-only build:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DTWATCH_ENABLE_SANITIZERS=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

For the full LVGL suite, fetch the pinned dependencies, then configure with LVGL:

```sh
python3 tools/fetch_dependencies.py
cmake -S . -B build-ui -DCMAKE_BUILD_TYPE=Debug \
  -DTWATCH_ENABLE_SANITIZERS=ON -DTWATCH_LVGL_DIR="$PWD/deps/lvgl"
cmake --build build-ui --parallel 4
ctest --test-dir build-ui --output-on-failure
```

`fetch_dependencies.py` clones exact revisions into ignored `deps/`; it does not
install global packages or upload firmware. The source-only CI workflow fetches
only the exact LVGL revision needed for host tests.

## Board build

Supported target: **LILYGO T-Watch S3 Ultra with ESP32-S3, PSRAM and 16-MiB
flash**. This is not a generic image for older T-Watch models or arbitrary
ESP32-S3 boards.

Install Arduino CLI first, then install the pinned ESP32 core:

```sh
arduino-cli core update-index \
  --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
arduino-cli core install esp32:esp32@3.3.10 \
  --additional-urls https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

Fetch the pinned source dependencies and choose a build:

```sh
python3 tools/fetch_dependencies.py

# Base profile: ESP-SDR disabled; LoRa band unconfirmed.
python3 tools/compile_board.py

# Experimental ESP-SDR profile; LoRa band still unconfirmed.
python3 tools/compile_board.py --esp-sdr
```

LoRa survey is disabled by default until the fitted regional module/antenna is
confirmed. For a correctly fitted 915-MHz board, use `--lora-band 915`; use
`--lora-band 868` only for the matching hardware. Never choose a band just because
it was used during development.

For the confirmed 915-MHz module and matching antenna:

```sh
python3 tools/compile_board.py --lora-band 915 --esp-sdr
```

The exporter uses C++17, PSRAM, pinned LVGL 9.4.0, the pinned LILYGO variant and
the private 16-MiB partition profile. It produces isolated build artifacts and a
source/artifact hash manifest under ignored `build-board/`. It never flashes,
erases the device or installs packages.

### Installation safety

This prerelease deliberately provides no one-click flasher or prebuilt board
image. Review the generated manifest, hardware and partition layout before
installing a locally built image.

- Back up the existing device and inspect its partition table and selected OTA
  slot before any write. Backups may contain credentials and private data.
- `config/partitions-private.csv` requires 16-MiB flash, two 3-MiB OTA slots and
  no coredump partition. The runtime disables credential entry if a coredump
  partition exists.
- An application-only update is appropriate only after the exact required
  layout and selected application slot are verified. It does not install or
  migrate a partition table. Stop for a data-preserving migration review if the
  layout differs.
- Do not perform a whole-chip erase, overwrite NVS/FAT, blindly flash a merged
  image, or copy another watch's data partitions.
- Charging is enabled for the supported protected cell at 4.2 V / 200 mA, with
  100-mA precharge, 25-mA termination, safety timers and retained NTC protection.
  Do not reuse these settings for an unverified battery or board.
- Critical-battery, alarm, privacy and radio-ownership guards must remain enabled.
  SDR uses ESP32-S3-specific ROM/register interfaces and is experimental.

## Flashing an already-compatible watch

**This is an app0 upgrade procedure, not a factory-install or partition-migration
procedure.** Continue only when the required private partition layout and app0
boot selection are verified. If the checks fail, stop; do not fix them by
erasing the watch or writing a different partition table.

### 1. Prepare the connection and tools

Use a USB data cable, retain USB power throughout programming, and close other
serial monitors. If automatic connection fails, use the board manufacturer's
documented download-mode procedure.

Create an isolated esptool environment under an ignored build directory:

```sh
python3 -m venv build-tools/venv
build-tools/venv/bin/python -m pip install esptool==5.3.0
build-tools/venv/bin/python -m serial.tools.list_ports

export ESPTOOL="$PWD/build-tools/venv/bin/esptool"
export PORT=/dev/ttyACM0
```

`PORT` above is a Linux example. Replace it with the port actually listed for
your watch; macOS typically uses a `/dev/cu.usbmodem...` device.

Confirm the chip, flash size and security state:

```sh
"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 115200 \
  --after no-reset flash-id
"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 115200 \
  --after no-reset get-security-info
```

This procedure assumes ESP32-S3, 16-MiB flash, and disabled flash encryption and
secure boot. Stop for a device-specific procedure if those assumptions differ.
The `no-reset` option deliberately leaves the device in the bootloader between
operations.

### 2. Select and verify the build

Use the successful build's exported directory, not a hand-selected older binary:

```sh
export EXPORT="$(python3 -c 'import json; print(json.load(open("build-board/latest.json"))["exported"])')"

python3 - <<'PY'
import hashlib
import json
import os
from pathlib import Path

export = Path(os.environ["EXPORT"])
manifest_path = export / "manifest.json"
expected = (export / "manifest.sha256").read_text().split()[0]
assert hashlib.sha256(manifest_path.read_bytes()).hexdigest() == expected
manifest = json.loads(manifest_path.read_text())
assert manifest["status"] == "compiled"
assert manifest["partition_table_verified"]
for relative, digest in manifest["artifacts"].items():
    assert hashlib.sha256((export / relative).read_bytes()).hexdigest() == digest, relative
assert (export / "image/twatch_ultra.ino.bin").stat().st_size <= 0x300000
print("Compiled image and artifact hashes verified.")
PY
```

The ESP-SDR build must also have passed the mandatory capture-bank/linker checks
performed by `compile_board.py`.

### 3. Back up and verify the existing device

Keep these files private: an existing application can contain private settings or
embedded credentials. The following reads boot/table, OTA metadata and the full
app0 slot in bounded chunks. It does not write device flash.

```sh
umask 077
mkdir -p build-flash
export BACKUP="$(mktemp -d "$PWD/build-flash/pre-update-XXXXXXXX")"

python3 - <<'PY'
import os
import subprocess
from pathlib import Path

os.umask(0o077)
backup = Path(os.environ["BACKUP"])
base = [os.environ["ESPTOOL"], "--chip", "esp32s3",
        "--port", os.environ["PORT"], "--baud", "115200", "--after", "no-reset"]
for name, start, length in (
    ("boot-and-partition", 0, 0x9000),
    ("otadata", 0xe000, 0x2000),
    ("app0", 0x10000, 0x300000),
):
    with (backup / (name + ".bin")).open("xb") as output:
        for offset in range(0, length, 0x40000):
            count = min(0x40000, length - offset)
            chunk = backup / f"{name}-{offset:06x}.bin"
            subprocess.run(base + ["read-flash", hex(start + offset), hex(count), str(chunk)],
                           check=True)
            data = chunk.read_bytes()
            assert len(data) == count
            output.write(data)
boot = (backup / "boot-and-partition.bin").read_bytes()
(backup / "partition-table.bin").write_bytes(boot[0x8000:0x9000])
print("Backup complete. Keep this directory private:", backup)
PY

python3 tools/verify_private_partitions.py "$BACKUP/partition-table.bin"
```

If a read fails, stop and resolve the connection problem. Do not use a partial
backup as a recovery image; create a fresh backup directory for another attempt.

Next verify both that the table matches the candidate and that OTA metadata
unambiguously selects app0:

```sh
python3 - <<'PY'
import os
import struct
import zlib
from pathlib import Path

backup = Path(os.environ["BACKUP"])
export = Path(os.environ["EXPORT"])
boot = (backup / "boot-and-partition.bin").read_bytes()
candidate = (export / "image/twatch_ultra.ino.partitions.bin").read_bytes()
assert boot[0x8000:0x8000 + len(candidate)] == candidate, "Partition table differs"
ota = (backup / "otadata.bin").read_bytes()
sequences = []
for offset in (0, 4096):
    sequence = struct.unpack_from("<I", ota, offset)[0]
    state, crc = struct.unpack_from("<II", ota, offset + 24)
    if sequence in (0, 0xffffffff):
        continue
    if crc != zlib.crc32(ota[offset:offset + 4], 0xffffffff):
        continue
    if state in (3, 4):
        continue
    assert state in (2, 0xffffffff), "New, pending or unknown OTA state: review required"
    assert sequence < 0xfffffff0, "OTA sequence rollover: review required"
    sequences.append(sequence)
assert sequences, "No validated OTA selection: review required"
assert max(sequences) - min(sequences) <= 1, "Ambiguous OTA history: review required"
assert (max(sequences) - 1) % 2 == 0, "App0 is not selected: do not use this example"
print("Matching private layout and app0 boot selection verified.")
PY
```

This intentionally conservative check refuses factory/default, pending-update,
rollover and ambiguous cases instead of guessing. It does not migrate them.

### 4. Write app0 and independently verify

**Run this block only after every preceding check succeeds.** Do not substitute
an application offset based solely on the device model.

```sh
"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 115200 \
  --after no-reset write-flash \
  0x10000 "$EXPORT/image/twatch_ultra.ino.bin"

"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 115200 \
  --after no-reset verify-flash \
  0x0 "$BACKUP/boot-and-partition.bin" \
  0xe000 "$BACKUP/otadata.bin" \
  0x10000 "$EXPORT/image/twatch_ultra.ino.bin"
```

Only the app0 slot is written. The separate verification checks the new
application plus unchanged boot/table and OTA bytes. NVS, app1 and FAT are not
written by these commands.

After verification succeeds, reboot:

```sh
"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 115200 \
  --after hard-reset run
```

If verification fails, retain the backups and diagnostics and stop. Do not
continue into normal-use testing or attempt a whole-chip erase.

## Configure home Wi-Fi and upload logs

**There is no standalone "Connect Wi-Fi" button or nearby-network picker in this
release.** Enter the SSID manually. Saving credentials configures the network;
the upload worker connects when you explicitly confirm an upload, then releases
the connection during cleanup. It is not an always-connected Wi-Fi mode.

### Configure the network

1. From the watch face, tap **Tools → Wardrive**.
2. Scroll down to **Tools and settings**.
3. Scroll to the bottom and tap **API keys / Wi-Fi / uploads**.
4. Tap the **Wi-Fi** tab at the top.
5. Tap **Edit / replace home Wi-Fi** and enter the SSID and password.
6. Close the keyboard and choose credential storage:
   - **RAM only** is useful for initial testing and is lost on restart.
   - **Encrypted vault** requires creating/unlocking the vault first.
7. Tap **Save / use credentials** and wait for the actual save/use result.

Use a compatible **2.4-GHz personal Wi-Fi network**. This UI does not implement
enterprise authentication or captive-portal login. SSID and password are masked;
do not share them in issues, chat or diagnostic uploads. A "configured" status
does not mean the watch is currently connected.

### Upload a completed run

1. Open the **API keys** tab and configure the chosen provider:
   **WiGLE**, **Wardrift** or **WDGWars**. WiGLE requires its API name and token,
   not your account password.
2. Ensure the watch has valid time for HTTPS and that credentials are usable
   rather than locked. Stop SDR before beginning an upload.
3. Open **Runs**. If logging is active, tap **Stop / seal active logging** and
   wait for the storage acknowledgement.
4. Select a completed run and wait for its archive/privacy eligibility check.
5. Select the destination provider(s), tap **Review upload destinations**, then
   **Confirm upload**.
6. Observe the final provider result. **Configured**, **queued**, **connecting**
   or **uploading** is not proof of acceptance. An ambiguous result means delivery
   is unknown; do not blindly retry and assume it cannot duplicate a submission.

Saving network/provider credentials never starts an upload. Authenticated live
provider acceptance is not part of the completed development acceptance tests;
begin with a small test run you intend to submit.

**Direct LAN transfer to a computer/NAS, a local download web server, and a
configurable local upload endpoint are not implemented.** The existing workflow
uses home Wi-Fi to reach the supported internet providers.

## Test core functionality

After a successful flash and boot, exercise the following on the actual watch.
Host tests and rendered fixtures are not substitutes for these physical checks.

| Test | Procedure | Expected result |
| --- | --- | --- |
| Boot and navigation | Open **Tools → Wardrive**, then use **Back/Home**. | New Wardrive dashboard appears; touch controls respond; simply opening a tool does not start acquisition. |
| Time and watch functions | Set/synchronize time, start a short countdown, and dismiss it. | Time is plausible, countdown completes, and watch alerts take priority over expensive acquisition. |
| GNSS | Open **Wardrive → Tools and settings → GNSS status** outdoors with a clear sky view. | Receiver status/measurements update; allow time to acquire a fix. Missing measurements remain unknown, not fabricated. |
| Acquisition and SD logging | With supported SD media and current privacy readiness, explicitly start scanning, inspect observations, then stop/seal logging. | Live data updates and a completed run becomes available; live-cache totals are not presented as lifetime totals. |
| ESP-SDR | Open **Tools → Spectrum → Start ESP-SDR**, run for 20 seconds, then **Stop** and allow cleanup to finish. | Changing capture display, no reboot/fault, and a clean stop. Capture telemetry, when monitored, must show real validated frames and release. |
| LoRa | Start LoRa separately for 15 seconds, then stop. | Separate LoRa data and normal stop; LoRa samples are not substituted for ESP-SDR data. |
| Wi-Fi and upload | Follow the network/provider procedure above with a small completed run. | Explicit provider acceptance or a meaningful error; merely saving credentials must not connect/upload automatically. |
| Persistence | Explicitly save public settings, reboot, and reopen them. | Saved settings restore; RAM-only credentials do not survive restart. |

Keep battery, charging, watchdog, privacy and radio-ownership guards enabled.
The critical-battery latch clears only after valid recovery to at least 15%;
unknown battery telemetry does not clear it. Do not force an SDR test through
a low-battery or owner-readiness block.

### Optional serial evidence

With no other process using the port, open a 115200-baud serial monitor:

```sh
build-tools/venv/bin/python -m serial.tools.miniterm "$PORT" 115200
```

Opening a USB serial session can restart the device. Establish the monitoring
session first, wait for boot, and only then perform the touchscreen tests.
Do not run multiple monitors simultaneously or publish complete raw logs.

Useful numeric markers include:

- `watch-ready app=1`: application startup.
- `charger-config code=0`: charging configuration completed successfully.
- `sdr-status phase=4` with increasing validated frame counts: ESP-SDR receiving.
- `sdr-status phase=0` after stopping: router idle.
- `memory-checkpoint id=16`: post-SDR-stop memory/resource-release checkpoint.

Reject a test run with a panic, watchdog, brownout, capture/SDK error or repeated
reset loop. Idle after stopping alone does not prove useful samples were
captured. The recorded development result was 299 validated ESP-SDR frames;
calibrated RF accuracy, over-the-air packet reception and long-duration
acceptance remain separate work.

## Troubleshooting

- **No USB port / cannot connect:** use a data-capable cable, verify the selected
  port, close competing monitors, and use the documented board download mode.
- **Old UI after programming:** check that the selected OTA slot and flashed
  application agree; do not overwrite OTA metadata merely to force boot selection.
- **Start controls disabled:** inspect the specific battery, alert, SD/privacy,
  radio-ownership or cleanup status. Do not bypass the guard.
- **ESP-SDR unavailable:** confirm the image was built with `--esp-sdr` and that
  the mandatory capture-bank/linker verification succeeded.
- **LoRa unavailable:** confirm the correct fitted module/antenna and matching
  `--lora-band` option. Leaving the band unconfirmed intentionally disables it.
- **Cannot find Wi-Fi settings:** scroll to the bottom of Wardrive's tools menu,
  open **API keys / Wi-Fi / uploads**, then select the top **Wi-Fi** tab.
- **Wi-Fi says configured but is not connected:** this is expected outside an
  explicitly confirmed upload or other owning service operation.
- **Upload disabled or failed:** check valid time, unlocked/configured network
  and provider credentials, stopped/sealed logging, completed-run selection and
  current archive/privacy eligibility. Enterprise/captive-portal Wi-Fi and
  direct LAN uploads are not supported.
- **Credential entry disabled:** verify the required private/no-coredump layout.
  Do not resolve this by disabling the runtime check.
- **Map has no basemap:** compatible offline tiles and attribution must be
  supplied separately; an empty tile cache is not an online-map connection issue.

## SD identification data

`sd-assets/identification/` contains fixed-record lookup indices generated from
the pinned upstream public vendor assets. Their preferred source inputs are
included under `source/`; no observations from a real watch are included.

Regenerate deterministically:

```sh
python3 tools/build_identification_index.py \
  --lock upstream/wardrive-go.lock.json \
  --assets sd-assets/identification/source \
  --output build-identification
```

Compare the resulting file hashes with `sd-assets/identification/manifest.json`.
Only copy the `.fdb` files and manifest to the watch's configured identification
directory. Offline map tiles are not supplied; obtain and attribute your own
compatible tiles in accordance with the provider's terms.

## Repository layout

- `firmware/twatch_ultra/`: hardware composition and sketch.
- `adapters/arduino/`: board, radio, charging, storage and worker adapters.
- `core/`: runtime, time, persistence, services and ownership logic.
- `apps/wardrive/`: portable observation and privacy model.
- `ui/`: framework, unified Wardrive host and native tools.
- `tests/`: host/LVGL tests and synthetic fixtures.
- `tools/`: pinned dependency, build, provenance and validation utilities.
- `upstream/reference/`: sparse, hash-pinned GPL reference files, not a complete
  Android checkout.

Contributions should include focused tests, preserve owner/generation and safety
contracts, and avoid adding credentials or real observation data. Use the
project's existing GPL-3.0-only licensing for native contributions. See
[SECURITY.md](SECURITY.md) before reporting sensitive issues.
