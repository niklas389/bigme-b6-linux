#!/usr/bin/env python3
"""Repack an Android boot image (header v0-v2) using a stock image as template.

Keeps every header field, the kernel and the DTB of the template unless
replaced. Typical use: stock kernel + DTB with our own initramfs.

Usage:
  repack_boot.py boot_a.bin -o linux-boot.img --ramdisk initramfs.cpio.gz \
      [--kernel kernel.gz] [--dtb board.dtb] [--cmdline "..."] [--append-cmdline "..."]

Boot it from RAM first (no flashing): fastboot boot linux-boot.img
"""
import argparse
import hashlib
import struct
import sys


def pad(b, ps):
    return b + b"\0" * ((ps - len(b) % ps) % ps)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("template")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--ramdisk")
    ap.add_argument("--kernel")
    ap.add_argument("--dtb", help="replace the DTB section (header v2 only)")
    ap.add_argument("--cmdline")
    ap.add_argument("--append-cmdline")
    a = ap.parse_args()

    d = open(a.template, "rb").read()
    if d[:8] != b"ANDROID!":
        sys.exit("template is not an Android boot image")
    ks, ka, rs, ra, ss, sa, ta, ps, hv, osv = struct.unpack("<10I", d[8:48])
    if hv > 2:
        sys.exit(f"header v{hv} not supported")
    pg = lambda n: (n + ps - 1) // ps * ps
    o = ps
    kernel = d[o:o + ks]; o += pg(ks)
    ramdisk = d[o:o + rs]; o += pg(rs)
    second = d[o:o + ss]; o += pg(ss)
    rec_size = struct.unpack_from("<I", d, 1632)[0] if hv >= 1 else 0
    recovery = d[o:o + rec_size]; o += pg(rec_size)
    dtb_size = struct.unpack_from("<I", d, 1648)[0] if hv == 2 else 0
    dtb = d[o:o + dtb_size]

    if a.kernel:
        kernel = open(a.kernel, "rb").read()
    if a.ramdisk:
        ramdisk = open(a.ramdisk, "rb").read()
    if a.dtb:
        if hv != 2:
            sys.exit("--dtb needs a header v2 template")
        dtb = open(a.dtb, "rb").read()

    hdr = bytearray(d[:ps])
    struct.pack_into("<I", hdr, 8, len(kernel))
    struct.pack_into("<I", hdr, 16, len(ramdisk))
    if hv == 2:
        struct.pack_into("<I", hdr, 1648, len(dtb))
    if a.cmdline is not None or a.append_cmdline:
        cur = bytes(hdr[64:576]).split(b"\0")[0].decode()
        new = a.cmdline if a.cmdline is not None else cur
        if a.append_cmdline:
            new = (new + " " + a.append_cmdline).strip()
        nb = new.encode()
        if len(nb) > 511:
            sys.exit("cmdline longer than 511 bytes (extra_cmdline not handled)")
        hdr[64:576] = nb.ljust(512, b"\0")
    # id field: SHA-1 over the blobs and their sizes, as AOSP mkbootimg computes it
    sha = hashlib.sha1()
    for blob in [kernel, ramdisk, second] + ([recovery] if hv >= 1 else []) + ([dtb] if hv == 2 else []):
        sha.update(blob)
        sha.update(struct.pack("<I", len(blob)))
    hdr[576:608] = sha.digest().ljust(32, b"\0")

    out = bytes(hdr) + pad(kernel, ps) + pad(ramdisk, ps) + pad(second, ps)
    if hv >= 1:
        out += pad(recovery, ps)
    if hv == 2:
        out += pad(dtb, ps)
    with open(a.output, "wb") as f:
        f.write(out)
    print(f"{a.output}: kernel {len(kernel)}, ramdisk {len(ramdisk)}, dtb {len(dtb)}, total {len(out)} bytes")


if __name__ == "__main__":
    main()
