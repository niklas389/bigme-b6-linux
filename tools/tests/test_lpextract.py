#!/usr/bin/env python3
"""Self-test for lpextract.py: builds a synthetic super image following the
AOSP liblp layout (geometry, primary metadata, tables) and checks extraction.
This verifies the code against our reading of metadata_format.h, not against
a real device image."""
import hashlib
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "lpextract.py")
SECTOR = 512
MAX_MD = 65536


def build(path, parts):
    """parts: list of (name, [(nsectors, physical_sector or None for zero)])"""
    geo = struct.pack("<II", 0x616C4467, 52) + b"\0" * 32 + struct.pack("<III", MAX_MD, 2, 4096)
    geo = geo[:8] + hashlib.sha256(geo).digest() + geo[40:]
    ptab, etab = b"", b""
    ei = 0
    for name, exts in parts:
        ptab += name.encode().ljust(36, b"\0") + struct.pack("<IIII", 0, ei, len(exts), 0)
        for n, phys in exts:
            etab += struct.pack("<QIQI", n, 0 if phys is not None else 1, phys or 0, 0)
            ei += 1
    gtab = b"default".ljust(36, b"\0") + struct.pack("<IQ", 0, 0)
    btab = b"\0" * 64
    tables = ptab + etab + gtab + btab
    hsize = 256
    desc = struct.pack("<III", 0, len(parts), 52)
    desc += struct.pack("<III", len(ptab), len(etab) // 24, 24)
    desc += struct.pack("<III", len(ptab) + len(etab), 1, 48)
    desc += struct.pack("<III", len(ptab) + len(etab) + len(gtab), 1, 64)
    hdr = struct.pack("<IHHI", 0x414C5030, 10, 2, hsize) + b"\0" * 32 + struct.pack("<I", len(tables)) \
        + hashlib.sha256(tables).digest() + desc + struct.pack("<I", 0)
    hdr = hdr.ljust(hsize, b"\0")
    hdr = hdr[:12] + hashlib.sha256(hdr).digest() + hdr[44:]
    with open(path, "wb") as f:
        f.truncate(2 << 20)
        f.seek(4096); f.write(geo)
        f.seek(8192); f.write(geo)
        f.seek(12288); f.write(hdr + tables)


def main():
    with tempfile.TemporaryDirectory() as d:
        img = os.path.join(d, "super.bin")
        # vendor_a: two extents (1024 sectors at 1024, 512 at 3000); system_a: one extent + zero extent
        build(img, [("vendor_a", [(1024, 1024), (512, 3000)]), ("system_a", [(256, 3600), (128, None)])])
        a = os.urandom(1024 * SECTOR); b = os.urandom(512 * SECTOR); c = os.urandom(256 * SECTOR)
        a = a[:1080] + struct.pack("<H", 0xEF53) + a[1082:]  # ext4 magic
        with open(img, "r+b") as f:
            f.seek(1024 * SECTOR); f.write(a)
            f.seek(3000 * SECTOR); f.write(b)
            f.seek(3600 * SECTOR); f.write(c)
        out = subprocess.run([sys.executable, TOOL, img, "--list"], capture_output=True, text=True, check=True).stdout
        assert "vendor_a" in out and "system_a" in out, out
        res = subprocess.run([sys.executable, TOOL, img, "-o", d, "--all"], capture_output=True, text=True, check=True)
        assert "ext4" in res.stdout, res.stdout
        assert res.stderr == "", res.stderr  # no checksum warnings
        assert open(os.path.join(d, "vendor_a.img"), "rb").read() == a + b
        assert open(os.path.join(d, "system_a.img"), "rb").read() == c + b"\0" * 128 * SECTOR
    print("lpextract self-test OK")


if __name__ == "__main__":
    main()
