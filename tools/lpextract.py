#!/usr/bin/env python3
"""Extract logical partitions from a raw Android dynamic-partition image (super.img).

No dependencies beyond the Python 3 standard library. Implements the on-disk
format from AOSP system/core/fs_mgr/liblp/include/liblp/metadata_format.h.

Usage:
  lpextract.py super.bin --list
  lpextract.py super.bin -o out/ vendor_a system_ext_a
  lpextract.py super.bin -o out/ --all

Sparse images (magic 0xED26FF3A) must be converted first with `simg2img`.
"""
import argparse
import hashlib
import os
import struct
import sys

SECTOR = 512
LP_PARTITION_RESERVED_BYTES = 4096
LP_METADATA_GEOMETRY_SIZE = 4096
GEOMETRY_MAGIC = 0x616C4467
HEADER_MAGIC = 0x414C5030
SPARSE_MAGIC = 0xED26FF3A
TARGET_LINEAR = 0
TARGET_ZERO = 1


def read_at(f, off, n):
    f.seek(off)
    data = f.read(n)
    if len(data) != n:
        raise ValueError(f"short read at {off:#x}")
    return data


def parse_geometry(f):
    raw = read_at(f, LP_PARTITION_RESERVED_BYTES, LP_METADATA_GEOMETRY_SIZE)
    magic, struct_size = struct.unpack_from("<II", raw, 0)
    if magic != GEOMETRY_MAGIC:
        raise ValueError(f"no LP geometry magic (got {magic:#x}) - not a super image?")
    checksum = raw[8:40]
    body = bytearray(raw[:struct_size])
    body[8:40] = b"\0" * 32
    if hashlib.sha256(body).digest() != checksum:
        print("warning: geometry checksum mismatch", file=sys.stderr)
    max_size, slot_count, block_size = struct.unpack_from("<III", raw, 40)
    return max_size, slot_count, block_size


def parse_metadata(f, slot=0):
    max_size, slot_count, block_size = parse_geometry(f)
    base = LP_PARTITION_RESERVED_BYTES + 2 * LP_METADATA_GEOMETRY_SIZE + slot * max_size
    hdr = read_at(f, base, 256)
    magic, major, minor, header_size = struct.unpack_from("<IHHI", hdr, 0)
    if magic != HEADER_MAGIC:
        raise ValueError(f"no LP metadata header magic at {base:#x} (got {magic:#x})")
    hdr = read_at(f, base, header_size)
    tables_size = struct.unpack_from("<I", hdr, 44)[0]
    tables_checksum = hdr[48:80]
    desc = [struct.unpack_from("<III", hdr, 80 + 12 * i) for i in range(4)]
    tables = read_at(f, base + header_size, tables_size)
    if hashlib.sha256(tables).digest() != tables_checksum:
        print("warning: metadata tables checksum mismatch", file=sys.stderr)

    def entries(i):
        off, num, size = desc[i]
        return [tables[off + n * size: off + (n + 1) * size] for n in range(num)]

    extents = []
    for e in entries(1):
        num_sectors, target_type, target_data, target_source = struct.unpack_from("<QIQI", e, 0)
        extents.append((num_sectors, target_type, target_data, target_source))
    groups = [g[:36].split(b"\0")[0].decode() for g in entries(2)]
    partitions = []
    for p in entries(0):
        name = p[:36].split(b"\0")[0].decode()
        attrs, first, count, group = struct.unpack_from("<IIII", p, 36)
        exts = extents[first:first + count]
        size = sum(e[0] for e in exts) * SECTOR
        partitions.append({"name": name, "attrs": attrs, "group": groups[group] if group < len(groups) else group,
                           "extents": exts, "size": size})
    return {"version": f"{major}.{minor}", "block_size": block_size, "slots": slot_count,
            "partitions": partitions}


def extract(f, part, out_path, chunk=8 << 20):
    with open(out_path, "wb") as out:
        for num_sectors, ttype, tdata, source in part["extents"]:
            if source != 0:
                raise ValueError(f"{part['name']}: extent on block device {source}, only super itself supported")
            remaining = num_sectors * SECTOR
            if ttype == TARGET_ZERO:
                out.seek(remaining, 1)
                continue
            f.seek(tdata * SECTOR)
            while remaining:
                buf = f.read(min(chunk, remaining))
                if not buf:
                    raise ValueError(f"{part['name']}: image ends inside an extent - truncated dump?")
                out.write(buf)
                remaining -= len(buf)
        out.truncate(part["size"])


def fs_type(path):
    with open(path, "rb") as f:
        head = f.read(2048)
    if len(head) >= 1028 and struct.unpack_from("<I", head, 1024)[0] == 0xE0F5E1E2:
        return "erofs"
    if len(head) >= 1082 and struct.unpack_from("<H", head, 1080)[0] == 0xEF53:
        return "ext4"
    return "unknown"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("names", nargs="*", help="partition names to extract, e.g. vendor_a")
    ap.add_argument("-o", "--outdir", default=".")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--slot", type=int, default=0, help="metadata slot (0 = current for most devices)")
    a = ap.parse_args()

    with open(a.image, "rb") as f:
        if struct.unpack("<I", f.read(4))[0] == SPARSE_MAGIC:
            sys.exit("sparse image: convert with `simg2img super.bin super.raw` first")
        md = parse_metadata(f, a.slot)
        if a.list or not (a.names or a.all):
            print(f"LP metadata v{md['version']}, {md['slots']} slot(s)")
            for p in md["partitions"]:
                print(f"  {p['name']:<24} {p['size'] / 2**20:10.1f} MiB  group={p['group']}  extents={len(p['extents'])}")
            return
        wanted = [p for p in md["partitions"] if a.all or p["name"] in a.names]
        missing = set(a.names) - {p["name"] for p in wanted}
        if missing:
            sys.exit(f"not found: {', '.join(sorted(missing))} (use --list)")
        os.makedirs(a.outdir, exist_ok=True)
        for p in wanted:
            if p["size"] == 0:
                print(f"skip {p['name']} (empty)")
                continue
            path = os.path.join(a.outdir, p["name"] + ".img")
            print(f"extract {p['name']} -> {path} ({p['size'] / 2**20:.1f} MiB)", flush=True)
            extract(f, p, path)
            print(f"  filesystem: {fs_type(path)}")


if __name__ == "__main__":
    main()
