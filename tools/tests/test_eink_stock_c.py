#!/usr/bin/env python3
"""Self-test for mainline/eink/eink_stock.c (stock mode pipeline): builds it with eink_core.c as a host shared
library (-Werror, kernel-sized stack) and checks it against the Python models in tools/eink_stock.py, which are
verified against the stock driver: Video / Default clean passes (xrapid4, du_slow5: codes, "last", clean state,
error rings, af on/off, pause flag, partial areas), HD index, dither types 1 / 3 / 3 anti-flicker / 4, regal, the
built tables and their net drives, and the request -> job rules for the Bigme presets.

With B6_IDXSNAP=DIR (b6idxsnap captures snapsb3.* = Video, snapsb2.* = Default) and B6_WFTAB=tables.bin (b6wftab
dump) it also replays the stock driver's own passes through the C: every interior pixel must match from the 5th
pass of a capture on (Video: the error rings from before the capture are unknown), every pass for Default.
"""
import ctypes
import glob
import os
import random
import struct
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
    cflags = ["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wvla", "-fPIC", "-I", SRC]
    core = os.path.join(d, "eink_core.o")       # its frame row buffer: within arm64's 2048-byte kernel limit
    subprocess.run(cflags + ["-Wframe-larger-than=2048", "-c", "-o", core, os.path.join(SRC, "eink_core.c")],
                   check=True)
    subprocess.run(cflags + ["-Wframe-larger-than=1024", "-shared", "-o", so, os.path.join(SRC, "eink_stock.c"),
                             core], check=True)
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


class Rect(ctypes.Structure):
    _fields_ = [(n, ctypes.c_int) for n in ("l", "t", "r", "b")]


def rect(a):
    return Rect(a[0], a[1], a[2], a[3])


def parts(lib):
    rng = random.Random(1688)
    W, H = E.LW, E.LH
    w, h = 61, 50
    # HD index (sw_calc_glx16_mode): six bands in lock step, border pixels keep the old index
    for trial in range(3):
        last = bytearray(rng.choice((0, 0x30, 0x80, 0xc8, 0xf0, 0xf8)) for _ in range(w * h))
        new = image(rng, w, h, (0, 0x30, 0x80, 0xc0, 0xf0))
        prev = [rng.randrange(1024) for _ in range(w * h)]
        idx_p, last_p = E.hd_index(last, new, prev, w, h)
        c_idx, c_last = buf(prev, ctypes.c_uint16), buf(last)
        lib.eink_hd_index(c_idx, c_last, buf(new), w, h)
        check("hd_index %d: C = Python (index incl. untouched border, last)" % trial,
              list(c_idx) == idx_p and bytes(c_last) == last_p)
    # dithers on layer-sized images: whole layer (4 bands) and partial areas (incl. one that ends above 3/4 of the
    # layer: type 4's last band; one far right: overlapping error rows)
    img = image(rng, W, H, tuple(range(0, 256, 7)))
    dbuf = (ctypes.c_int16 * (5 * W + 64))()
    dmap = bytes(rng.randrange(256) for _ in range(512 * 512))
    for area in ((0, 0, W - 1, H - 1), (100, 37, 611, 300), (1300, 900, W - 1, H - 1), (200, 150, 900, 700)):
        c = buf(img)
        lib.eink_dither1(c, W, rect(area))
        check("dither1 %s" % (area,), bytes(c) == bytes(E.dither1(img, area)))
        c = buf(img)
        lib.eink_dither2(c, buf(dmap), W, rect(area))
        check("dither2 %s" % (area,), bytes(c) == bytes(E.dither2(img, area, dmap)))
        c = buf(img)
        lib.eink_dither4(c, dbuf, W, H, rect(area))
        check("dither4 %s" % (area,), bytes(c) == bytes(E.dither4(img, area)))
        c = buf(img)
        lib.eink_dither7(c, dbuf, W, rect(area))
        check("dither7 %s" % (area,), bytes(c) == bytes(E.dither7(img, area)))
        for t, fn in ((3, lib.eink_dither3), (8, lib.eink_dither8)):
            c = buf(img)
            fn(c, None, dbuf, W, H, rect(area))
            check("dither%d %s" % (t, area), bytes(c) == bytes(E.dither(t, img, area)))
            hist = bytearray(rng.choice((0, 0x70, 0xf0)) for _ in range(W * H))
            c, ch = buf(img), buf(hist)
            fn(c, ch, dbuf, W, H, rect(area))
            ref = E.dither(t, img, area, hist)
            check("dither%d anti-flicker %s (image, history)" % (t, area), bytes(c) == bytes(ref) and
                  bytes(ch) == hist)
    # regal
    last = image(rng, w, h, (0, 0x40, 0xe8, 0xf0, 0xf0, 0xff))
    new = image(rng, w, h, (0, 0x40, 0xe8, 0xf0, 0xf0, 0xff))
    c = buf(new)
    lib.eink_regal(c, buf(last), w, h)
    ref = E.regal(new, last, w, h)
    check("regal: C = Python", bytes(c) == bytes(ref))
    check("regal: both rules fire", 0xf8 in set(ref[i] for i in range(w * h) if ref[i] != new[i]) and
          0xe8 in set(ref[i] for i in range(w * h) if ref[i] != new[i]))
    # built tables and net drives (kinds: 0 DU clean 5-bit, 1 A2 clean 4-bit, 2 GLX16)
    for n in (10, 14, 21, 30, 53):
        src = [bytes(rng.choice((0, 0, 1, 2)) for _ in range(1024)) for _ in range(n)]
        du = [(n, src)]
        for kind, ref, size in ((0, E.auto_clean(du, 2), 1024), (1, E.auto_clean_4bit(du, 0x11), 256),
                                (2, E.glx16(du), 1024)):
            hdr, frames = ref[0]
            m = lib.eink_built_frames(kind, n)
            out = (ctypes.c_uint8 * (m * 1024))()
            lib.eink_build_table(kind, b"".join(src), n, out)
            got = [bytes(out[f * 1024:f * 1024 + size]) for f in range(m)]
            pad = all(not any(out[f * 1024 + size:(f + 1) * 1024]) for f in range(m))
            check("built table kind %d from %d frames: %d frames = Python, padding zero" % (kind, n, m),
                  m == len(frames) and got == frames and pad)
            if kind < 2:
                codes = E.DU5_CODES if kind == 0 else E.XRAPID_CODES
                check("net drives kind %d n %d" % (kind, n),
                      all(lib.eink_built_q(kind, n, c) == E.net_q(frames[:hdr], c) for c in codes))


class Req(ctypes.Structure):
    _fields_ = [("mode", ctypes.c_uint32), ("dither", ctypes.c_int), ("clean", ctypes.c_int), ("af", ctypes.c_int),
                ("own_dither", ctypes.c_int), ("area", Rect)]


class Job(ctypes.Structure):
    _fields_ = [("seq", ctypes.c_uint32), ("req_mode", ctypes.c_uint32), ("mode", ctypes.c_uint32)] + \
        [(n, ctypes.c_int) for n in ("dither", "clean", "af", "path", "passes", "pass_", "requeued", "fast", "dc",
                                     "full")] + [("area", Rect), ("frame", Rect)]


def plan(lib):
    W, H = E.LW, E.LH
    mem = (ctypes.c_uint8 * lib.eink_stock_bytes())()
    last = (ctypes.c_uint8 * (W * H))()
    st = (ctypes.c_uint8 * 4096)()          # struct eink_stock, opaque here
    lib.eink_stock_init(st, mem, last)
    full = (0, 0, W - 1, H - 1)
    P_PLAIN, P_HD, P_VIDEO, P_DEFAULT, P_REGAL = range(5)

    def job(mode, dither, clean, af, area=full, seq=[0], now=0, done=True, own=0):
        seq[0] += 1
        j = Job()
        lib.eink_stock_plan(st, ctypes.byref(Req(mode, dither, clean, af, own, rect(area))), seq[0],
                            ctypes.c_uint64(now), ctypes.byref(j))
        if done:
            lib.eink_stock_done(st, ctypes.byref(j), ctypes.c_uint64(now))
        return (j.mode, j.dither, j.clean, j.passes, j.path)

    t = 100000
    check("Comic 0xb4 d0: GLR16 + regal, 1 pass", job(0xb4, 0, 0, 0, now=t) == (0x40, 0, 0, 1, P_REGAL))
    check("Magazine 0xb1 d4: HD, 1 pass", job(0xb1, 4, 0, 0, now=t) == (0x21, 4, 1, 1, P_HD))
    check("Default 0xb2 d3 clean: mode 2, 4 passes", job(0xb2, 3, 1, 1, now=t) == (2, 3, 1, 4, P_DEFAULT))
    check("Default partial: plain DU", job(0xb2, 3, 1, 1, (10, 10, 99, 99), now=t) == (2, 3, 0, 1, P_PLAIN))
    # not stock (mainline "eink stock" bit 21): a GC16 that keeps its own dither; planned only (done=False), so
    # the history the following stock checks build on is untouched
    check("GC16 with its own dither 4 after a dither-3 job", job(0x04, 4, 0, 0, now=t, done=False, own=1) == (4, 4, 0, 1, P_PLAIN))
    check("GC16 with its own dither 0", job(0xb0, 0, 0, 0, now=t, done=False, own=1) == (4, 0, 0, 1, P_PLAIN))
    check("GC16 inherits the last dither", job(0xb0, 0, 0, 0, now=t) == (4, 3, 0, 1, P_PLAIN))
    check("Video 0xb3 d3 clean after GC16 with d3: requeued as GU16",
          job(0xb3, 3, 1, 1, now=t)[:2] == (0x84, 3))
    t += 10000
    job(0xb2, 4, 0, 0, now=t)               # covers the GC16 history entry with another dither
    check("Video 0xb3 d3 clean: 0x11, 8 passes", job(0xb3, 3, 1, 1, now=t) == (0x11, 3, 1, 8, P_VIDEO))
    check("Video partial: A2 plain", job(0xb3, 3, 1, 1, (0, 0, 99, 99), now=t) == (0x10, 3, 0, 1, P_PLAIN))
    check("fast window: HD within 3 s of an A2 job -> GU16", job(0xb1, 4, 0, 0, now=t + 1000)[0] == 0x84)
    check("fast window over: HD", job(0xb1, 4, 0, 0, now=t + 4000)[0] == 0x21)


def bands_parallel(lib):
    """eink_stock_pass_band in any order (the driver runs the bands in parallel) = the stock order: Video bands
    bottom-up without a snapshot (eink_xrapid4), Default bands top-down."""
    rng = random.Random(4711)
    W, H = E.LW, E.LH
    full = (0, 0, W - 1, H - 1)
    img = bytearray(W * H)
    for y in range(H):
        for x in range(W):
            img[y * W + x] = (x * 7 + y * 3) & 0xff if (x // 97 + y // 61) & 1 else ((x ^ y) * 5) & 0xff
    img_c = buf(img)
    for mode, path in ((0xb3, 2), (0xb2, 3)):
        mem = (ctypes.c_uint8 * lib.eink_stock_bytes())()
        last = (ctypes.c_uint8 * (W * H))(*([0xf0] * (W * H)))
        st = (ctypes.c_uint8 * 4096)()
        lib.eink_stock_init(st, mem, last)
        j = Job()
        lib.eink_stock_plan(st, ctypes.byref(Req(mode, 3, 1, 1, 0, rect(full))), 1, ctypes.c_uint64(100000),
                            ctypes.byref(j))
        check("bands: job 0x%x has path %d" % (mode, path), j.path == path)
        lib.eink_stock_prepare(st, ctypes.byref(j), img_c)
        # reference: own buffers, the band functions in the stock order
        work = bytearray(img)
        if path == 3:                       # Default: the work image is dithered once (type 3, anti-flicker)
            lib.eink_stock_pass_begin.restype = ctypes.c_int
        r_last = (ctypes.c_uint8 * (W * H))(*([0xf0] * (W * H)))
        r_st = (ctypes.c_uint8 * (W * H * 4))()
        rings = [(ctypes.c_int16 * (3 * (W + 16)))() for _ in range(6)]
        if path == 2:
            r_prev, r_code = (ctypes.c_uint8 * (W * H))(), (ctypes.c_uint8 * (W * H))()
        else:
            r_prev, r_code = (ctypes.c_uint16 * (W * H))(), (ctypes.c_uint16 * (W * H))()
        ok = True
        lib.eink_stock_pass_end.restype = ctypes.POINTER(ctypes.c_uint16)
        for p_ in range(4):
            n = lib.eink_stock_pass_begin(st, ctypes.byref(j), ctypes.c_uint64(100000 + p_))
            order = list(range(n))
            rng.shuffle(order)
            for k in order:
                lib.eink_stock_pass_band(st, ctypes.byref(j), k)
            got = lib.eink_stock_pass_end(st, ctypes.byref(j))
            if path == 2:
                new = img_c
                for k in range(5, -1, -1):
                    y0 = k * (H // 6)
                    y1 = (k + 1) * (H // 6) - 1 if k < 5 else H - 1
                    lib.eink_xrapid4(new, r_last, r_prev, r_code, r_st, rings[k], W, H, 0, y0, W - 1, y1, 1,
                                     1 if p_ == 0 else 0, 100, ctypes.byref(XQ()))
            else:
                if p_ == 0:                 # the dithered work image: the stock pass's input
                    work_c = (ctypes.c_uint8 * (W * H)).from_buffer_copy(bytes(img))
                    hist = (ctypes.c_uint8 * (W * H))()
                    dbuf = (ctypes.c_int16 * (5 * W + 64))()
                    lib.eink_dither3(work_c, hist, dbuf, W, H, rect(full))
                for k in range(6):
                    y0 = k * (H // 6)
                    y1 = (k + 1) * (H // 6) - 1 if k < 5 else H - 1
                    lib.eink_du_slow5(work_c, r_last, r_prev, r_code, r_st, W, H, 0, y0, W - 1, y1, 100,
                                      ctypes.byref(DQ()))
            g = got[:W * H]
            ok = ok and g == list(r_code) and bytes(last) == bytes(r_last)
            r_prev, r_code = r_code, r_prev
        check("bands 0x%x: 4 passes, bands in random order = stock order (index, last)" % mode, ok)


def external(lib):
    """An update drawn outside the engine (the driver's waveform path, e.g. the first update after an enable) and
    then a partial HD job: HD reads the engine's work image for the whole layer. Without eink_stock_external the
    work image still held the last stock job (the sleep screen) and the HD pass drew it again outside its area."""
    W, H = E.LW, E.LH
    full = (0, 0, W - 1, H - 1)
    sleep_img = bytearray(b"\xf0" * (W * H))               # the "sleep screen": a dark block
    for y in range(200, 700):
        sleep_img[y * W + 300:y * W + 900] = b"\x20" * 600
    page = bytearray(b"\xf0" * (W * H))                    # the "page" after the wake: other content
    for y in range(500, 560):
        page[y * W + 100:y * W + 1300] = b"\x00" * 1200
    tick = bytearray(page)                                 # the page with a small change (clock tick)
    area = (600, 40, 799, 119)
    for y in range(area[1], area[3] + 1):
        tick[y * W + area[0]:y * W + area[2] + 1] = b"\x50" * 200
    lib.eink_stock_pass_end.restype = ctypes.POINTER(ctypes.c_uint16)
    lib.eink_stock_pass_begin.restype = ctypes.c_int

    def run(sync):
        mem = (ctypes.c_uint8 * lib.eink_stock_bytes())()
        last = (ctypes.c_uint8 * (W * H))(*([0xf0] * (W * H)))
        st = (ctypes.c_uint8 * 4096)()
        lib.eink_stock_init(st, mem, last)

        def job(mode, img, a, seq, own=0):
            j = Job()
            lib.eink_stock_plan(st, ctypes.byref(Req(mode, 0, 0, 0, own, rect(a))), seq, ctypes.c_uint64(seq * 10000),
                                ctypes.byref(j))
            lib.eink_stock_prepare(st, ctypes.byref(j), buf(img))
            for k in range(lib.eink_stock_pass_begin(st, ctypes.byref(j), ctypes.c_uint64(seq * 10000))):
                lib.eink_stock_pass_band(st, ctypes.byref(j), k)
            lib.eink_stock_pass_end(st, ctypes.byref(j))
            lib.eink_stock_done(st, ctypes.byref(j), ctypes.c_uint64(seq * 10000))
            return j

        job(0x04, sleep_img, full, 1, own=1)               # sleep screen: GC16 through the engine
        ok = bytes(last) == bytes(sleep_img)
        idx = (ctypes.c_uint16 * (W * H))()
        lib.eink_index(idx, last, buf(page), None)         # the wake: waveform path, whole layer
        if sync:
            lib.eink_stock_external(st, buf(page), None)
        j = job(0xb1, tick, area, 2)                       # Magazine, partial: HD path, whole-layer frame
        ok = ok and j.path == 1 and (j.frame.l, j.frame.t, j.frame.r, j.frame.b) == full
        got = bytes(last)
        # HD leaves the 2-pixel side borders and the first/last row alone; bit 3 marks its edge pixels
        bad = sum(1 for y in range(1, H - 1) for x in range(2, W - 2, 3)
                  if got[y * W + x] >> 4 != tick[y * W + x] >> 4)
        return ok, bad

    ok, bad = run(True)
    check("external: partial HD job after a waveform-path update shows the new image everywhere", ok and bad == 0)
    ok, bad = run(False)
    check("external: without the sync the old stock image comes back (the test sees the bug)", ok and bad > 1000)
    # a partial external update changes only its (aligned) area of the work image
    mem = (ctypes.c_uint8 * lib.eink_stock_bytes())()
    st = (ctypes.c_uint8 * 4096)()
    lib.eink_stock_init(st, mem, None)
    before = bytes(mem)
    r = Rect(*area)
    lib.eink_stock_external(st, buf(tick), ctypes.byref(r))
    diff = [i for i, (x, y) in enumerate(zip(before, bytes(mem))) if x != y]
    check("external: a partial update writes %d pixels, all inside one image" % len(diff),
          0 < len(diff) <= 200 * 80 and diff[-1] - diff[0] < W * 80)


def waveform(lib, path):
    """Net drives of the built clean tables from the real file = the values the stock driver used in the captures
    (get_valid_Q_from_index on its own tables: range 7 at 23 C, range 8 at 26 C)."""
    data = open(path, "rb").read()
    wf = (ctypes.c_uint8 * 4096)()          # struct eink_wf, opaque here
    st = (ctypes.c_uint8 * 4096)()
    mem = (ctypes.c_uint8 * lib.eink_stock_bytes())()
    lib.eink_stock_init(st, mem, None)
    check("waveform parsed", lib.eink_wf_parse(wf, data, len(data)) == 0)
    ref = {7: ((4, -4, -4, 4, -2, 3), (11, -11, -8, 8, -6, 6)), 8: ((3, -3, -3, 3, -2, 3), None)}
    for ti, (xq, dq) in ref.items():
        check("net drives range %d: eink_stock_q ok" % ti, lib.eink_stock_q(st, wf, ti) == 0)
        off = [i for i in range(0, 512, 4) if struct.unpack_from("<6i", bytes(st), i) == xq]
        check("net drives range %d = stock captures" % ti, bool(off) and
              (dq is None or struct.unpack_from("<6i", bytes(st), off[0] + 24) == dq))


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


def dither_captures(lib, snapdir, imgdir, dmap):
    """The C dithers on the stock driver's own dithered images (b6idxsnap, all2.sh)."""
    W, H = E.LW, E.LH
    imgs = {k: open(os.path.join(imgdir, k + ".y8"), "rb").read() for k in "AB"}
    dbuf = (ctypes.c_int16 * (5 * W + 64))()
    for name, t, src, hist_from in E.DITHER_CAPTURES:
        snap = E.read_snaps(open(os.path.join(snapdir, "snaps." + name), "rb").read())[0]
        a = tuple(snap["area"])
        hist = None
        if hist_from:
            hist = (ctypes.c_uint8 * (W * H))()
            for hn in hist_from:
                hs = E.read_snaps(open(os.path.join(snapdir, "snaps." + hn), "rb").read())[0]
                x0, y0, x1, y1 = hs["area"]
                full = (x0, y0, x1, y1) == (0, 0, W - 1, H - 1)
                for y in range(y0, y1 + 1 if full else y1):
                    hist[y * W + x0:y * W + x1 + 1] = hs["new"][y * W + x0:y * W + x1 + 1]
        c = buf(imgs[src])
        if t == 1:
            lib.eink_dither1(c, W, rect(a))
        elif t == 2:
            lib.eink_dither2(c, buf(dmap), W, rect(a))
        elif t == 3:
            lib.eink_dither3(c, hist, dbuf, W, H, rect(a))
        elif t == 4:
            lib.eink_dither4(c, dbuf, W, H, rect(a))
        elif t == 7:
            lib.eink_dither7(c, dbuf, W, rect(a))
        else:
            lib.eink_dither8(c, hist, dbuf, W, H, rect(a))
        got, ref = bytes(c), snap["new"]
        x0, y0, x1, y1 = a
        bad = sum(1 for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)
                  if got[y * W + x] & 0xf0 != ref[y * W + x] & 0xf0)
        check("stock capture %s (type %d, area %s): C dither byte-exact" % (name, t, a), bad == 0)


def main():
    with tempfile.TemporaryDirectory() as d:
        lib = build(d)
        synthetic(lib)
        parts(lib)
        plan(lib)
        bands_parallel(lib)
        external(lib)
        dsnap = os.environ.get("B6_DITHERSNAP")
        if dsnap:
            dmap = open(os.environ.get("B6_DITHER2", os.path.join(ROOT, "work", "re", "dither2.bin")), "rb").read()
            dither_captures(lib, dsnap, os.environ.get("B6_DITHERIMG", os.path.join(dsnap, "..",
                                                                                  "2026-12-13_hdcap")), dmap)
        else:
            print("skip dither captures (set B6_DITHERSNAP=work/device/2026-12-13_all2snap)")
        if os.environ.get("B6_WAVEFORM"):
            waveform(lib, os.environ["B6_WAVEFORM"])
        else:
            print("skip real waveform (set B6_WAVEFORM=dumps/waveform.bin)")
        snapdir, wftab = os.environ.get("B6_IDXSNAP"), os.environ.get("B6_WFTAB")
        if snapdir and wftab:
            real(lib, snapdir, wftab)
        else:
            print("skip real snapshots (set B6_IDXSNAP=DIR and B6_WFTAB=tables.bin)")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
