#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Convert verified pinned upstream assets into fixed-record SD indices."""
import argparse
import collections
import hashlib
import json
import pathlib
import re
import struct


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lock", type=pathlib.Path, required=True)
    parser.add_argument("--assets", type=pathlib.Path, required=True)
    parser.add_argument("--output", type=pathlib.Path, required=True)
    args = parser.parse_args()
    lock = json.loads(args.lock.read_text())
    inputs = {}
    for name in ("ble_vendor_data.json", "oui_manuf.txt"):
        raw = (args.assets / name).read_bytes()
        digest = hashlib.sha256(raw).hexdigest()
        if digest != lock["tree"]["app/src/main/assets/" + name]:
            raise ValueError("Pinned asset hash mismatch: " + name)
        inputs[name] = digest
    vendors = json.loads((args.assets / "ble_vendor_data.json").read_text())
    oui = collections.defaultdict(set)
    skipped = 0
    for line in (args.assets / "oui_manuf.txt").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        key, separator, maker = line.partition("\t")
        if not separator or not re.fullmatch(r"[0-9a-fA-F]{6}", key):
            skipped += 1
            continue
        oui[int(key, 16)].add(maker.strip())
    rows = {
        "oui": [(key, next(iter(names)) if len(names) == 1 else "", "", len(names) != 1)
                for key, names in oui.items()],
        "company": [(int(key), maker, vendors["makerCat"].get(f"{int(key):04X}", [""])[0], False)
                    for key, maker in vendors["full"].items()],
        "service": [(int(key, 16), vendors["serviceMaker"].get(key, ""),
                     vendors["serviceCat"].get(key, [""])[0], False)
                    for key in set(vendors["serviceMaker"]) | set(vendors["serviceCat"])]
    }
    args.output.mkdir(parents=True, exist_ok=True)
    manifest = {"schema": 1, "revision": lock["revision"], "inputs": inputs,
                "record_size": 192, "skipped_non_24bit_oui": skipped, "files": {},
                "maker_categories": vendors["makerCat"], "service_categories": vendors["serviceCat"]}
    for database, (name, records) in enumerate(rows.items(), 1):
        records.sort()
        data = bytearray(struct.pack("<4sBBHII", b"FDB1", database, 0, 192, len(records), 0))
        for key, maker, category, ambiguous in records:
            maker_raw, category_raw = maker.encode(), category.encode()
            flags = int(ambiguous) | (2 if len(maker_raw) > 128 or len(category_raw) > 56 else 0)
            # Cut only at UTF-8 boundaries.
            maker_raw = maker_raw[:128].decode("utf-8", errors="ignore").encode()
            category_raw = category_raw[:56].decode("utf-8", errors="ignore").encode()
            if any(c < 32 or c == 127 for c in maker_raw + category_raw):
                raise ValueError("Control character in dataset")
            data.extend(struct.pack("<IBBBB128s56s", key, flags, len(maker_raw),
                                    len(category_raw), 0, maker_raw, category_raw))
        filename = name + ".fdb"
        (args.output / filename).write_bytes(data)
        manifest["files"][filename] = {"count": len(records), "bytes": len(data),
                                       "sha256": hashlib.sha256(data).hexdigest(),
                                       "ambiguous": sum(row[3] for row in records)}
    (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest["files"], indent=2))


if __name__ == "__main__":
    main()
