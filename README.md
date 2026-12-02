# T-Watch Ultra Field

Experimental, watch-first native firmware for the **LILYGO T-Watch S3 Ultra**.
It combines a touchscreen watch interface, opt-in wardriving, GNSS diagnostics,
SD-backed observation workflows, and separate ESP32-S3 SDR and SX1262 LoRa views.

This is an independent adaptation of selected
[Wardrive Go](https://github.com/RocketGod-git/wardrive-go) behavior, not an
official LILYGO or Wardrive Go release and not an Android runtime.

**Status: v0.1.0-alpha.1 — source-only prerelease.** Full upstream parity,
production power management and OTA recovery acceptance are not complete.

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

Install Arduino CLI and **`esp32:esp32@3.3.10`** separately using the ESP32
Arduino package index. Fetch the dependencies above, then:

```sh
python3 tools/compile_board.py
python3 tools/compile_board.py --esp-sdr
```

LoRa survey is disabled by default until the fitted regional module/antenna is
confirmed. For a correctly fitted 915-MHz board, use `--lora-band 915`; use
`--lora-band 868` only for the matching hardware. Never choose a band just because
it was used during development.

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
