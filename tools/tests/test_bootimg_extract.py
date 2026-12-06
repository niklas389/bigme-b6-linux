#!/usr/bin/env python3
"""Self-test for bootimg_extract.py with a synthetic header-v2 boot image."""
import gzip
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "bootimg_extract.py")
PS = 2048


def fdt_blob():
    # minimal valid empty FDT: header + empty struct block (FDT_BEGIN_NODE "", FDT_END_NODE, FDT_END)
    struct_blk = struct.pack(">I", 1) + b"\0\0\0\0" + struct.pack(">II", 2, 9)
    off_rsv = 40
    off_struct = off_rsv + 16
    off_strings = off_struct + len(struct_blk)
    total = off_strings
    hdr = struct.pack(">10I", 0xD00DFEED, total, off_struct, off_strings, off_rsv, 17, 16, 0, 0, len(struct_blk))
    return hdr + b"\0" * 16 + struct_blk


def main():
    config = b"CONFIG_TEST=y\n"
    image = b"\0" * 64 + b"Linux version 4.19.191 (test)\n" + b"IKCFG_ST" + gzip.compress(config) + b"IKCFG_ED"
    kernel = gzip.compress(image)
    ramdisk = b"RAMDISK"
    fdt = fdt_blob()
    dt_table = struct.pack(">8I", 0xD7B7AB1E, 32 + 32 + len(fdt), 32, 32, 1, 32, PS, 0) \
        + struct.pack(">8I", len(fdt), 64, 0, 0, 0, 0, 0, 0) + fdt
    pg = lambda n: (n + PS - 1) // PS * PS
    hdr = b"ANDROID!" + struct.pack("<10I", len(kernel), 0, len(ramdisk), 0, 0, 0, 0, PS, 2, 0)
    hdr += b"\0" * 16 + b"bootopt=test".ljust(512, b"\0") + b"\0" * 32 + b"\0" * 1024
    hdr += struct.pack("<IQI", 0, 0, 1660) + struct.pack("<IQ", len(dt_table), 0)
    data = hdr.ljust(PS, b"\0") + kernel.ljust(pg(len(kernel)), b"\0") + ramdisk.ljust(pg(len(ramdisk)), b"\0") + dt_table
    with tempfile.TemporaryDirectory() as d:
        img = os.path.join(d, "boot.bin")
        open(img, "wb").write(data)
        out = os.path.join(d, "out")
        res = subprocess.run([sys.executable, TOOL, img, "-o", out], capture_output=True, text=True)
        assert res.returncode == 0, res.stderr
        assert open(os.path.join(out, "Image"), "rb").read() == image
        assert open(os.path.join(out, "ramdisk"), "rb").read() == ramdisk
        assert open(os.path.join(out, "kernel.config"), "rb").read() == config
        assert open(os.path.join(out, "dtb0.dtb"), "rb").read() == fdt
        assert "bootopt=test" in res.stdout and "4.19.191" in res.stdout
        zero = os.path.join(d, "zero.bin")
        open(zero, "wb").write(b"\0" * 4096)
        res = subprocess.run([sys.executable, TOOL, zero, "-o", out], capture_output=True, text=True)
        assert res.returncode != 0 and "all zeros" in res.stderr
    print("bootimg_extract self-test OK")


if __name__ == "__main__":
    main()
