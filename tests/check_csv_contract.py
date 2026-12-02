# SPDX-License-Identifier: GPL-3.0-only
"""Compare native CSV output to the unmodified upstream field contract."""
import csv
import io
from pathlib import Path
import re
import subprocess
import sys


def main():
    demo, reference = sys.argv[1:]
    kotlin = Path(reference).read_text()
    header_block = re.search(r'private const val HEADER_16\s*=\s*(.*?)\n\s*\n',
                             kotlin, re.DOTALL)
    if not header_block:
        raise ValueError("Upstream CSV schema moved; review the native adapter")
    expected = "".join(re.findall(r'"([^"]*)"', header_block.group(1))).split(",")
    output = subprocess.check_output([demo], text=True)
    start = output.index("WigleWifi-1.6,")
    end = output.index("Returned home;", start)
    records = list(csv.reader(io.StringIO(output[start:end])))
    if len(records) != 3 or records[1] != expected or len(records[2]) != len(expected):
        raise ValueError("Native CSV no longer matches the pinned upstream field contract")
    row = dict(zip(expected, records[2]))
    if row["SSID"] != "Synthetic demo" or row["Type"] != "WIFI":
        raise ValueError("Native CSV fields are misaligned")
    print("Native CSV matches pinned upstream schema; 14 fields verified.")


if __name__ == "__main__":
    main()
