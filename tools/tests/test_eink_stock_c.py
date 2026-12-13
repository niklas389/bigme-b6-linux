#!/usr/bin/env python3
"""Self-test for mainline/eink/eink_stock.c (stock Video / Default clean paths): builds it as a host shared library
(-Werror, kernel-sized stack) and checks it pass by pass against the Python mirrors in tools/eink_stock.py
(xrapid4 = sw_xrapid_4bit_af / sw_xrapid_4bit, du_slow5 = sw_calc_clean_du_slow_5bit) on synthetic images: index
codes, "last", clean state and the per-band error rings, af on/off, the 5 s pause flag, partial areas.

With B6_IDXSNAP=DIR (b6idxsnap captures snapsb3.* = Video, snapsb2.* = Default) and B6_WFTAB=tables.bin (b6wftab
dump) it also replays the stock driver's own passes through the C: every interior pixel must match from the 5th
pass of a capture on (Video: the error rings from before the capture are unknown), every pass for Default.
"""
import ctypes
import glob
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(HERE, ".."))
import eink_stock as E  # noqa: E402

SRC = os.path.join(ROOT, "mainline", "eink")
fails = 0


def check(name, cond):
    global fails
    print(("ok   " if cond else "FAIL ") + name)
    fails += not cond


class XQ(ctypes.Structure):
    _fields_ = [(n, ctypes.c_int) for n in ("f0", "x0f", "x3f", "f3", "x8f", "f4")]


class DQ(ctypes.Structure):
    _fields_ = [(n, ctypes.c_int) for n in ("q3c0", "q1e", "q15e", "q280", "q21e", "q1c0")]


def build(d):
    so = os.path.join(d, "libeink_stock.so")
    subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wvla", "-Wframe-larger-than=1024",
                    "-shared", "-fPIC", "-I", SRC, "-o", so, os.path.join(SRC, "eink_stock.c")], check=True)
    lib = ctypes.CDLL(so)
    lib.eink_xrapid4.restype = lib.eink_du_slow5.restype = None
    return lib


def buf(data, t=ctypes.c_uint8):
    return (t * len(data))(*data)


def c_xrapid(lib, new, last, prev, code, st, ring, w, h, area, af, pause, q):
    xq = XQ(*(q[c] for c in E.XRAPID_CODES))
    lib.eink_xrapid4(new, last, prev, code, st, ring, w, h, *area, af, pause, E.DC_THRESHOLD, ctypes.byref(xq))


def c_du5(lib, new, last, prev, code, st, w, h, area, q):
    dq = DQ(*(q[c] for c in E.DU5_CODES))
    lib.eink_du_slow5(new, last, prev, code, st, w, h, *area, E.DC_THRESHOLD, ctypes.byref(dq))


def image(rng, w, h, levels):
    """Blocky synthetic picture (runs of one value, like UI content) with some noise."""
    out = bytearray(w * h)
    for y in range(h):
        v = rng.choice(levels)
        for x in range(w):
            if rng.random() < 0.15:
                v = rng.choice(levels)
            out[y * w + x] = v
    return out


def synthetic(lib):
    rng = random.Random(6765)
    w, h = 52, 44
    bands = [(0, 6), (7, 13), (14, 20), (21, 27), (28, 34), (35, 43)]   # h // 6 = 7, last band to h - 1
    xq = {0xf0: 4, 0x0f: -4, 0x3f: -4, 0xf3: 4, 0x8f: -2, 0xf4: 3}
    for af in (1, 0):
        for area in ((0, 0, w - 1, h - 1), (9, 5, 37, 30)):
            last = bytearray(rng.choice((0, 0xf0)) for _ in range(w * h))
            st = bytearray(rng.randrange(256) if rng.random() < 0.3 else 0 for _ in range(4 * w * h))
            codes = [bytearray(w * h), bytearray(w * h)]
            rings = [[rng.randrange(-40, 40) for _ in range(3 * (w + 16))] for _ in range(6)]
            c_last, c_st = buf(last), buf(st)
            c_codes = [buf(codes[0]), buf(codes[1])]
            c_rings = [buf(r, ctypes.c_int16) for r in rings]
            ok = True
            for ps in range(10):
                new = image(rng, w, h, (0, 0x30, 0x80, 0xc0, 0xf0, 0xff)) if ps % 4 == 0 else new
                pause = int(ps == 6)
                cur, prev = codes[ps & 1], codes[(ps & 1) ^ 1]
                c_new = buf(new)
                for k in range(5, -1, -1):
                    y0, y1 = bands[k]
                    if y1 < area[1] or y0 > area[3]:
                        continue
                    a = (area[0], max(y0, area[1]), area[2], min(y1, area[3]))
                    E.xrapid4(new, last, prev, cur, st, rings[k], w, h, *a, af, pause, E.DC_THRESHOLD, xq)
                    c_xrapid(lib, c_new, c_last, c_codes[(ps & 1) ^ 1], c_codes[ps & 1], c_st, c_rings[k], w, h,
                             a, af, pause, xq)
                ok &= bytes(c_codes[ps & 1]) == bytes(cur) and bytes(c_last) == bytes(last) and bytes(c_st) == bytes(st)
                ok &= all(list(cr) == r for cr, r in zip(c_rings, rings))
            check("xrapid4 af=%d area %s: C = Python over 10 passes (codes, last, state, rings)" % (af, area), ok)
            check("xrapid4 af=%d area %s: clean codes reached" % (af, area),
                  len(set(codes[0]) | set(codes[1])) >= 6)
    dq = {0x3c0: 11, 0x1e: -11, 0x15e: -8, 0x280: 8, 0x21e: -6, 0x1c0: 6}
    for area in ((0, 0, w - 1, h - 1), (4, 8, 40, 39)):
        last = bytearray(rng.choice((0, 0xf0, 0x70)) for _ in range(w * h))
        st = bytearray(rng.randrange(256) if rng.random() < 0.3 else 0 for _ in range(4 * w * h))
        codes = [[0] * (w * h), [0] * (w * h)]
        c_last, c_st = buf(last), buf(st)
        c_codes = [buf(codes[0], ctypes.c_uint16), buf(codes[1], ctypes.c_uint16)]
        ok, seen = True, set()
        for ps in range(8):
            new = image(rng, w, h, (0, 0xf0, 0xf0, 0x80)) if ps % 3 == 0 else new
            c_new = buf(new)
            for y0, y1 in bands:
                a = (area[0], max(y0, area[1]), area[2], min(y1, area[3]))
                if a[1] > a[3]:
                    continue
                E.du_slow5(new, last, codes[(ps & 1) ^ 1], codes[ps & 1], st, w, h, *a, E.DC_THRESHOLD, dq)
                c_du5(lib, c_new, c_last, c_codes[(ps & 1) ^ 1], c_codes[ps & 1], c_st, w, h, a, dq)
            ok &= list(c_codes[ps & 1]) == codes[ps & 1] and bytes(c_last) == bytes(last) and bytes(c_st) == bytes(st)
            seen |= set(codes[ps & 1])
        check("du_slow5 area %s: C = Python over 8 passes (codes, last, state)" % (area,), ok)
        check("du_slow5 area %s: hold and pull-in codes reached" % (area,), {0x280, 0x1c0} <= seen)


def real(lib, snapdir, wftab, ti=7):
    import struct
    dump = E.read_dump(open(wftab, "rb").read())
    W, H = E.LW, E.LH
    for path in sorted(glob.glob(os.path.join(snapdir, "snaps*"))):
        snaps = E.read_snaps(open(path, "rb").read())
        if len(snaps) < 2:
            continue
        mode = snaps[0]["mode"]
        q = E.snap_q(dump, mode, ti)
        rings = [(ctypes.c_int16 * (3 * (W + 16)))() for _ in range(6)]
        worst = 0
        for i in range(1, len(snaps)):
            a, b = snaps[i - 1], snaps[i]
            new, last, st = buf(b["new"]), buf(a["last"]), buf(a["s4"])
            if mode == 0x11:
                prev = buf(a["idx"][:W * H])
                code = buf(snaps[i - 2]["idx"][:W * H] if i >= 2 else bytes(W * H))
                for k, (y0, y1) in zip(range(5, -1, -1), E.clean_bands(H)):
                    c_xrapid(lib, new, last, prev, code, st, rings[k], W, H, (0, y0, W - 1, y1), b["af"], 0, q)
                code_l = bytes(code)
            else:
                prev = buf(struct.unpack("<%dH" % (W * H), a["idx"]), ctypes.c_uint16)
                code = buf(struct.unpack("<%dH" % (W * H), snaps[i - 2]["idx"]) if i >= 2 else [0] * (W * H),
                           ctypes.c_uint16)
                for y0, y1 in E.bands(H):
                    c_du5(lib, new, last, prev, code, st, W, H, (0, y0, W - 1, y1), q)
                code_l = list(code)
            bad = E.snap_diff(b, code_l, bytes(last), bytes(st))
            if i >= (5 if mode == 0x11 else 1):
                worst = max(worst, bad)
        check("%s (mode 0x%x): stock passes reproduced" % (os.path.basename(path), mode), worst == 0)


def main():
    with tempfile.TemporaryDirectory() as d:
        lib = build(d)
        synthetic(lib)
        snapdir, wftab = os.environ.get("B6_IDXSNAP"), os.environ.get("B6_WFTAB")
        if snapdir and wftab:
            real(lib, snapdir, wftab)
        else:
            print("skip real snapshots (set B6_IDXSNAP=DIR and B6_WFTAB=tables.bin)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
