#!/usr/bin/env python3
"""Print the byte offset of a logical partition inside a raw Android super image.

usage: super-offset.py super.bin vendor_a
Read-only. Works on raw images; convert a sparse one with simg2img first.
"""
import struct
import sys

GEOMETRY, METADATA = 4096, 12288

if len(sys.argv) != 3:
    sys.exit(__doc__)
with open(sys.argv[1], "rb") as f:
    f.seek(GEOMETRY)
    if f.read(4) != b"gDla":
        sys.exit("not a raw super image (sparse? run simg2img first)")
    f.seek(METADATA)
    head = f.read(256)
    magic, _, _, size = struct.unpack_from("<IHHI", head)
    if magic != 0x414C5030:
        sys.exit("no partition metadata found")
    f.seek(METADATA + size)
    tables = f.read(struct.unpack_from("<I", head, 44)[0])

parts, extents = (struct.unpack_from("<III", head, 80 + 12 * i) for i in range(2))
names = []
for i in range(parts[1]):
    at = parts[0] + i * parts[2]
    name = tables[at:at + 36].rstrip(b"\0").decode()
    _, first, count, _ = struct.unpack_from("<IIII", tables, at + 36)
    if count:
        names.append(name)
    if name != sys.argv[2] or not count:
        continue
    if count != 1:
        sys.exit(f"{name} is split into {count} pieces, use lpunpack")
    _, kind, sector, _ = struct.unpack_from("<QIQI", tables, extents[0] + first * extents[2])
    if kind:
        sys.exit(f"{name} has no data")
    print(sector * 512)
    sys.exit()
sys.exit(f"no {sys.argv[2]} here; found: {' '.join(names)}")
