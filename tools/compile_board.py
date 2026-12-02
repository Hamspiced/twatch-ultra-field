#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Export and compile an isolated watch image; never install packages or upload."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
from verify_private_partitions import validate_csv, validate_binary

ROOT = Path(__file__).resolve().parents[1]
PINS = {
    "vendor": "9116bf41ca551d75a42d16cab391fe254f21ab2c",
    "third_party": "7279435d6ff92204596a93bfb60b4170ea6b738d",
    "lvgl": "c016f72d4c125098287be5e83c0f1abed4706ee5",
}
SOURCE_SUFFIXES = {".h", ".hpp", ".hh", ".hxx", ".c", ".cpp", ".cc", ".cxx", ".S", ".s", ".inc", ".tpp", ".ld"}

def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()

def tracked_dependency(path, expected):
    actual = subprocess.check_output(
        ["git", "-C", str(path), "rev-parse", "HEAD"], text=True).strip()
    if actual != expected:
        raise SystemExit(f"{path}: expected {expected}, found {actual}")
    names = subprocess.check_output(["git", "-C", str(path), "ls-files", "-z"]).split(b"\0")
    digest = hashlib.sha256()
    count = 0
    for raw in sorted(name for name in names if name):
        relative = raw.decode("utf-8")
        file = path / relative
        if not file.is_file():
            raise SystemExit(f"Missing tracked dependency file: {file}")
        digest.update(raw + b"\0" + sha256(file).encode("ascii") + b"\n")
        count += 1
    return {
        "path": str(path), "revision": actual, "tracked_file_count": count,
        "tracked_content_sha256": digest.hexdigest(),
        "tracked_worktree_changes": subprocess.check_output(
            ["git", "-C", str(path), "status", "--porcelain", "--untracked-files=no"], text=True),
    }

def copy_sources(source, destination, manifest, logical_root):
    if not source.is_dir():
        raise SystemExit(f"Required source directory not found: {source}")
    for path in sorted(source.rglob("*")):
        if not path.is_file() or path.suffix not in SOURCE_SUFFIXES:
            continue
        relative = path.relative_to(source)
        # Test/build trees are not firmware modules, even if accidentally nested.
        if any(part in {"tests", "test", "build", "__pycache__"} for part in relative.parts):
            continue
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        manifest[str(logical_root / relative)] = {
            "source_path": str(path), "sha256": sha256(target),
        }

def write_json(path, value):
    path.write_text(json.dumps(value, sort_keys=True, indent=2) + "\n")

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--parent", type=Path, default=ROOT, help="Project root (default: script's parent project)")
    parser.add_argument("--adapters", type=Path, help="Override project adapters/arduino source")
    parser.add_argument("--sketch", type=Path, help="Override project firmware/twatch_ultra sketch")
    parser.add_argument("--vendor", type=Path, help="Local pinned LilyGoLib checkout (default: project deps/LilyGoLib)")
    parser.add_argument("--third-party", type=Path, help="Local pinned dependency bundle (default: project deps/LilyGoLib-ThirdParty)")
    parser.add_argument("--lvgl", type=Path, help="Local pinned LVGL checkout (default: project deps/lvgl)")
    parser.add_argument("--build-root", type=Path, help="Derived outputs root (default: project build-board)")
    parser.add_argument("--cli", default="arduino-cli")
    parser.add_argument("--partitions", type=Path,
                        help="Exact preserved private 16-MiB layout with no coredump")
    parser.add_argument("--export-only", action="store_true", help="Export sources/config/manifest without compiling")
    parser.add_argument("--overlay", type=Path, help="Optional staged core/ui/adapters source overlay")
    parser.add_argument("--esp-sdr", action="store_true", help="Enable experimental real ADC/FFT backend and mandatory capture-bank guard")
    parser.add_argument("--lora-band", choices=("unconfirmed", "868", "915"), default="unconfirmed",
                        help="Confirm fitted SX1262 regional module/antenna; default disables survey")
    args = parser.parse_args()
    parent = args.parent.resolve()
    private_partitions = (args.partitions or parent / "config/partitions-private.csv").resolve()
    try:
        validate_csv(private_partitions)
    except (ValueError, OSError, UnicodeError) as error:
        raise SystemExit(f"Unsafe partition profile rejected: {error}")
    adapters = (args.adapters or parent / "adapters/arduino").resolve()
    sketch = (args.sketch or parent / "firmware/twatch_ultra").resolve()
    dependencies = {
        "vendor": (args.vendor or parent / "deps/LilyGoLib").resolve(),
        "third_party": (args.third_party or parent / "deps/LilyGoLib-ThirdParty").resolve(),
        "lvgl": (args.lvgl or parent / "deps/lvgl").resolve(),
    }
    dependency_manifest = {
        name: tracked_dependency(path, PINS[name]) for name, path in dependencies.items()
    }
    cores = json.loads(subprocess.check_output([args.cli, "core", "list", "--format", "json"], text=True))
    if not any(p["id"] == "esp32:esp32" and p.get("installed_version") == "3.3.10"
               for p in cores.get("platforms", [])):
        raise SystemExit("Existing esp32:esp32 3.3.10 is required; no installation is performed")
    config = parent / "config/lv_conf.h"
    if not config.is_file() or not sketch.is_dir():
        raise SystemExit("Project config/lv_conf.h and sketch directory must exist")
    build_root = (args.build_root or parent / "build-board").resolve()
    build_root.mkdir(parents=True, exist_ok=True)
    # Each invocation owns a NEW directory. Never recursively delete an existing tree.
    exported = Path(tempfile.mkdtemp(prefix="export-", dir=build_root))
    library = exported / "FieldBindings"
    sources = library / "src"
    sources.mkdir(parents=True)
    source_manifest = {}
    for relative in ("core", "ui", "apps/wardrive", "adapters"):
        copy_sources(parent / relative, sources / relative, source_manifest, Path(relative))
    if args.overlay:
        for relative in ("core", "ui", "adapters"):
            overlay = args.overlay.resolve() / relative
            if overlay.is_dir():
                copy_sources(overlay, sources / relative, source_manifest, Path(relative))
    if args.adapters:
        copy_sources(adapters, sources / "adapters/arduino", source_manifest, Path("adapters/arduino"))
    aliases = {}
    for root_name in ("core", "ui", "adapters"):
        root = sources / root_name
        for header in sorted(root.rglob("*")):
            if header.is_file() and header.suffix in {".h", ".hpp", ".hh", ".hxx"}:
                target = header.relative_to(sources)
                for alias in (Path(header.name), header.relative_to(root)):
                    aliases.setdefault(alias, set()).add(target)
    for header in (sources / "apps/wardrive/ui").glob("*"):
        if header.suffix in {".h", ".hpp"}:
            aliases.setdefault(Path(header.name), set()).add(header.relative_to(sources))
    ambiguous_aliases = {}
    for alias, targets in sorted(aliases.items()):
        if len(targets) != 1:
            ambiguous_aliases[str(alias)] = sorted(str(target) for target in targets)
            continue
        target = next(iter(targets))
        if alias == target:
            continue
        forwarder = sources / alias
        forwarder.parent.mkdir(parents=True, exist_ok=True)
        # Root-relative angle includes resolve through Arduino's library src path.
        forwarder.write_text(f"#include <{target.as_posix()}>\n")
    # Preserve canonical project paths; aliases are forwarders, never duplicate definitions.
    for header in (sources / "apps/wardrive/include/wardrive").glob("*"):
        if header.suffix in {".h", ".hpp"}:
            alias = sources / "wardrive" / header.name
            alias.parent.mkdir(exist_ok=True)
            alias.write_text(f'#include "../apps/wardrive/include/wardrive/{header.name}"\n')
    for header in (sources / "adapters/arduino").glob("*.hpp"):
        (sources / header.name).write_text(f'#include "adapters/arduino/{header.name}"\n')
    # Older module contracts use both prefixed paths and direct sibling headers.
    include_roots = {
        sources, sources / "core", sources / "ui", sources / "adapters",
        sources / "apps/wardrive/include", sources / "apps/wardrive/ui",
    }
    include_roots.update(path.parent for path in sources.rglob("*")
                         if path.is_file() and path.suffix in {".h", ".hpp", ".hh", ".hxx"})
    include_flags = " ".join(f'-I"{path}"' for path in sorted(include_roots))
    (library / "library.properties").write_text(
        "name=FieldBindings\nversion=0.1.0\nauthor=Contributors\nmaintainer=Contributors\n"
        "sentence=Watch board bindings\nparagraph=Watch board bindings\n"
        "category=Other\narchitectures=esp32\nlicense=GPL-3.0-only\n")
    # A private copied config is selected explicitly for EVERY C/C++ translation unit.
    config_dir = exported / "config"
    config_dir.mkdir()
    shutil.copyfile(config, config_dir / "parent_lv_conf.h")
    local_config = config_dir / "lv_conf.h"
    local_config.write_text(
        '#include "parent_lv_conf.h"\n'
        "#undef LV_FONT_MONTSERRAT_48\n#define LV_FONT_MONTSERRAT_48 1\n"
        "#undef LV_USE_CANVAS\n#define LV_USE_CANVAS 1\n"
        # The pinned helper defines allocator symbols itself; CLIB would duplicate them.
        "#undef LV_USE_STDLIB_MALLOC\n#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM\n")
    forced_config = config_dir / "force_lv_conf.h"
    forced_config.write_text("#define LV_CONF_PATH " + json.dumps(str(local_config)) + "\n")
    source_manifest["config/lv_conf.h"] = {"source_path": str(config), "sha256": sha256(config_dir / "parent_lv_conf.h")}
    # Snapshot sketch too, so parent UI work cannot mutate an in-progress compile.
    sketch_copy = exported / sketch.name
    shutil.copytree(sketch, sketch_copy)
    shutil.copyfile(private_partitions, sketch_copy / "partitions.csv")
    source_manifest["config/partitions-private.csv"] = {
        "source_path": str(private_partitions), "sha256": sha256(private_partitions),
    }
    for path in sorted(sketch_copy.rglob("*")):
        if path.is_file():
            source_manifest[f"sketch/{path.relative_to(sketch_copy)}"] = {
                "source_path": str(private_partitions if path == sketch_copy / "partitions.csv"
                                   else sketch / path.relative_to(sketch_copy)), "sha256": sha256(path),
            }
    command = [
        args.cli, "compile", "--fqbn",
        "esp32:esp32:esp32s3:PSRAM=enabled,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,USBMode=hwcdc,CDCOnBoot=cdc",
        "--library", str(library), "--library", str(dependencies["vendor"]),
        "--library", str(dependencies["lvgl"]), "--libraries", str(dependencies["third_party"]),
        "--build-property", f'build.variant.path={dependencies["vendor"]}/variants/lilygo_twatch_ultra',
        "--build-property",
        "build.extra_flags=-DESP32=ESP32 -DCORE_DEBUG_LEVEL=0 {build.loop_core} {build.event_core} "
        "{build.defines} {build.extra_flags.esp32s3} -DARDUINO_T_WATCH_S3_ULTRA "
        "-DARDUINO_LILYGO_LORA_SX1262 " +
        ("-DTWATCH_EXPERIMENTAL_ESP_SDR=1 " if args.esp_sdr else "") +
        (f"-DTWATCH_CONFIRMED_LORA_{args.lora_band} " if args.lora_band != "unconfirmed" else "") +
        f'-include "{forced_config}"',
        "--build-property",
        'compiler.cpp.flags=-MMD -c "@{compiler.sdk.path}/flags/cpp_flags" '
        "{compiler.warning_flags} {compiler.optimization_flags} {compiler.common_werror_flags} -std=gnu++17",
        "--build-path", str(exported / "image"), str(sketch_copy),
    ]
    if args.esp_sdr:
        guard = sources / "adapters/arduino/s3_capture_guard.ld"
        if not guard.is_file():
            raise SystemExit("ESP-SDR profile requires adapters/arduino/s3_capture_guard.ld")
        command.extend(["--build-property",
            f"compiler.c.elf.extra_flags=-Wl,--undefined=field_sdr_capture_bank_anchor -Wl,-T,{guard}"])
    manifest = {
        "schema_version": 1, "hash_algorithm": "SHA-256", "parent": str(parent),
        "core": "esp32:esp32@3.3.10", "dependencies": dependency_manifest,
        "sources": source_manifest, "command": command,
        "generated_config_sha256": sha256(local_config), "status": "exported",
        "forced_config_sha256": sha256(forced_config),
        "confirmed_lora_band": args.lora_band,
        "experimental_esp_sdr": args.esp_sdr,
        "partition_profile": "private-no-coredump",
        "partition_csv_sha256": sha256(private_partitions),
        "include_roots": [str(path) for path in sorted(include_roots)],
        "exporter_sha256": sha256(Path(__file__)),
        "ambiguous_header_aliases": ambiguous_aliases,
    }
    manifest_path = exported / "manifest.json"
    write_json(manifest_path, manifest)
    write_json(exported / "command.json", command)
    result = {"exported": str(exported), "manifest": str(manifest_path)}
    if not args.export_only:
        completed = subprocess.run(command, check=False)
        returncode = completed.returncode
        manifest["partition_table_verified"] = False
        if returncode == 0:
            try:
                tables = list((exported / "image").glob("*.partitions.bin"))
                if len(tables) != 1:
                    raise ValueError("Expected exactly one emitted partition binary")
                validate_binary(tables[0])
                manifest["partition_table_verified"] = True
            except (ValueError, OSError, UnicodeError) as error:
                manifest["partition_validation_error"] = str(error)
                returncode = 2
        if returncode == 0 and args.esp_sdr:
            proof = subprocess.run(
                ["python3", str(ROOT / "tools/verify_sdr_profile.py"), str(exported)], check=False)
            if proof.returncode:
                manifest["sdr_validation_error"] = "Mandatory capture-bank/PHY/linker proof failed"
                returncode = proof.returncode
        manifest["status"] = "compiled" if returncode == 0 else "compile_failed"
        manifest["artifacts"] = {
            str(path.relative_to(exported)): sha256(path)
            for path in sorted((exported / "image").glob("*"))
            if path.is_file() and path.suffix in {".elf", ".bin", ".map"}
        }
        write_json(manifest_path, manifest)
        result["compile_returncode"] = returncode
    result["manifest_sha256"] = sha256(manifest_path)
    (exported / "manifest.sha256").write_text(result["manifest_sha256"] + "  manifest.json\n")
    write_json(build_root / "latest.json", result)
    print(json.dumps(result, indent=2))
    if result.get("compile_returncode", 0):
        raise SystemExit(result["compile_returncode"])

if __name__ == "__main__":
    main()
