#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Inspect the compiled reservation table and fail-closed linker checks."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import struct

ROOT = Path(__file__).resolve().parent
TOOLS = Path.home() / "Library/Arduino15/packages/esp32/tools/esp-x32/2601/bin"

def require(condition, message):
    if not condition:
        raise ValueError(message)

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("export", type=Path)
    args = parser.parse_args()
    elf = args.export / "image/twatch_ultra.ino.elf"
    result = subprocess.check_output(
        [str(TOOLS / "xtensa-esp32s3-elf-nm"), "-n", "-S", "-C", str(elf)], text=True)
    symbols = {}
    for line in result.splitlines():
        fields = line.split()
        if len(fields) >= 3:
            try:
                symbols[fields[-1]] = int(fields[0], 16)
            except ValueError:
                pass
    start, end = symbols["soc_reserved_memory_region_start"], symbols["soc_reserved_memory_region_end"]
    entry = symbols["reserved_region_field_adc_dump"]
    require(start <= entry and entry + 8 <= end, "Capture reservation missing from the SDK table")
    dump = subprocess.check_output([
        str(TOOLS / "xtensa-esp32s3-elf-objdump"), "-s",
        f"--start-address={entry}", f"--stop-address={entry + 8}", str(elf),
    ], text=True)
    require("0000cd3f 0000ce3f" in dump, "Capture reservation has the wrong address range")
    require(symbols["_bss_end"] <= 0x3fcd0000 and symbols["_data_end"] <= 0x3fcd0000,
            "Capture bank overlaps application DRAM")
    require(symbols["_iram_end"] <= 0x403c0000, "Application IRAM exceeds its supported range")
    required = (
        "field_sdr_capture_bank_anchor",
        "phy_get_lock", "_lock_try_acquire", "stop_tx_tone", "rom_pbus_workmode",
        "rom_pbus_xpd_rx_on", "rom_pbus_xpd_tx_off", "rom_set_rxclk_en",
        "rom_rx_gain_force",
        "dsps_fft2r_fc32_ansi_", "dsps_bit_rev_fc32_ansi",
        "esp_timer_get_time",
    )
    for name in required:
        require(name in symbols, f"Missing required SDR symbol: {name}")
    raw_functions = [line for line in result.splitlines() if "acquire_raw()" in line]
    require(len(raw_functions) == 1, "Expected exactly one raw ADC capture function")
    raw_address = int(raw_functions[0].split()[0], 16)
    require(0x40370000 <= raw_address < 0x403c0000, "Raw capture function is not in IRAM")
    require(0x40370000 <= symbols["esp_timer_get_time"] < 0x403c0000,
            "Capture timer function is not in IRAM")
    binary = elf.read_bytes()
    header = struct.unpack_from("<HHIIIIIHHHHHH", binary, 16)
    section_offset, section_size, section_count = header[5], header[10], header[11]
    sections = [struct.unpack_from("<IIIIIIIIII", binary, section_offset + n * section_size)
                for n in range(section_count)]
    def memory(address, count):
        for section in sections:
            base, offset, size = section[3], section[4], section[5]
            if section[1] != 8 and base <= address and address + count <= base + size:
                return binary[offset + address - base:offset + address - base + count]
        raise AssertionError(f"ELF address not backed by a section: {address:#x}")
    reserved = [struct.unpack("<II", memory(address, 8)) for address in range(start, end, 8)]
    region_count = struct.unpack("<I", memory(symbols["soc_memory_region_count"], 4))[0]
    regions = [struct.unpack("<IIIIB3x", memory(symbols["soc_memory_regions"] + n * 20, 20))
               for n in range(region_count)]
    def unreserved_bytes(region, exclusions):
        begin, size = region[0], region[1]
        intervals = [(begin, begin + size)]
        for low, high in exclusions:
            remaining = []
            for left, right in intervals:
                if high <= left or low >= right:
                    remaining.append((left, right))
                else:
                    if left < low: remaining.append((left, low))
                    if high < right: remaining.append((high, right))
            intervals = remaining
        return sum(right - left for left, right in intervals)
    internal = [r for r in regions if 0x3fc80000 <= r[0] < 0x3fd00000 or 0x600fe000 <= r[0] < 0x60100000]
    without_capture = [r for r in reserved if r != (0x3fcd0000, 0x3fce0000)]
    potential_with = sum(unreserved_bytes(r, reserved) for r in internal)
    potential_without = sum(unreserved_bytes(r, without_capture) for r in internal)
    require(potential_without - potential_with == 65536,
            "Capture reservation does not exclude exactly 65536 heap bytes")
    proof = args.export.parent / "linker-check"
    proof.mkdir(exist_ok=True)
    (proof / "empty.c").write_text("void field_sdr_capture_bank_anchor(void) {}\n")
    subprocess.run([str(TOOLS / "xtensa-esp32s3-elf-gcc"), "-c", str(proof / "empty.c"),
                    "-o", str(proof / "empty.o")], check=True)
    base = [str(TOOLS / "xtensa-esp32s3-elf-ld"), "-T", str(args.export / "FieldBindings/src/adapters/arduino/s3_capture_guard.ld"),
            "--defsym=_iram_end=0x4038b700", "--defsym=_data_end=0x3fca2ae2",
            str(proof / "empty.o")]
    good = subprocess.run(base + ["--defsym=_bss_end=0x3fcb7eb0", "-o", str(proof / "valid.elf")],
                          text=True, capture_output=True)
    bad = subprocess.run(base + ["--defsym=_bss_end=0x3fcd0004", "-o", str(proof / "invalid.elf")],
                         text=True, capture_output=True)
    require(good.returncode == 0, f"Valid linker layout was rejected: {good.stderr}")
    require(bad.returncode != 0 and "SDR capture bank overlaps DRAM BSS" in bad.stderr,
            f"Invalid overlapping linker layout was not rejected correctly: {bad.stderr}")
    output = {
        "elf": str(elf), "sha256": hashlib.sha256(elf.read_bytes()).hexdigest(),
        "reservation_table_range": [hex(start), hex(end)], "reservation_entry": hex(entry),
        "capture_bank": ["0x3fcd0000", "0x3fce0000"],
        "bss_end": hex(symbols["_bss_end"]), "data_end": hex(symbols["_data_end"]),
        "iram_end": hex(symbols["_iram_end"]), "resolved": {n: hex(symbols[n]) for n in required},
        "raw_capture_iram_address": hex(raw_address),
        "negative_linker_overlap_test": "rejected_as_required",
        "heap_table_model": {
            "before_runtime_allocations_with_capture_bytes": potential_with,
            "before_runtime_allocations_without_capture_bytes": potential_without,
            "exact_capture_reservation_cost_bytes": potential_without - potential_with,
            "includes_startup_stack_recycling": True,
            "dynamic_tasks_wifi_ble_fat_allocations_not_subtracted": True,
            "regions": [{"start": hex(r[0]), "bytes": r[1], "startup_stack": bool(r[4]),
                         "unreserved_bytes": unreserved_bytes(r, reserved)} for r in internal],
        },
        "hardware_executed": False,
    }
    (args.export / "sdr-resource-proof.json").write_text(json.dumps(output, indent=2) + "\n")
    print(json.dumps(output, indent=2))

if __name__ == "__main__":
    main()
