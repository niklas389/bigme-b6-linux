#!/usr/bin/env python3
"""Unpack an Android boot image (header v0-v2) or a dt_table (dtbo) image.

Writes kernel, decompressed Image, ramdisk, DTB(s), the embedded kernel
config (IKCONFIG) and decompiled .dts files (via `dtc`, or the `fdt` Python
package as fallback: pip install fdt).

Usage:
  bootimg_extract.py boot_a.bin -o out/boot
  bootimg_extract.py dtbo_a.bin -o out/dtbo
"""
import argparse
import gzip
import os
import shutil
import struct
import subprocess
import sys

DT_TABLE_MAGIC = 0xD7B7AB1E
FDT_MAGIC = 0xD00DFEED


def write(path, data):
    with open(path, "wb") as f:
        f.write(data)
    print(f"  {path} ({len(data)} bytes)")


def decompile(dtb_path):
    dts = dtb_path[:-4] + ".dts"
    if shutil.which("dtc"):
        subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", "-o", dts, dtb_path], check=False)
    else:
        try:
            import warnings
            warnings.simplefilter("ignore")
            import fdt
            with open(dtb_path, "rb") as f:
                text = fdt.parse_dtb(f.read()).to_dts()
            with open(dts, "w") as f:
                f.write(text)
        except ImportError:
            print("  (no dtc / fdt module - .dts not generated)")
            return
    print(f"  {dts}")


def split_dt(blob, outdir, prefix):
    magic = struct.unpack(">I", blob[:4])[0]
    if magic == FDT_MAGIC:
        p = os.path.join(outdir, f"{prefix}0.dtb")
        write(p, blob[:struct.unpack(">I", blob[4:8])[0]])
        decompile(p)
        return
    if magic != DT_TABLE_MAGIC:
        print(f"  unknown DT container magic {magic:#x}")
        return
    _, _, hsize, esize, count = struct.unpack(">5I", blob[:20])
    for n in range(count):
        size, off, dt_id, rev = struct.unpack(">4I", blob[hsize + n * esize: hsize + n * esize + 16])
        p = os.path.join(outdir, f"{prefix}{n}.dtb")
        print(f"  entry {n}: id={dt_id:#x} rev={rev}")
        write(p, blob[off:off + size])
        decompile(p)


def boot(d, outdir):
    ks, _, rs, _, ss, _, _, ps, hv, osv = struct.unpack("<10I", d[8:48])
    if hv > 2:
        sys.exit(f"header v{hv} not supported (v3/v4 use a different layout)")
    cmdline = d[64:576].split(b"\0")[0].decode(errors="replace")
    print(f"header v{hv}, page {ps}, cmdline: {cmdline}")
    rec_size = dtb_size = 0
    if hv >= 1:
        o = 1632
        rec_size = struct.unpack_from("<I", d, o)[0]
        if hv == 2:
            dtb_size = struct.unpack_from("<I", d, o + 16)[0]
    pg = lambda n: (n + ps - 1) // ps * ps
    o = ps
    kernel = d[o:o + ks]; o += pg(ks)
    ramdisk = d[o:o + rs]; o += pg(rs)
    o += pg(ss) + pg(rec_size)
    dtb = d[o:o + dtb_size]
    write(os.path.join(outdir, "kernel"), kernel)
    write(os.path.join(outdir, "ramdisk"), ramdisk)
    with open(os.path.join(outdir, "cmdline.txt"), "w") as f:
        f.write(cmdline + "\n")
    image = gzip.decompress(kernel) if kernel[:2] == b"\x1f\x8b" else kernel
    write(os.path.join(outdir, "Image"), image)
    i = image.find(b"Linux version ")
    if i >= 0:
        print("  " + image[i:image.find(b"\n", i)].decode(errors="replace"))
    s, e = image.find(b"IKCFG_ST"), image.find(b"IKCFG_ED")
    if s >= 0 and e > s:
        with open(os.path.join(outdir, "kernel.config"), "wb") as f:
            f.write(gzip.decompress(image[s + 8:e]))
        print(f"  {os.path.join(outdir, 'kernel.config')}")
    if dtb:
        split_dt(dtb, outdir, "dtb")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("-o", "--outdir", required=True)
    a = ap.parse_args()
    d = open(a.image, "rb").read()
    os.makedirs(a.outdir, exist_ok=True)
    if not d.strip(b"\0"):
        sys.exit("image is all zeros (unused partition)")
    if d[:8] == b"ANDROID!":
        boot(d, a.outdir)
    else:
        split_dt(d, a.outdir, "dtbo")


if __name__ == "__main__":
    main()
