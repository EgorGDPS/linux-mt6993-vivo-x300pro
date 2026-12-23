#!/usr/bin/env python3
"""Pack the gzipped uniLoader payload into an Android boot image (header v4).

usage: pack_boot.py uniLoader.gz boot.img

The image has the size of the PD2502 boot partition. boot/vbmeta.bin is the verification
block of the images that are known to start; its hash is out of date, which the bootloader
of an unlocked phone accepts. There is no Android ramdisk: the kernel carries its own
init files.
"""
import struct
import sys
from pathlib import Path

SIZE = 0x6000000
PAGE = 4096
CMDLINE = b"androidboot.selinux=permissive enforcing=0"

VBMETA = (Path(__file__).resolve().parent.parent / "boot/vbmeta.bin").read_bytes()

if len(sys.argv) != 3:
    sys.exit(__doc__)
with open(sys.argv[1], "rb") as f:
    kernel = f.read()
if kernel[:2] != b"\x1f\x8b":
    sys.exit(f"{sys.argv[1]} is not gzip")

header = struct.pack("<8sIIII4II1536sI", b"ANDROID!", len(kernel), 0, 0, 1584,
                     0, 0, 0, 0, 4, CMDLINE, 0)
assert len(header) == 1584
end = PAGE + -(-len(kernel) // PAGE) * PAGE
if end + len(VBMETA) > SIZE - PAGE:
    sys.exit("the kernel doesn't fit in the boot partition")

image = bytearray(SIZE)
image[:len(header)] = header
image[PAGE:PAGE + len(kernel)] = kernel
image[end:end + len(VBMETA)] = VBMETA
image[-64:] = struct.pack(">4sIIQQQ28x", b"AVBf", 1, 0, end, end, len(VBMETA))
with open(sys.argv[2], "wb") as f:
    f.write(image)
print(f"{sys.argv[2]}: kernel {len(kernel)} bytes")
