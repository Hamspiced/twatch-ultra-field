# SPDX-License-Identifier: GPL-3.0-only
from pathlib import Path
import struct
import zlib
import sys

def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent / "images"
for path in root.glob("*.ppm"):
    data = path.read_bytes()
    magic, geometry, maximum, pixels = data.split(b"\n", 3)
    assert magic == b"P6" and geometry == b"410 502" and maximum == b"255"
    assert len(pixels) == 410 * 502 * 3
    rows = b"".join(b"\0" + pixels[y * 1230:(y + 1) * 1230] for y in range(502))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 410, 502, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b"")
    path.with_suffix(".png").write_bytes(png)
print("Converted rendered frames to PNG without changing pixel dimensions.")
