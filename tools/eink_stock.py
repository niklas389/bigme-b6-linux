#!/usr/bin/env python3
"""Reference model of the stock e-ink driver's mode pipeline (Bigme B6, stock kernel 4.19).

Source: decompiled driver (work/re, not in git) and read-only traces on V1 (kmod/b6wftab, kmod/b6pathtrace);
spec in docs/eink-driver.md "Stock mode pipeline". Everything here is checked byte for byte against the stock
driver where a dump exists.

Tables the driver builds at waveform load from the file's blocks (all verified 2026-12-13 against a b6wftab dump:
every frame of every temperature range equal):
  auto_clean(du, 0x10)  -> mode 0x10/0x89 with the clean flag (A2 auto clean, 5 bit)   create_auto_clean_data
  auto_clean(du, 2)     -> mode 2 with the clean flag (DU auto clean, 5 bit)
  auto_clean_4bit(du, 0x11) -> mode 0x11 (A2 auto clean, 4 bit)                       create_auto_clean_data_4bit
  auto_clean_4bit(du, 3)    -> mode 3 (DU auto clean, 4 bit)
  du3(du)               -> mode 0x90 with the clean flag                               create_auto_clean_du3_data
  glx16(gc16)           -> mode 0x21 (HD)                                              create_glx16_data
"du" is the file's DU block, "gc16" its GC16 block, each a list of (frames, [1024-byte frame, ...]) per
temperature range. Frame byte [old * 32 + new] (4 bit tables: [old * 16 + new], 256 bytes) is the drive:
0 none, 1 towards black, 2 towards white.

Per-pixel paths:
  hd_index(last, new, prev_idx)  -> mode 0x21 (HD/Magazine), sw_calc_glx16_mode in 6 row bands
  xrapid4(...)                   -> mode 0x11 (Video), sw_xrapid_4bit_af / sw_xrapid_4bit, one pass of one band
  du_slow5(...)                  -> mode 2 with clean (Default), sw_calc_clean_du_slow_5bit, one pass of one band
  (mirrors of mainline/eink/eink_stock.c; the C is the fast path, checked against kmod/b6idxsnap snapshots)

Usage:
  eink_stock.py tables DUMP --wf FILE [--key-file K]   compare the built tables with a b6wftab dump
  eink_stock.py verify FRAMES --dump DUMP --mode M [--clean C] --temp-index T --old OLD --new NEW --path hd
        compare a b6trace capture with the model (OLD = last image before the update, layer Y8 or PGM)
  eink_stock.py snapcheck SNAPS --dump DUMP --temp-index T [--settle N]
        replay b6idxsnap snapshots (Video 0x11 or Default 2) pass by pass and count differing interior pixels
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import awf_dump as A  # noqa: E402

# B6 driver configuration, as the built tables show (2026-12-13): max fps 15, auto clean v4, small panel
FPS15 = True
AUTO_CLEAN_V4 = True
SMALL_PANEL = True


def _delt_q(a, b, n):
    q = ((a - b) * n + 15) // 30
    return n - 1 if n <= q + 1 else q


def _delt_q4(a, b, n):
    q = ((a - b) * n + 7) >> 4
    return n - 1 if n <= q + 1 else q


def _clean_frames(n, kind):
    """Frame count of a built auto-clean table from the DU table's n (B6 branch: fps 15, not a colour panel)."""
    if kind in (0x10, 0x11):
        m = (2 * n) // 7
        floor = 5 if AUTO_CLEAN_V4 and not SMALL_PANEL else 4
    else:
        m = (n * 70) // 100
        floor = 7
    return max(m, floor)


def auto_clean(du, kind):
    """create_auto_clean_data(kind) for kind 0x10 or 2. Returns [(header_frames, frames)]; the builder writes
    m frames and the header says m - 1 (fps 15 with auto clean v4), so the last frame is never played."""
    out = []
    for n, _ in du:
        m = _clean_frames(n, kind)
        frames = []
        for f in range(m):
            t = bytearray(1024)
            for a in range(32):
                for b in range(32):
                    q, v = (_delt_q(a, b, m), 1) if b < a else (_delt_q(b, a, m), 2)
                    t[a * 32 + b] = 0 if q <= f else v
            frames.append(bytes(t))
        out.append((m - 1 if FPS15 and AUTO_CLEAN_V4 else m, frames))
    return out


def auto_clean_4bit(du, kind):
    """create_auto_clean_data_4bit(kind) for kind 0x11 or 3; 256-byte frames [old * 16 + new]."""
    out = []
    for n, _ in du:
        m = _clean_frames(n, kind)
        frames = []
        for f in range(m):
            t = bytearray(256)
            for a in range(16):
                for b in range(16):
                    q, v = (_delt_q4(a, b, m), 1) if b < a else (_delt_q4(b, a, m), 2)
                    t[a * 16 + b] = 0 if q <= f else v
            frames.append(bytes(t))
        out.append((m - 1 if FPS15 and AUTO_CLEAN_V4 else m, frames))
    return out


def _delt_q_du3(a, b, n, n_du):
    r = n - 1
    if (a, b) in ((0, 30), (30, 0)):
        u = r
    elif (a, b) in ((1, 1), (31, 31)):
        u = (n_du * 6 - 6) // 5 - r
    elif (a, b) in ((3, 3), (29, 29)) or (a in (0, 30) and b == 14) or (a == 14 and b in (0, 30)):
        u = (n * 3) >> 3
    else:
        u = 0
    return r if n < u else u


def du3(du):
    """create_auto_clean_du3_data (generic panel branch). The direction of a diagonal cell other than 1/3 and
    29/31 is the one of the cell before it in write order (a decompiled quirk, reproduced as is)."""
    out = []
    v = 0
    for n_du, _ in du:
        n = (n_du * 3) // 5
        n = n + 1 if n > 3 else 4
        frames = []
        for f in range(n):
            t = bytearray(1024)
            for a in range(32):
                for b in range(32):
                    prev = v
                    if b < a:
                        v = 1
                    elif a < b:
                        v = 2
                    else:
                        x = b | 2
                        v = 1 if x == 3 else 2 if x == 0x1f else prev
                    t[a * 32 + b] = 0 if _delt_q_du3(a, b, n, n_du) <= f else v
            frames.append(bytes(t))
        out.append((n, frames))
    return out


def glx16(gc16):
    """create_glx16_data: GC16 with the diagonal changed: (i, i) = 0 for even i, = (i, i - 1) for odd i."""
    out = []
    for n, frames in gc16:
        new = []
        for fr in frames:
            t = bytearray(fr)
            for i in range(32):
                t[i * 32 + i] = t[i * 32 + i - 1] if i & 1 else 0
            new.append(bytes(t))
        out.append((n, new))
    return out


LW, LH = 1448, 1072          # layer (landscape) size the driver works in


def bands(h=LH):
    """Row bands of sw_calc_clean_mode_mp: caller + eink_clean_thread0..4, full width each."""
    b = h // 6
    return [(k * b, (k + 1) * b - 1) for k in range(5)] + [(5 * b, h - 1)]


def hd_index(last, new, prev_idx=None, w=LW, h=LH):
    """sw_calc_glx16_mode over the whole layer. last/new: Y8 layer images (last = the driver's last buffer).
    Returns (idx, last2): idx per pixel (old5 << 5 | new5) for table 0x21; pixels the loop skips (x < 2,
    x > w-3, row 0, row h-1) keep prev_idx (the index buffer's previous content; 0 if unknown). last2 = the
    driver's last buffer afterwards, written in place (target << 3 where a neighbour changed, else new).
    The six bands run in parallel threads: modelled as row i of every band in step i, so a band's first row
    reads the band above unprocessed and its last row reads the band below processed (assumption, checked by
    captures)."""
    idx = list(prev_idx) if prev_idx is not None else [0] * (w * h)
    cur = bytearray(last)
    rows = []
    for y0, y1 in bands(h):
        ys = max(y0, 1)
        ye = h - 2 if h <= y1 + 2 else y1
        rows.append(list(range(ys, ye + 1)))
    xs, xe = 2, w - 3
    for step in range(max(len(r) for r in rows)):
        for br in rows:
            if step >= len(br):
                continue
            y = br[step]
            r, up, dn = y * w, (y - 1) * w, (y + 1) * w
            left_last, left_new = cur[r + xs - 1], new[r + xs - 1]
            for x in range(xs, xe + 1):
                o = r + x
                l_old, n = cur[o], new[o]
                c = (l_old ^ n) < 0x10 and (
                    (new[up + x] >> 4 != cur[up + x] >> 4) or (left_new >> 4 != left_last >> 4) or
                    (new[o + 1] >> 4 != cur[o + 1] >> 4) or (new[dn + x] >> 4 != cur[dn + x] >> 4))
                if c:
                    t = (n >> 4) << 1 | 1
                    idx[o] = (l_old >> 4) << 6 | t
                    cur[o] = (t << 3) & 0xff
                else:
                    idx[o] = (l_old >> 4) << 6 | (n >> 4) << 1
                    cur[o] = n
                left_last, left_new = l_old, n
    return idx, bytes(cur)


def _s16(v):
    v &= 0xffff
    return v - 0x10000 if v & 0x8000 else v


def _dither4_pass(img, x0, x1, y0, y1, buf, w=LW):
    """dithering_Y8_to_Y1 case 4 for rows y0..y1-1: Atkinson to 16 levels (v & 0xf0, clamped), error buffer
    row r at (r % 3) * L, pixel x at x0 + 1 + x (L = x1 - x0 + 17); no warm-up rows."""
    L = (x1 - x0) + 17
    for r in range(y0, y1):
        cur, nxt, nn = (r % 3) * L, ((r + 1) % 3) * L, ((r + 2) % 3) * L
        o = r * w
        for x in range(x0, x1 + 1):
            i = x0 + 1 + x
            v = _s16(buf[cur + i] + img[o + x])
            q = 0xf0 if v >= 0xff else 0 if v < 1 else v & 0xf0
            img[o + x] = q
            e = (v - q) >> 3
            buf[cur + i + 2] = _s16(buf[cur + i + 2] + e)
            buf[cur + i + 1] = _s16(buf[cur + i + 1] + e)
            buf[nxt + i + 1] = _s16(buf[nxt + i + 1] + e)
            buf[nxt + i - 1] = _s16(buf[nxt + i - 1] + e)
            buf[nxt + i] = _s16(buf[nxt + i] + e)
            buf[nn + i] = _s16(e)


def dither4(img, area=None, w=LW, h=LH):
    """Stock dither type 4 (Bigme HD) as do_effect_process runs it (always with its "full" flag): the dither area
    is the whole layer, so it takes the 4-thread path, but the threads read their rows and columns from the job's
    own rectangle (node + 0x30): bands [y0, y0+n/4), [.., y0+n/2), [.., y0+3n/4) of the area (n = its rows),
    and the main thread [3h/4 of the LAYER, y1]: for a partial area that ends above 3h/4 of the layer the last
    quarter stays undithered (capture g4p, byte-exact). Bands use zeroed buffers and no warm-up rows."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    n = abs(y1 - y0) + 1
    bands = [(y0, y0 + (n >> 2)), (y0 + (n >> 2), y0 + (n >> 1)), (y0 + (n >> 1), y0 + (n * 3 >> 2)),
             (h * 3 >> 2, y1 + 1)]
    for b0, b1 in bands:
        _dither4_pass(out, x0, x1, b0, b1, [0] * (3 * w + 48), w)
    return bytes(out)


def file_block(p, slot):
    """[(frames, [frame bytes])] of a file block, in temperature-range order."""
    w = A.parse(p)
    blk = [b for b in w["blocks"] if b["slot"] == slot]
    if not blk:
        raise ValueError("no block %s" % slot)
    return [(t["frames"], A.frames(p, t)) for t in blk[0]["tables"]]


def read_dump(data):
    """b6wftab dump -> {(mode, clean): block bytes}."""
    out, p = {}, 0
    while p + 16 <= len(data):
        magic, mode, clean, n = struct.unpack_from("<4sIII", data, p)
        if magic != b"B6WT":
            raise ValueError("bad record at %d" % p)
        out[(mode, clean)] = data[p + 16:p + 16 + n]
        p += 16 + n
    return out


def block_tables(b, fsize=1024):
    """Driver block (32 offsets, per offset u16 frames, u16, frames) -> [(header frames, [frame bytes])]."""
    out = []
    for o in struct.unpack_from("<32I", b, 0):
        if not o:
            break
        n = struct.unpack_from("<H", b, o)[0]
        out.append((n, [b[o + 4 + f * fsize:o + 4 + (f + 1) * fsize] for f in range(n)]))
    return out


def compare(built, ref, fsize):
    """(equal, differ) frame counts and header mismatches of built vs the driver block ref."""
    got = block_tables(ref, fsize)
    eq = df = hdr = 0
    for (hn, frames), (rn, rframes) in zip(built, got):
        hdr += hn != rn
        for f in range(min(hn, rn)):
            if frames[f] == rframes[f]:
                eq += 1
            else:
                df += 1
    return eq, df, hdr + abs(len(built) - len(got))


def read_layer(path):
    import eink_frames as EF
    if path.endswith(".pgm"):
        return EF.read_pgm(path)
    d = open(path, "rb").read()
    if len(d) != LW * LH:
        raise ValueError("%s: %d bytes, expected a %dx%d Y8 layer" % (path, len(d), LW, LH))
    return d



# ---- pre-processing before the index (dither_process / xrz_eink_regal_process)

def dither1(img, area=None, w=LW, h=LH):
    """Dither type 1: threshold, grey < 0xa0 -> 0, else 0xff (0 and 0xff unchanged)."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            v = out[y * w + x]
            if v not in (0, 0xff):
                out[y * w + x] = 0 if v < 0xa0 else 0xff
    return out


def _err_pass(img, hist, x0, x1, start, end, buf, quant, warm, w=LW):
    """dithering_Y8_to_Y1, the register-cached loops (type 3, type 3 / 8 with anti-flicker): rows start..end-1,
    3 warm-up rows before start when warm (error only); error buffer flat, row r at (r % 3) * L (L = x1 - x0 + 17),
    pixel x at x + 1, so the rows of a partial area overlap; the loop keeps the current and next pixel's error of
    this row and two of the next row in registers (matters only where the rows overlap). hist (anti-flicker):
    v = b/2 + err + b/4 + (hist + b)/8 and the output is also written to hist; else v = b + err."""
    L = (x1 - x0) + 17
    r = max(start - 3, 0) if warm else start
    while r < end:
        cur, nxt, nn = (r % 3) * L, ((r + 1) % 3) * L, ((r + 2) % 3) * L
        o = r * w
        c0, c1 = buf[cur + x0 + 1], buf[cur + x0 + 2]
        n_1, n0 = buf[nxt + x0], buf[nxt + x0 + 1]
        for k in range(x1 - x0 + 1):
            x = x0 + k
            b = img[o + x]
            m1, m2 = buf[cur + x0 + 3 + k], buf[nxt + x0 + 2 + k]
            if hist is not None:
                v = _s16((b >> 1) + c0 + (b >> 2) + ((hist[o + x] + b) >> 3))
            else:
                v = _s16(c0 + b)
            q = quant(v)
            if r >= start:
                img[o + x] = q
                if hist is not None:
                    hist[o + x] = q
            e = (v - q) >> 3
            c0, c1 = _s16(c1 + e), _s16(m1 + e)
            buf[cur + x0 + 2 + k] = c0
            buf[cur + x0 + 3 + k] = c1
            buf[nxt + x0 + k] = _s16(n_1 + e)
            n_1, n0 = _s16(n0 + e), _s16(m2 + e)
            buf[nxt + x0 + 1 + k] = n_1
            buf[nxt + x0 + 2 + k] = n0
            buf[nn + x0 + 1 + k] = _s16(e)
        r += 1


def _mem_pass(img, x0, x1, start, end, buf, quant, w=LW):
    """dithering_Y8_to_Y1 cases 4 / 7 / 8 without anti-flicker: rows start..end-1, no warm-up, every error read
    from memory, pixel x at x0 + 1 + x (as _dither4_pass)."""
    L = (x1 - x0) + 17
    for r in range(start, end):
        cur, nxt, nn = (r % 3) * L, ((r + 1) % 3) * L, ((r + 2) % 3) * L
        o = r * w
        for x in range(x0, x1 + 1):
            i = x0 + 1 + x
            v = _s16(buf[cur + i] + img[o + x])
            q = quant(v)
            img[o + x] = q
            e = _s16((v - q) >> 3)
            buf[cur + i + 2] = _s16(buf[cur + i + 2] + e)
            buf[cur + i + 1] = _s16(buf[cur + i + 1] + e)
            buf[nxt + i + 1] = _s16(buf[nxt + i + 1] + e)
            buf[nxt + i - 1] = _s16(buf[nxt + i - 1] + e)
            buf[nxt + i] = _s16(buf[nxt + i] + e)
            buf[nn + i] = e


def _q3(v):
    return 0xf0 if v > 0x95 else 0


def _q7(v):
    return 0xf0 if v >= 0xff else 0 if v < 1 else (v >> 6) * 80   # 4 levels: table {0, 10, 20, 30} << 3


def _q8(v):
    return (0x70 if v < 0x9a else 0xf0) if v > 0x66 else 0  # 3 levels (DU3)


def _bands4(y0, y1):
    n = y1 - y0 + 1
    return [(y0, y0 + n // 4), (y0 + n // 4, y0 + n // 2), (y0 + n // 2, y0 + n * 3 // 4), (y0 + n * 3 // 4, y1 + 1)]


def _thread_dither(img, hist, area, quant, warm, w=LW, h=LH):
    """dither_process for types 3 / 8: the whole layer in 4 threads (each band with a zeroed buffer; type 3's
    warm-up reads the band above before that band is written: bands bottom-up), any other area in one call that
    gets y1 as its EXCLUSIVE end: the area's last row stays undithered (captures g3p, af3 rows)."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    if (x0, y0, x1, y1) == (0, 0, w - 1, h - 1):
        for b0, b1 in reversed(_bands4(y0, y1)):
            _err_pass(out, hist, x0, x1, b0, b1, [0] * (3 * w + 48), quant, warm, w)
    else:
        _err_pass(out, hist, x0, x1, y0, y1, [0] * (3 * w + 48), quant, warm, w)
    return out


def dither3(img, area=None, hist=None, w=LW, h=LH):
    """Stock dither type 3 (Atkinson-like, 2 levels). hist = the driver's anti-flicker history (bytearray w*h, zero
    at boot, updated in place) selects the anti-flicker variant (eink_debug/anti_flicker = 1: Default and Video).
    Verified byte-exact: whole layer with and without anti-flicker, partial area without (capture g3p).
    Partial area WITH anti-flicker: not reproduced (capture af3 matches 80 %)."""
    return _thread_dither(img, hist, area, _q3, True, w, h)


def dither7(img, area=None, w=LW, h=LH):
    """Stock dither type 7 (4 levels 0/0x50/0xa0/0xf0, Atkinson-like): one call for any area (no thread split),
    y1 exclusive, so even a whole-layer update leaves the last row undithered (captures g7.*, byte-exact)."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    _mem_pass(out, x0, x1, y0, y1, [0] * (3 * w + 48), _q7, w)
    return out


def dither8(img, area=None, hist=None, w=LW, h=LH):
    """Stock dither type 8 (3 levels 0/0x70/0xf0, DU3): as type 3 without warm-up rows; plain: memory loop with
    pixel x at x0 + 1 + x; anti-flicker: the register loop. Verified on whole-layer captures (g8.*, af4)."""
    if hist is not None:
        return _thread_dither(img, hist, area, _q8, False, w, h)
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    if (x0, y0, x1, y1) == (0, 0, w - 1, h - 1):
        for b0, b1 in _bands4(y0, y1):
            _mem_pass(out, x0, x1, b0, b1, [0] * (3 * w + 48), _q8, w)
    else:
        _mem_pass(out, x0, x1, y0, y1, [0] * (3 * w + 48), _q8, w)
    return out


def dither2(img, area, dmap, w=LW, h=LH):
    """Stock dither type 2: ordered dither on the 512 x 512 threshold map in the stock kernel's data (dmap, not in
    git: tools/b6_dither2.py extracts it); v -> v + 8 (0x80..0xf7) / v - 8 (9..0x7e); 0x10..0xf0: 0xff if
    map[y & 511][x & 511] <= v else 0; outside that range v & 0xf0. Rows y0..y1 inclusive (captures g2.*)."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, w - 1, h - 1)
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            v = out[y * w + x]
            u = v + 8 if 0x80 <= v < 0xf8 else v - 8 if 9 <= v <= 0x7e else v
            out[y * w + x] = (0xff if dmap[(y & 511) * 512 + (x & 511)] <= u else 0) if 0x10 <= u <= 0xf0 else u & 0xf0
    return out


def dither(t, img, area=None, hist=None, dmap=None, w=LW, h=LH):
    """dither_process(t) on a layer image: 0, 5, 6 (gray panel) no change; hist only for 3 and 8 (anti-flicker)."""
    if t == 1:
        return dither1(img, area, w, h)
    if t == 2:
        return dither2(img, area, dmap, w, h)
    if t == 3:
        return dither3(img, area, hist, w, h)
    if t == 4:
        return bytearray(dither4(img, area, w, h))
    if t == 7:
        return dither7(img, area, w, h)
    if t == 8:
        return dither8(img, area, hist, w, h)
    return bytearray(img)


def regal(new, last, w=LW, h=LH):
    """xrz_eink_regal_process (Comic, mode 0x40) on the B6 (eink_process_neon): for pixels white (>= 0xe8) in both
    the last and the new image, rows 1..h-2, columns 1..w-2: if more than 2 of the 4 directions have a dark
    (< 0xe8) neighbour in the last or the new image -> 0xe8; else if no new-image neighbour is dark but a
    last-image neighbour is -> 0xf8. Dark pixels in the new image never change, so the in-place order does not
    matter. Returns the processed new image."""
    T = 0xe8
    out = bytearray(new)
    for y in range(1, h - 1):
        o = y * w
        for x in range(1, w - 1):
            p = o + x
            if new[p] < T or last[p] < T:
                continue
            nd = [new[p - w] < T, new[p - 1] < T, new[p + 1] < T, new[p + w] < T]
            ld = [last[p - w] < T, last[p - 1] < T, last[p + 1] < T, last[p + w] < T]
            if sum(a or b for a, b in zip(nd, ld)) > 2:
                out[p] = 0xe8
            elif not any(nd) and any(ld):
                out[p] = 0xf8
    return out


# ---- clean (multi-pass) paths: Video = mode 0x11 sw_xrapid_4bit_af, Default = mode 2 sw_calc_clean_du_slow_5bit.
# Mirrors of mainline/eink/eink_stock.c (the C is checked against b6idxsnap snapshots; these against the C).

DC_THRESHOLD = 100      # dc_threadhold of the stock driver
XRAPID_CODES = (0xf0, 0x0f, 0x3f, 0xf3, 0x8f, 0xf4)            # struct eink_xrapid_q order
DU5_CODES = (0x3c0, 0x1e, 0x15e, 0x280, 0x21e, 0x1c0)           # struct eink_du5_q order


def net_q(frames, code):
    """get_valid_Q_from_index: +1 per frame driving towards black (1), -1 towards white (2)."""
    return sum({1: 1, 2: -1}.get(f[code], 0) for f in frames)


def _s8(v):
    v &= 0xff
    return v - 0x100 if v & 0x80 else v


def xrapid4(new, last, prev, code, st, ring, w, h, x0, y0, x1, y1, af, pause, thr, q):
    """One band of sw_xrapid_4bit_af (af=1) / sw_xrapid_4bit (af=0); bytearrays updated in place.
    q = dict code -> net drive for XRAPID_CODES. ring: list of 3 * (w + 16) ints, kept per band between calls."""
    L = w + 16
    x0 = 2 if x0 < 3 else x0
    x1 = w - 3 if w <= x1 + 3 else x1
    y0 = 1 if y0 == 0 else y0
    ys = y0 - 3 if y0 > 3 else y0
    y1 = h - 2 if h <= y1 + 2 else y1
    for k in range(2 * L):
        ring[k] = 0
    clean = (0xf2, 0x2f)
    for y in range(ys, y1 + 1):
        cb, nb, mb = (y % 3) * L, ((y + 1) % 3) * L, ((y + 2) % 3) * L
        c0, c1 = ring[cb + x0 + 1], ring[cb + x0 + 2]
        for x in range(x0, x1 + 1):
            i, p = x + 1, y * w + x
            n = new[p]
            v = _s16((n >> 1) + c0 + (n >> 2) + ((last[p] + n) >> 3)) if af else _s16(n + c0)
            out = 0xf0 if v > 0x95 else 0
            e = _s16(v - out) >> 3
            c0, c1 = _s16(c1 + e), _s16(ring[cb + i + 2] + e)
            for k in (nb + i - 1, nb + i, nb + i + 1):
                ring[k] = _s16(ring[k] + e)
            ring[mb + i] = e
            if y < y0:
                continue
            s = 4 * p
            c = last[p] | (0xf if out else 0)
            S = prev[p]
            nbr = (prev[p - 1], prev[p + 1], prev[p - w], prev[p + w])
            last[p] = out
            if pause:
                st[s + 2] = 0
            c43, acc, add = _s8(st[s + 2]), _s8(st[s]), None
            if c == 0:
                if thr < acc:
                    o = 0
                elif S == 0xf2:
                    o, add = 0xf1, q[0xf3]
                elif S == 0xf0:
                    if st[s + 3] & 0xf == 0:
                        o = 0xf2
                    else:
                        o = 0xf0
                        st[s + 3] = (st[s + 3] & 0xf0) | ((st[s + 3] - 1) & 0xf)
                    add = q[0xf3]
                elif any(t in clean for t in nbr):
                    o, add = 0xf4, q[0xf4]
                else:
                    o = 0
            elif c == 0x0f:
                b = st[s + 3]
                st[s + 3] = (b & 0xf) | 0x10
                b &= 0xf
                if acc < -thr:
                    o = 0xff
                elif acc < thr:
                    if S == 0xf0:
                        o = 0x2f
                        st[s + 3] = b
                    else:
                        o = 0x0f
                    add = q[0x0f]
                else:
                    st[s + 3] = b | 0xc0
                    o, add = 0x0f, (-20 if c43 < 11 else q[0x0f])
            elif c == 0xf0:
                b = st[s + 3] & 0xf0
                st[s + 3] = b | 1
                if thr < acc:
                    o = 0
                elif -thr < acc:
                    if S == 0x0f:
                        o = 0xf2
                        st[s + 3] = b
                    else:
                        o = 0xf0
                    add = q[0xf0]
                else:
                    st[s + 3] = b | 0xc
                    o, add = 0xf0, (20 if c43 < 11 else q[0xf0])
            else:
                if acc < -thr:
                    o = 0xff
                elif S == 0x2f:
                    o, add = 0x1f, q[0x3f]
                elif S == 0x0f:
                    if st[s + 3] < 0x10:
                        o = 0x2f
                    else:
                        o = 0x0f
                        st[s + 3] -= 0x10
                    add = q[0x3f]
                elif any(t in clean for t in nbr):
                    o, add = 0x8f, q[0x8f]
                else:
                    o = 0xff
            if add is not None:
                st[s] = (acc + add) & 0xff
            hi, lo = o >> 4, o & 0xf
            d = _s8(st[s + 1])
            if lo < hi:
                if d < 0:
                    st[s + 1], st[s + 2] = 1, (c43 + 1) & 0xff
                else:
                    st[s + 1] = (d + 1) & 0xff
            elif hi < lo:
                if d > 0:
                    st[s + 1], st[s + 2] = 0xff, (c43 + 1) & 0xff
                else:
                    st[s + 1] = (d - 1) & 0xff
            code[p] = o


def du_slow5(new, last, prev, code, st, w, h, x0, y0, x1, y1, thr, q):
    """One band of sw_calc_clean_du_slow_5bit (prev, code: lists of u16); q = dict code -> net drive (DU5_CODES)."""
    x0 = 2 if x0 < 3 else x0
    x1 = w - 3 if w <= x1 + 3 else x1
    y0 = 1 if y0 == 0 else y0
    y1 = h - 2 if h <= y1 + 2 else y1
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            p = y * w + x
            n = new[p]
            c = (n >> 3 & 0x1e) | (last[p] >> 4) << 6
            S, s = prev[p], 4 * p
            nbr = (prev[p - 1], prev[p + 1], prev[p - w], prev[p + w])
            acc = _s8(st[s])
            last[p] = n
            if c == 0:
                if acc <= thr:
                    if S == 0x3c0:
                        st[s], c = (acc + q[0x280]) & 0xff, 0x280
                    elif any(t in (0x3c0, 0x1e) for t in nbr):
                        st[s], c = (acc + q[0x1c0]) & 0xff, 0x1c0
            elif c == 0x1e:
                if acc < -thr:
                    c = 0x3de
                else:
                    st[s] = 0 if acc >= thr else (acc + q[0x1e]) & 0xff
            elif c == 0x3c0:
                if acc > thr:
                    c = 0
                else:
                    st[s] = ((0 if acc <= -thr else acc) + q[0x3c0]) & 0xff
            elif c == 0x3de and acc >= -thr:
                if S == 0x1e:
                    st[s], c = (acc + q[0x15e]) & 0xff, 0x15e
                elif any(t in (0x1e, 0x3c0) for t in nbr):
                    st[s], c = (acc + q[0x21e]) & 0xff, 0x21e
            code[p] = c


def clean_bands(h=LH):
    """Row bands of sw_calc_clean_mode_mp, in the order that models the parallel threads: each band's 3 warm-up
    rows read the band above's "last" before that band rewrites it (they run at the start, the band above reaches
    those rows at its end), so the bands run bottom-up."""
    return list(reversed(bands(h)))


SNAP_PARTS = ("idx", "last", "new", "s16", "s4")


def read_snaps(data):
    """kmod/b6idxsnap 'snaps' -> [dict(pass, mode, clean, af, cur, area, w, h, idx, last, new, s16, s4)]."""
    out, p = [], 0
    while p + 68 <= len(data):
        h = struct.unpack_from("<4s16I", data, p)
        if h[0] != b"B6IX":
            raise ValueError("bad snapshot header at %d" % p)
        p += 68
        s = dict(zip(("pass", "mode", "clean", "af", "cur"), h[1:6]), area=h[6:10], w=h[10], h=h[11])
        for name, size in zip(SNAP_PARTS, h[12:17]):
            s[name] = data[p:p + size]
            p += size
        out.append(s)
    return out


def model_index(path, last, new, prev_idx=None):
    if path == "hd":
        return hd_index(last, new, prev_idx)
    if path == "plain":
        return [((l >> 3) << 5) | (n >> 3) for l, n in zip(last, new)], bytes(n & 0xf0 for n in new)
    raise ValueError("unknown path %s" % path)


def cmd_verify(a):
    """Compare a b6trace capture with the model at the level of per-pixel drive sequences."""
    import b6trace_check as C
    import eink_frames as EF
    d = read_dump(open(a.dump, "rb").read())
    hdr, frames = block_tables(d[(a.mode, a.clean)])[a.temp_index]
    tab = frames[:hdr]
    cap = [f for f in C.read_frames(open(a.frames, "rb").read())][a.first:]
    upd = [f["data"] for f in cap if f["kind"] == 0][:a.count or None]
    print("capture: %d drive frames; table (%#x, clean %d, range %d): %d frames" % (len(upd), a.mode, a.clean,
                                                                                  a.temp_index, hdr))
    if len(upd) < hdr:
        return 1
    upd = upd[:hdr]
    got, _, unknown = EF.reconstruct(upd, tab)
    idx, _ = model_index(a.path, read_layer(a.old), read_layer(a.new))
    seq2idx = {}
    for i in range(1024):
        seq2idx.setdefault(bytes(f[i] for f in tab), i)
    cls = [seq2idx[bytes(f[i] for f in tab)] for i in range(1024)]
    bad = [p for p in range(LW * LH) if cls[idx[p]] != got[p]]
    print("%d pixels with a sequence not in the table; %d of %d pixels differ from the model" % (unknown, len(bad),
                                                                                                LW * LH))
    if bad:
        ys = sorted({p // LW for p in bad})
        xs = sorted({p % LW for p in bad})
        print("  rows %s%s; columns %s%s" % (ys[:12], " ..." if len(ys) > 12 else "", xs[:12],
                                             " ..." if len(xs) > 12 else ""))
        for p in bad[:a.show]:
            print("  (%d,%d) model %d->%d, capture %d->%d" % (p % LW, p // LW, cls[idx[p]] >> 5, cls[idx[p]] & 31,
                                                            got[p] >> 5, got[p] & 31))
    return 0 if not bad and not unknown else 1


def snap_q(dump, mode, ti):
    """Net drives the per-pixel path reads (get_valid_Q_from_index on the clean table of mode at range ti)."""
    if mode == 0x11:
        frames = block_tables(dump[(0x11, 1)], 256)[ti][1]
        return {c: net_q(frames, c) for c in XRAPID_CODES}
    if mode == 2:
        frames = block_tables(dump[(2, 1)], 1024)[ti][1]
        return {c: net_q(frames, c) for c in DU5_CODES}
    raise ValueError("no clean per-pixel model for mode 0x%x" % mode)


def snap_pass(prev_snap, snap, before_prev, q, rings, w=LW, h=LH, thr=DC_THRESHOLD, pause=0):
    """Run one pass from the state after prev_snap; returns (code, last, st) as bytearrays / u16 list."""
    new, last, st = snap["new"], bytearray(prev_snap["last"]), bytearray(prev_snap["s4"])
    if snap["mode"] == 0x11:
        prev = prev_snap["idx"][:w * h]
        code = bytearray(before_prev["idx"][:w * h]) if before_prev else bytearray(w * h)
        for k, (y0, y1) in zip(range(5, -1, -1), clean_bands(h)):
            xrapid4(new, last, prev, code, st, rings[k], w, h, 0, y0, w - 1, y1, snap["af"], pause, thr, q)
    else:
        prev = list(struct.unpack("<%dH" % (w * h), prev_snap["idx"]))
        code = list(struct.unpack("<%dH" % (w * h), before_prev["idx"])) if before_prev else [0] * (w * h)
        for y0, y1 in bands(h):
            du_slow5(new, last, prev, code, st, w, h, 0, y0, w - 1, y1, thr, q)
    return code, last, st


def snap_diff(snap, code, last, st, w=LW, h=LH):
    """Interior pixels (rows 1..h-2, columns 2..w-3, the per-pixel loops' range) whose code, last or state differ."""
    if snap["mode"] == 0x11:
        ref = snap["idx"][:w * h]
    else:
        ref = struct.unpack("<%dH" % (w * h), snap["idx"])
    bad = 0
    for y in range(1, h - 1):
        for x in range(2, w - 2):
            p = y * w + x
            bad += (code[p] != ref[p] or last[p] != snap["last"][p] or st[4 * p:4 * p + 4] != snap["s4"][4 * p:4 * p + 4])
    return bad


def cmd_snapcheck(a):
    dump = read_dump(open(a.dump, "rb").read())
    snaps = read_snaps(open(a.snaps, "rb").read())
    if len(snaps) < 2:
        print("need at least 2 snapshots")
        return 1
    q = snap_q(dump, snaps[-1]["mode"], a.temp_index)
    rings = [[0] * (3 * (LW + 16)) for _ in range(6)]
    worst = 0
    for i in range(1, len(snaps)):
        code, last, st = snap_pass(snaps[i - 1], snaps[i], snaps[i - 2] if i >= 2 else None, q, rings)
        bad = snap_diff(snaps[i], code, last, st)
        print("pass %d (mode 0x%x af %d): %d interior pixels differ" % (snaps[i]["pass"], snaps[i]["mode"],
                                                                      snaps[i]["af"], bad))
        if i > a.settle:
            worst = max(worst, bad)
    return 1 if worst else 0


# b6idxsnap captures of the dither types (work/device/2026-12-13_all2snap, all2.sh): (snap, type, input image,
# history: None, or the snaps whose outputs make up the anti-flicker history in order)
DITHER_CAPTURES = (("g1.1", 1, "A", None), ("g2.1", 2, "A", None), ("g2.2", 2, "B", None), ("g3.1", 3, "A", None),
                   ("g4.1", 4, "A", None), ("g7.1", 7, "A", None), ("g7.2", 7, "B", None), ("g8.1", 8, "A", None),
                   ("g8.2", 8, "B", None), ("g3p", 3, "A", None), ("g4p", 4, "B", None),
                   ("af2", 3, "A", ("af1",)), ("af4", 8, "A", ("af2", "af3")))


def dither_check(snapdir, imgdir, dmap, names=None):
    """[(name, mismatching pixels inside the update area, pixels)]: model vs the dithered image the stock driver
    indexed (b6idxsnap 'new', compared at 4 bits as the index uses it). An anti-flicker history = the outputs of
    the listed earlier full or partial captures (each one wrote its own output into the history)."""
    imgs = {k: open(os.path.join(imgdir, k + ".y8"), "rb").read() for k in "AB"}
    out = []
    for name, t, src, hist_from in DITHER_CAPTURES:
        if names and name not in names:
            continue
        snap = read_snaps(open(os.path.join(snapdir, "snaps." + name), "rb").read())[0]
        hist = None
        if hist_from:
            hist = bytearray(LW * LH)
            for hn in hist_from:
                hs = read_snaps(open(os.path.join(snapdir, "snaps." + hn), "rb").read())[0]
                x0, y0, x1, y1 = hs["area"]
                full = (x0, y0, x1, y1) == (0, 0, LW - 1, LH - 1)
                for y in range(y0, y1 + 1 if full else y1):
                    hist[y * LW + x0:y * LW + x1 + 1] = hs["new"][y * LW + x0:y * LW + x1 + 1]
        area = tuple(snap["area"])
        got = dither(t, imgs[src], area, hist, dmap)
        x0, y0, x1, y1 = area
        bad = sum(1 for y in range(y0, y1 + 1) for x in range(x0, x1 + 1)
                  if got[y * LW + x] & 0xf0 != snap["new"][y * LW + x] & 0xf0)
        out.append((name, bad, (x1 - x0 + 1) * (y1 - y0 + 1)))
    return out


def cmd_dithercheck(a):
    dmap = open(a.map, "rb").read() if a.map else None
    res = dither_check(a.snapdir, a.imgdir, dmap, a.names)
    for name, bad, n in res:
        print("%-5s %s %d of %d pixels differ" % (name, "ok  " if not bad else "FAIL", bad, n))
    return 1 if any(b for _, b, _ in res) else 0


def cmd_tables(a):
    key = open(a.key_file, "rb").read() if a.key_file else None
    p = A.load(open(a.wf, "rb").read(), key)
    du, gc16 = file_block(p, "DU"), file_block(p, "GC16")
    d = read_dump(open(a.dump, "rb").read())
    checks = [("file DU = driver mode 2", du, d[(2, 0)], 1024),
              ("file GC16 = driver mode 4", gc16, d[(4, 0)], 1024),
              ("A2 auto clean (0x10, clean)", auto_clean(du, 0x10), d[(0x10, 1)], 1024),
              ("DU auto clean (2, clean)", auto_clean(du, 2), d[(2, 1)], 1024),
              ("A2 auto clean 4 bit (0x11)", auto_clean_4bit(du, 0x11), d[(0x11, 0)], 256),
              ("DU auto clean 4 bit (3)", auto_clean_4bit(du, 3), d[(3, 0)], 256),
              ("DU3 (0x90, clean)", du3(du), d[(0x90, 1)], 1024),
              ("GLX16 (0x21)", glx16(gc16), d[(0x21, 0)], 1024)]
    bad = 0
    for name, built, ref, fs in checks:
        eq, df, hdr = compare(built, ref, fs)
        ok = df == 0 and hdr == 0 and eq > 0
        bad += not ok
        print("%-30s %s  frames equal %d, differ %d, header mismatches %d" % (name, "ok  " if ok else "FAIL", eq,
                                                                              df, hdr))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("tables")
    t.add_argument("dump")
    t.add_argument("--wf", required=True)
    t.add_argument("--key-file")
    t.set_defaults(fn=cmd_tables)
    v = sub.add_parser("verify")
    v.add_argument("frames")
    v.add_argument("--dump", required=True)
    v.add_argument("--mode", type=lambda x: int(x, 0), required=True)
    v.add_argument("--clean", type=int, default=0)
    v.add_argument("--temp-index", type=int, required=True)
    v.add_argument("--old", required=True)
    v.add_argument("--new", required=True)
    v.add_argument("--path", default="plain", choices=("plain", "hd"))
    v.add_argument("--first", type=int, default=0)
    v.add_argument("--count", type=int, default=0)
    v.add_argument("--show", type=int, default=10)
    v.set_defaults(fn=cmd_verify)
    c = sub.add_parser("snapcheck")
    c.add_argument("snaps")
    c.add_argument("--dump", required=True)
    c.add_argument("--temp-index", type=int, required=True)
    c.add_argument("--settle", type=int, default=0,
                   help="passes whose differences are not counted (Video: the error rings left by passes before "
                        "the capture are unknown; they wash out within a few passes)")
    c.set_defaults(fn=cmd_snapcheck)
    c = sub.add_parser("dithercheck", help="dither models vs b6idxsnap captures (all2.sh)")
    c.add_argument("snapdir")
    c.add_argument("imgdir", help="directory with the input images A.y8, B.y8")
    c.add_argument("--map", help="type-2 threshold map (tools/b6_dither2.py)")
    c.add_argument("names", nargs="*")
    c.set_defaults(fn=cmd_dithercheck)
    a = ap.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
