#!/usr/bin/env python3
"""Wrap one or more raw FDT (.dtb) files into an Android dt_table_header image (magic 0xd7b7ab1e).
Also ensures each FDT has at least 64 KiB of free space in totalsize so LK can inject mblock/atag nodes."""
import struct
import sys

DT_TABLE_MAGIC = 0xd7b7ab1e
HEADER_SIZE = 32
ENTRY_SIZE = 32
MIN_FREE_SPACE = 65536

def pad_fdt(data, min_free=MIN_FREE_SPACE):
    magic, totalsize, off_struct, off_str, off_rsv, ver, lcomp, cpuid, sz_str, sz_struct = struct.unpack(">10I", data[:40])
    if magic != 0xd00dfeed:
        return data
    used_end = max(off_struct + sz_struct, off_str + sz_str)
    free_space = totalsize - used_end
    if free_space >= min_free:
        return data
    add = (min_free - free_space + 15) & ~15
    new_totalsize = totalsize + add
    new_data = bytearray(data[:totalsize]) + bytearray(add)
    struct.pack_into(">I", new_data, 4, new_totalsize)
    return bytes(new_data)

def pack_dt_table(dtb_paths, out_path):
    entries_data = []
    for p in dtb_paths:
        with open(p, "rb") as f:
            entries_data.append(pad_fdt(f.read()))

    count = len(entries_data)
    offset = HEADER_SIZE + count * ENTRY_SIZE
    entry_headers = bytearray()
    payload = bytearray()

    for data in entries_data:
        dt_size = len(data)
        entry_headers += struct.pack(">8I", dt_size, offset, 0, 0, 0, 0, 0, 0)
        payload += data
        offset += dt_size

    total_size = HEADER_SIZE + len(entry_headers) + len(payload)
    header = struct.pack(">8I", DT_TABLE_MAGIC, total_size, HEADER_SIZE, ENTRY_SIZE, count, HEADER_SIZE, 4096, 0)

    with open(out_path, "wb") as out:
        out.write(header)
        out.write(entry_headers)
        out.write(payload)

    print(f"Packed {count} DTB(s) into {out_path} ({total_size} bytes)")

if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("Usage: pack_dt_table.py <out.img> <in1.dtb> [in2.dtb ...]")
        sys.exit(1)
    pack_dt_table(sys.argv[2:], sys.argv[1])
