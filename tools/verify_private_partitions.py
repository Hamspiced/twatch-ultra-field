# SPDX-License-Identifier: GPL-3.0-only
"""Validate the exact 16-MiB private layout and its emitted ESP partition binary."""
import argparse
import csv
from dataclasses import dataclass
import hashlib
from pathlib import Path
import struct

FLASH_SIZE = 0x1000000
UNALLOCATED_START = 0xFF0000
ENTRY = struct.Struct("<HBBII16sI")
ENTRY_MAGIC = 0x50AA
MD5_MAGIC = b"\xeb\xeb" + b"\xff" * 14

@dataclass(frozen=True)
class Partition:
    name: str
    type: int
    subtype: int
    offset: int
    size: int
    flags: int = 0

EXPECTED = (
    Partition("nvs", 1, 2, 0x9000, 0x5000),
    Partition("otadata", 1, 0, 0xE000, 0x2000),
    Partition("app0", 0, 0x10, 0x10000, 0x300000),
    Partition("app1", 0, 0x11, 0x310000, 0x300000),
    Partition("ffat", 1, 0x81, 0x610000, 0x9E0000),
)

def bounded_read(path, maximum=4096):
    with Path(path).open("rb") as stream:
        data = stream.read(maximum + 1)
    if len(data) > maximum:
        raise ValueError("Partition input exceeds its fixed bound")
    return data

def number(text, mapping=None):
    value = text.strip()
    if mapping and value in mapping:
        return mapping[value]
    return int(value, 0)

def read_csv(path):
    rows = []
    for fields in csv.reader(bounded_read(path).decode("ascii").splitlines()):
        if not fields or not fields[0].strip() or fields[0].lstrip().startswith("#"):
            continue
        if len(fields) not in (5, 6):
            raise ValueError("Partition CSV row must have five or six fields")
        fields = [field.strip() for field in fields]
        name = fields[0]
        if not name or len(name) > 15 or "\0" in name:
            raise ValueError("Invalid partition label")
        flags = fields[5] if len(fields) == 6 else ""
        rows.append(Partition(name,
            number(fields[1], {"app": 0, "data": 1}),
            number(fields[2], {"ota": 0, "nvs": 2, "coredump": 3, "ota_0": 0x10, "ota_1": 0x11, "fat": 0x81}),
            number(fields[3]), number(fields[4]), 1 if flags == "encrypted" else number(flags) if flags else 0))
    return tuple(rows)

def validate_entries(entries):
    if any(p.type == 1 and p.subtype == 3 for p in entries):
        raise ValueError("Coredump data subtype 0x03 is forbidden")
    if tuple(entries) != EXPECTED:
        raise ValueError("Private profile must preserve the exact NVS/OTA/app/FAT layout and flags")
    end = 0x9000
    for partition in entries:
        if partition.offset != end or partition.size <= 0:
            raise ValueError("Unexpected gap/overlap in preserved partitions")
        end = partition.offset + partition.size
    if end != UNALLOCATED_START or FLASH_SIZE - end != 0x10000:
        raise ValueError("Final 64 KiB must remain unallocated")
    return tuple(entries)

def validate_csv(path):
    return validate_entries(read_csv(path))

def parse_binary(data):
    if len(data) not in (0xC00, 0x1000):
        raise ValueError("Expected a 3072- or 4096-byte ESP partition table")
    partitions = []
    found_md5 = False
    for offset in range(0, len(data), ENTRY.size):
        raw = data[offset:offset + ENTRY.size]
        if raw == b"\xff" * ENTRY.size:
            if not found_md5:
                raise ValueError("Missing partition MD5 record")
            if data[offset:] != b"\xff" * (len(data) - offset):
                raise ValueError("Hidden entries after end marker")
            return tuple(partitions)
        if raw[:2] == b"\xeb\xeb":
            if found_md5 or raw[:16] != MD5_MAGIC:
                raise ValueError("Malformed or duplicate partition MD5 record")
            digest = hashlib.md5(data[:offset], usedforsecurity=False).digest()
            if raw[16:] != digest:
                raise ValueError("Partition MD5 mismatch")
            found_md5 = True
            continue
        if found_md5:
            raise ValueError("Partition entry after MD5 record")
        magic, kind, subtype, address, size, name, flags = ENTRY.unpack(raw)
        if magic != ENTRY_MAGIC:
            raise ValueError("Invalid partition-entry magic")
        if kind == 1 and subtype == 3:
            raise ValueError("Coredump data subtype 0x03 is forbidden")
        if b"\0" not in name:
            raise ValueError("Unterminated partition label")
        label, _, tail = name.partition(b"\0")
        if any(tail):
            raise ValueError("Noncanonical partition label padding")
        partitions.append(Partition(label.decode("ascii"), kind, subtype, address, size, flags))
    raise ValueError("Missing partition-table padding/end marker")

def validate_binary(path_or_bytes):
    data = path_or_bytes if isinstance(path_or_bytes, bytes) else bounded_read(path_or_bytes)
    return validate_entries(parse_binary(data))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--csv", action="store_true")
    args = parser.parse_args()
    try:
        entries = validate_csv(args.path) if args.csv else validate_binary(args.path)
    except (ValueError, OSError, UnicodeError) as error:
        raise SystemExit(f"Partition table rejected: {error}")
    print(f"Private partition profile verified: {len(entries)} partitions, final 65536 bytes unallocated, no coredump subtype")

if __name__ == "__main__":
    main()
