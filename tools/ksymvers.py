#!/usr/bin/env python3
"""ksymvers.py IMAGE KO_DIR -o Module.symvers: export CRCs of the B6 stock kernel for building our own modules
(kmod/build.sh; the kernel has MODVERSIONS, no module signing).

How (arm64 4.19, CONFIG_HAVE_ARCH_PREL32_RELOCATIONS): __ksymtab/__ksymtab_gpl are arrays of
{s32 value_offset, s32 name_offset} (offsets relative to the field), sorted by name; __kcrctab/__kcrctab_gpl follow
directly as u32 CRC values in the same order. The tables are found as the longest run of entries whose name
offset points at a NUL-preceded identifier; the CRC table start is the offset right after them (searched in a small
window) where the CRCs from the vendor modules' __versions sections (KO_DIR/*.ko) match. Any mismatch aborts.
Python stdlib only. Result: "0xCRC<TAB>name<TAB>vmlinux<TAB>EXPORT_SYMBOL" lines.
"""
import argparse
import glob
import os
import struct
import sys


def ident_at(img, t):
    if t <= 0 or t >= len(img) or img[t - 1] != 0:
        return None
    e = img.find(b"\0", t, t + 128)
    if e <= t:
        return None
    s = img[t:e]
    if not all(c == 0x5f or 0x30 <= c <= 0x39 or 0x41 <= c <= 0x5a or 0x61 <= c <= 0x7a or c == 0x2e for c in s):
        return None
    return s.decode()


def find_ksymtab(img, lo=0, hi=None, min_run=50, max_gap=64):
    hi = len(img) - 8 if hi is None else hi
    runs, cur = [], []
    p = lo - lo % 4
    while p < hi:
        no = struct.unpack_from("<i", img, p + 4)[0]
        if ident_at(img, p + 4 + no):
            if cur and p == cur[-1] + 8:
                cur.append(p)
            else:
                if len(cur) >= min_run:
                    runs.append((cur[0], cur[-1]))
                cur = [p]
        p += 4
    if len(cur) >= min_run:
        runs.append((cur[0], cur[-1]))
    if not runs:
        raise ValueError("no ksymtab found")
    # merge runs that are 8-byte aligned to each other and close (entries the identifier test missed)
    groups = [list(runs[0])]
    for a, b in runs[1:]:
        if a - groups[-1][1] <= max_gap and (a - groups[-1][0]) % 8 == 0:
            groups[-1][1] = b
        else:
            groups.append([a, b])
    start, end = max(groups, key=lambda g: g[1] - g[0])
    names = []
    for p in range(start, end + 8, 8):
        t = p + 4 + struct.unpack_from("<i", img, p + 4)[0]
        e = img.find(b"\0", t)
        names.append(img[t:e].decode("latin1"))
    return start, end + 8, names


def vendor_crcs(ko_dir):
    crcs = {}
    for f in sorted(glob.glob(os.path.join(ko_dir, "*.ko"))):
        d = open(f, "rb").read()
        shoff = struct.unpack_from("<Q", d, 0x28)[0]
        es, n, si = struct.unpack_from("<HHH", d, 0x3a)
        sh = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * es) for i in range(n)]
        so = sh[si][4]
        for s in sh:
            if d[so + s[0]:d.index(b"\0", so + s[0])] == b"__versions":
                for i in range(0, s[5], 64):
                    crc = struct.unpack_from("<Q", d, s[4] + i)[0]
                    name = d[s[4] + i + 8:s[4] + i + 64].split(b"\0")[0].decode()
                    if crcs.get(name, crc) != crc:
                        raise ValueError("vendor modules disagree on %s" % name)
                    crcs[name] = crc
    return crcs


def find_crcs(img, end, names, known, window=0x100):
    best = None
    for base in range(end, end + window, 4):
        ok = bad = 0
        for i, n in enumerate(names):
            if n in known and base + 4 * i + 4 <= len(img):
                c = struct.unpack_from("<I", img, base + 4 * i)[0]
                ok += c == known[n]
                bad += c != known[n]
        if best is None or ok > best[1]:
            best = (base, ok, bad)
    base, ok, bad = best
    if ok < min(50, len([n for n in names if n in known])) or bad:
        raise ValueError("CRC table not confirmed (match %d, mismatch %d)" % (ok, bad))
    return base, ok, [struct.unpack_from("<I", img, base + 4 * i)[0] for i in range(len(names))]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("image")
    ap.add_argument("ko_dir")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args(argv)
    img = open(a.image, "rb").read()
    known = vendor_crcs(a.ko_dir)
    start, end, names = find_ksymtab(img)
    base, ok, crcs = find_crcs(img, end, names, known)
    with open(a.output, "w") as o:
        for n, c in zip(names, crcs):
            o.write("0x%08x\t%s\tvmlinux\tEXPORT_SYMBOL\n" % (c, n))
    print("%d exports (ksymtab %#x..%#x, crcs at %#x), %d checked against vendor modules, 0 mismatches"
          % (len(names), start, end, base, ok))
    return 0


if __name__ == "__main__":
    sys.exit(main())
