#!/usr/bin/env python3
"""Reference frame generator for the B6 e-ink panel: builds the 432x1089 RGB888 DSI frames the stock driver sends
for one update, from the per-pixel index map and a waveform table (docs/eink-driver.md "Output path to the panel",
"Observed on the device"). Python stdlib only. Reference for an own driver; it does not talk to the device.

Model (stock driver, disassembly + trace 2026-12-08):
  index  = (last >> 3) << 5 | (new >> 3)   per pixel, u16, layer order (1448 x 1072, row = DSI line)
  last'  = new & 0xf0                       (the driver remembers 16 levels)
  frame f: drive = table[f][index] (0 none, 1 black, 2 white); 4 px per clock in byte 1, MSB first, clocks
           lsl+lbl .. +368 of data line y; the decoder reads 1472 px per row at stride 1448, so the 24 px after
           the row are the next row's first 24 (last row: memory after the buffer; zeros here, outside the
           data-enable window); byte 2 = control template; byte 0 = 0.
  update area (left, top, right, bottom, inclusive, layer coordinates): x aligned to 8 (`align_area`:
           left & ~7, right | 7); pixels outside get drive 0 (frame buffers are cleared at power off); the 24 px
           overrun only happens when the aligned area reaches the right edge (partial updates: pad clocks 0,
           trace 2026-12-08).
  after the last frame: one idle frame (all zero).

Stock dither type 3 (`dithering_Y8_to_Y1`, anti_flicker 0; disassembly + trace 2026-12-13, byte-exact against three
full-screen A2 updates): DU/A2 updates with dither 3 (A2's default) are dithered to black/white in place, in layer
order, before the index: per pixel v = pixel + err (int16), white (stored as 240) if v >= 150 else 0, e = (v - out) >> 3
(arithmetic) added to x+1, x+2 of the row, x-1, x, x+1 of the next row and stored into x of the row after (Atkinson).
Error buffer: one flat int16 array of 3*1448+48 entries, row r at (r % 3) * L with L = (x1 - x0) + 17, pixel x at
x + 1 (absolute x: rows overlap for x0 > 16, as the driver does). Full-screen updates run in four row bands
[y0, y0+h/4), [.., y0+h/2), [.., y0+3h/4), [.., y1] (one thread each, own zeroed buffer); every pass starts 3 rows
early (warm-up: error only, pixels unchanged). The driver's seam pass (`err_dither_final`) does not reach the frames.
Other areas: one pass. Not modelled: anti_flicker (blends a second image), the driver's dither history
(`need_dither_again`: later updates covering a dithered area are dithered again), partial A2 (took 29 frames).

Usage:
  eink_frames.py verify FRAMES WAVEFORM --slot GC16 --temp-index 8 [--first N] [--count N] [--png OUT.png]
      Decode the drive sequences of a b6trace capture (FRAMES from tools/b6trace_check.py's input) to per-pixel
      index classes through the waveform table, regenerate the frames with this model, compare byte for byte.
      --png writes the reconstructed new image (rotated to the portrait screen) for a visual check.
      --old A.pgm --new B.pgm: build from known images instead (independent check of the grey conversion);
      the last row's 6 pad clocks are excluded (memory after the index buffer). --dither3: apply the stock
      dither type 3 to --new first (DU/A2 with dither 3).
  eink_frames.py build WAVEFORM OLD.pgm NEW.pgm --slot GC16 --temp-index 8 -o OUT
      Frames for one full update (PGM: 1448x1072 layer, or 1072x1448 portrait screen, rotated like einkd);
      OUT has the b6trace format (B6FR headers), so b6trace_check.py reads it.
  eink_frames.py template -o OUT
      One raw DSI frame (432*1089*3 bytes, no header) with the control-line template and drive 0 everywhere:
      what every pixel outside an update area gets (mainline M4-2, rails off: `b6kms HOLD OUT`).
  eink_frames.py square --area L,T,R,B --drive 1|2 -o OUT
      One raw DSI frame: drive 1 (black) or 2 (white) in every pixel of the update area (layer coordinates,
      aligned like the driver), drive 0 elsewhere, pad clocks 0 (partial update), control template. The frame
      of one DU frame step for a uniform square (mainline M4-4).
  eink_frames.py du-seq WAVEFORM -o OUT
      DU drive sequences for white->black (index 30<<5|0) and black->white (0<<5|31) for every temperature
      index, plus the temperature breakpoints: the client picks the row for the measured temperature.
  eink_frames.py raw WAVEFORM --slot S --temp-index N --old IMG --new IMG -o OUT [--manifest M --name X
                    --kind fixed|temp]
      All waveform frames of one full-screen update, concatenated raw (no headers, no idle frame: the player adds
      it). IMG = white, black, ramp16 (16 grey bands across the portrait screen, black left) or a PGM.
      --manifest appends "NAME KIND RANGE FRAMES FNV64" for the device player (mainline M4-5, b6play).
Frames and images built from device captures are panel data: keep them in work/.
"""
import argparse
import os
import struct
import sys
import zlib
from array import array

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import awf_dump as A  # noqa: E402
import b6trace_check as C  # noqa: E402

LW, LH = 1448, 1072            # driver layer (landscape); row = DSI line, column = pixel along the line
READ_W = 1472                  # pixels the decoder emits per line (368 clocks)


def _s16(v):
    v &= 0xffff
    return v - 0x10000 if v & 0x8000 else v


def _dither3_pass(img, x0, x1, start, end, buf):
    L = (x1 - x0) + 17
    r = max(start - 3, 0)
    while r < end:
        cur, nxt, nn = (r % 3) * L, ((r + 1) % 3) * L, ((r + 2) % 3) * L
        o = r * LW
        for x in range(x0, x1 + 1):
            i = x + 1
            v = _s16(buf[cur + i] + img[o + x])
            q = 240 if v >= 150 else 0
            if r >= start:
                img[o + x] = q
            e = (v - q) >> 3
            buf[cur + i + 1] = _s16(buf[cur + i + 1] + e)
            buf[cur + i + 2] = _s16(buf[cur + i + 2] + e)
            buf[nxt + i - 1] = _s16(buf[nxt + i - 1] + e)
            buf[nxt + i] = _s16(buf[nxt + i] + e)
            buf[nxt + i + 1] = _s16(buf[nxt + i + 1] + e)
            buf[nn + i] = e
        r += 1


def dither3(img, area=None):
    """Stock dither type 3 (module docstring) of a layer image (LW x LH bytes) over area (inclusive, unaligned, as
    the update's area); returns a new bytearray."""
    out = bytearray(img)
    x0, y0, x1, y1 = area if area is not None else (0, 0, LW - 1, LH - 1)
    if (x0, y0, x1, y1) == (0, 0, LW - 1, LH - 1):
        h = y1 - y0 + 1
        b = [y0, y0 + h // 4, y0 + h // 2, y0 + h * 3 // 4, y1 + 1]
        for k in (3, 2, 1, 0):         # each band's warm-up reads the band above before that band is written
            _dither3_pass(out, x0, x1, b[k], b[k + 1], [0] * (3 * LW + 48))
    else:
        _dither3_pass(out, x0, x1, y0, y1 + 1, [0] * (3 * LW + 48))
    return out


def table(wf, slot, temp_index):
    w = A.parse(wf)
    blk = [b for b in w["blocks"] if b["slot"] == slot]
    if not blk:
        raise ValueError("no waveform block %s" % slot)
    tabs = [t for t in blk[0]["tables"] if t["temp_index"] == temp_index]
    if not tabs:
        raise ValueError("%s has no table for temperature index %d" % (slot, temp_index))
    return A.frames(wf, tabs[0])


def temp_index(temps, t):
    """Range of temperature t: breakpoint i < t <= breakpoint i+1 (trace 2026-12-08: 27 °C on both sensors used
    index 8 = 24..27; strong evidence, the lower end is not observed)."""
    i = 0
    while i + 1 < len(temps) and temps[i + 1] < t:
        i += 1
    return min(i, 13)


def index_map(last, new):
    """Per-pixel indices (array of u16) and the driver's new "last" image, from two 8-bit layer images."""
    idx = array("H", (((l >> 3) << 5) | (n >> 3) for l, n in zip(last, new)))
    return idx, bytes(n & 0xf0 for n in new)


_TMPL = None


def template():
    global _TMPL
    if _TMPL is None:
        _TMPL = C.template()
    return _TMPL


def align(area):
    l, t, r, b = area
    return l & ~7, t, min(r | 7, LW - 1), b


def frame(tab_f, idx, tail=None, area=None):
    """One DSI frame (432*1089*3 bytes) for waveform frame tab_f (1024 drive values) and index map idx;
    area = update area (layer coordinates, inclusive) or None for the full screen."""
    ltl, ftl = C.dims()
    x0, _, y0, y1 = C.drive_window()
    drv = bytes(map(tab_f.__getitem__, idx))                 # one drive value per layer pixel
    full_width = True
    if area is not None:
        l, t, r, b = align(area)
        full_width = l == 0 and r == LW - 1
        if (l, t, r, b) != (0, 0, LW - 1, LH - 1):
            m = bytearray(LW * LH)
            for y in range(max(t, 0), min(b, LH - 1) + 1):
                m[y * LW + l:y * LW + r + 1] = drv[y * LW + l:y * LW + r + 1]
            drv = bytes(m)
    drv += bytes(tab_f[i] for i in tail) if tail is not None else bytes(READ_W - LW)
    plane = bytearray(ltl * ftl)
    sh = [bytes(v << s for v in range(4)) + bytes(252) for s in (6, 4, 2, 0)]
    for y in range(LH):
        row = drv[y * LW:y * LW + READ_W] if full_width else drv[y * LW:(y + 1) * LW]
        if len(row) < READ_W:
            row += bytes(READ_W - len(row))
        a = int.from_bytes(row[0::4].translate(sh[0]), "big") | int.from_bytes(row[1::4].translate(sh[1]), "big") | \
            int.from_bytes(row[2::4].translate(sh[2]), "big") | int.from_bytes(row[3::4].translate(sh[3]), "big")
        o = (y0 + y) * ltl + x0
        plane[o:o + READ_W // 4] = a.to_bytes(READ_W // 4, "big")
    out = bytearray(ltl * ftl * 3)
    out[1::3] = plane
    out[2::3] = template()
    return bytes(out)


def update(tab, idx, tail=None, area=None):
    """All frames of one update plus the idle frame: list of (kind, bytes)."""
    fr = [(0, frame(tab[f], idx, tail, area)) for f in range(len(tab))]
    fr.append((1, bytes(len(fr[0][1]))))
    return fr


def template_frame():
    """Raw frame: byte 0 = 0, byte 1 (drive) = 0, byte 2 = control template."""
    ltl, ftl = C.dims()
    out = bytearray(ltl * ftl * 3)
    out[2::3] = template()
    return bytes(out)


W2B = (30 << 5) | 0          # index white (last 0xf0 -> 30) -> black
B2W = (0 << 5) | 31          # index black -> white
SQUARE_IDLE = (30 << 5) | 31  # white -> white, drive 0 in DU


def square_frame(area, drive):
    """Raw DSI frame with drive (1 or 2) in the aligned update area, 0 elsewhere: frame() with an index map
    that gives the area one transition and a one-entry table."""
    if drive not in (1, 2):
        raise ValueError("drive must be 1 or 2")
    if not (0 <= area[0] <= area[2] < LW and 0 <= area[1] <= area[3] < LH):
        raise ValueError("area outside the layer")
    l, t, r, b = align(area)
    idx = array("H", [SQUARE_IDLE]) * (LW * LH)
    for y in range(t, b + 1):
        idx[y * LW + l:y * LW + r + 1] = array("H", [W2B]) * (r - l + 1)
    tab_f = [0] * 1024
    tab_f[W2B] = drive
    return frame(tab_f, idx, area=area)


def du_sequences(wf):
    """[(temp_index, w2b, b2w)] as strings of drive digits, and the temperature breakpoints."""
    w = A.parse(wf)
    rows = []
    for ti in range(14):
        tab = table(wf, "DU", ti)
        rows.append((ti, "".join(str(tab[f][W2B]) for f in range(len(tab))),
                     "".join(str(tab[f][B2W]) for f in range(len(tab)))))
    return rows, w["temps"]


def named_image(spec):
    """8-bit layer image: white, black, ramp16 or a PGM path."""
    if spec == "white":
        return bytes([255]) * (LW * LH)
    if spec == "black":
        return bytes(LW * LH)
    if spec == "ramp16":
        return screen_to_layer(bytes(((x * 16) // LH) * 17 for y in range(LW) for x in range(LH)))
    return read_pgm(spec)


def fnv64(data):
    """FNV-1a 64 (as b6kms / b6play)."""
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


def raw_update(wf, slot, temp_index, old, new):
    """Concatenated frames of one full-screen update (no idle frame)."""
    tab = table(wf, slot, temp_index)
    idx, _ = index_map(bytes(v & 0xf0 for v in old), new)
    return b"".join(frame(tab[f], idx) for f in range(len(tab))), len(tab)


def write_b6tr(frames, path):
    with open(path, "wb") as o:
        for n, (kind, data) in enumerate(frames):
            o.write(C.HDR.pack(b"B6FR", kind, 0 if kind else n, 11 if kind else n % 10, 0, len(data), 0) + data)


def reconstruct(captured, tab):
    """Per-pixel index class (smallest index with the observed drive sequence) of a captured update."""
    ltl, _ = C.dims()
    x0, _, y0, _ = C.drive_window()
    seq2idx = {}
    for i in range(1024):
        seq2idx.setdefault(bytes(f[i] for f in tab), i)
    planes = [d[1::3] for d in captured]
    idx = array("H")
    tail = None
    unknown = 0
    for y in range(LH):
        o = (y0 + y) * ltl + x0
        rows = [p[o:o + READ_W // 4] for p in planes]
        vals = []
        for c in range(READ_W // 4):
            col = [r[c] for r in rows]
            for s in (6, 4, 2, 0):
                sq = bytes((v >> s) & 3 for v in col)
                i = seq2idx.get(sq)
                if i is None:
                    unknown += 1
                    i = 0
                vals.append(i)
        idx.extend(vals[:LW])
        if y == LH - 1:
            tail = vals[LW:]
    return idx, tail, unknown


def png(path, w, h, data):
    raw = b"".join(b"\0" + data[y * w:(y + 1) * w] for y in range(h))
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as o:
        o.write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
                ch(b"IDAT", zlib.compress(raw)) + ch(b"IEND", b""))


def layer_to_screen(img):
    """Layer (1448x1072) to the portrait screen (1072x1448): screen (cx, cy) = layer (cy, 1071 - cx)."""
    return bytes(img[(LH - 1 - cx) * LW + cy] for cy in range(LW) for cx in range(LH))


def screen_to_layer(img):
    return bytes(img[px * LH + (LH - 1 - py)] for py in range(LH) for px in range(LW))


def read_pgm(path):
    d = open(path, "rb").read()
    parts = d.split(None, 4)
    if parts[0] != b"P5" or int(parts[3]) != 255:
        raise ValueError("%s: 8-bit P5 PGM expected" % path)
    w, h = int(parts[1]), int(parts[2])
    px = parts[4][:w * h]
    if (w, h) == (LW, LH):
        return px
    if (w, h) == (LH, LW):
        return screen_to_layer(px)
    raise ValueError("%s: %dx%d, expected %dx%d or %dx%d" % (path, w, h, LW, LH, LH, LW))


def verify(a):
    wf = A.load(open(a.waveform, "rb").read())
    tab = table(wf, a.slot, a.temp_index)
    cap = list(C.read_frames(open(a.frames, "rb").read()))[a.first:]
    upd = [f for f in cap if f["kind"] == 0][:a.count or len(tab)]
    if len(upd) != len(tab):
        print("capture has %d drive frames, table %d" % (len(upd), len(tab)))
        return 1
    if a.old or a.new:
        if not (a.old and a.new):
            raise SystemExit("--old and --new go together")
        old = read_pgm(a.old) if a.old_last else bytes(v & 0xf0 for v in read_pgm(a.old))
        new = read_pgm(a.new)
        if a.dither3:
            new = dither3(new, tuple(int(v) for v in a.area.split(",")) if a.area else None)
        idx, _ = index_map(old, new)
        tail, unknown = None, 0
    else:
        idx, tail, unknown = reconstruct([f["data"] for f in upd], tab)
    area = tuple(int(v) for v in a.area.split(",")) if a.area else None
    gen = update(tab, idx, tail, area)
    nframe = len(gen[0][1])
    bad = 0
    ltl = C.dims()[0]
    x0, x1, y0, y1 = C.drive_window()
    last_pad = range(((y1 - 1) * ltl + x1) * 3, ((y1 - 1) * ltl + x1 + READ_W // 4 - (x1 - x0)) * 3)
    for k, f in enumerate(upd):
        d = f["data"][:nframe]
        if tail is None:   # known images: the last row's pad reads memory after the buffer, not predictable
            d = d[:last_pad.start] + gen[k][1][last_pad.start:last_pad.stop] + d[last_pad.stop:]
        diff = sum(1 for x, y in zip(d, gen[k][1]) if x != y)
        bad += diff
        if diff:
            pos = [p for p, (x, y) in enumerate(zip(d, gen[k][1])) if x != y]
            print("frame %d: %d bytes differ, first at line %d clock %d byte %d" % (f["frame"], diff,
                  pos[0] // 3 // ltl, pos[0] // 3 % ltl, pos[0] % 3))
    nxt = cap[len(upd)] if len(cap) > len(upd) else None
    idle_ok = nxt is not None and nxt["kind"] == 1 and nxt["data"][:nframe] == gen[-1][1]
    classes = {}
    for i in idx:
        classes[i] = classes.get(i, 0) + 1
    print("%d frames, %d pixels not in the table, %d bytes differ, idle frame %s; %d index classes, most common %s"
          % (len(upd), unknown, bad, "equal" if idle_ok else "MISSING/DIFFERENT", len(classes),
             ", ".join("%d->%d:%d" % (i >> 5, i & 31, n) for i, n in sorted(classes.items(), key=lambda x: -x[1])[:4])))
    if a.png:
        img = bytes(((i & 31) * 255) // 31 for i in idx)
        png(a.png, LH, LW, layer_to_screen(img))
    return 0 if bad == 0 and unknown == 0 and idle_ok else 1


def build(a):
    wf = A.load(open(a.waveform, "rb").read())
    tab = table(wf, a.slot, a.temp_index)
    old, new = read_pgm(a.old), read_pgm(a.new)
    idx, _ = index_map(bytes(v & 0xf0 for v in old), new)
    area = tuple(int(v) for v in a.area.split(",")) if a.area else None
    write_b6tr(update(tab, idx, area=area), a.output)
    print("%d frames + idle -> %s" % (len(tab), a.output))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sp = ap.add_subparsers(dest="cmd", required=True)
    v = sp.add_parser("verify")
    v.add_argument("frames")
    v.add_argument("waveform")
    b = sp.add_parser("build")
    b.add_argument("waveform")
    b.add_argument("old")
    b.add_argument("new")
    b.add_argument("-o", "--output", required=True)
    b.add_argument("--area", help="update area left,top,right,bottom (layer coordinates)")
    for p in (v, b):
        p.add_argument("--slot", default="GC16")
        p.add_argument("--temp-index", type=int, required=True)
    v.add_argument("--first", type=int, default=0, help="index of the first captured record to use")
    v.add_argument("--count", type=int, default=0)
    v.add_argument("--png")
    v.add_argument("--old", help="known previous image (PGM, layer or portrait screen) instead of reconstruction")
    v.add_argument("--new", help="known new image (PGM)")
    v.add_argument("--old-last", action="store_true", help="--old is already the driver's 16-level last image")
    v.add_argument("--area", help="update area left,top,right,bottom (layer, from the driver's 'update image' log)")
    v.add_argument("--dither3", action="store_true", help="stock dither type 3 on --new first (DU/A2, dither 3)")
    t = sp.add_parser("template")
    t.add_argument("-o", "--output", required=True)
    q = sp.add_parser("square")
    q.add_argument("--area", required=True)
    q.add_argument("--drive", type=int, required=True, choices=(1, 2))
    q.add_argument("-o", "--output", required=True)
    w = sp.add_parser("raw")
    w.add_argument("waveform")
    w.add_argument("--slot", required=True)
    w.add_argument("--temp-index", type=int, required=True)
    w.add_argument("--old", required=True)
    w.add_argument("--new", required=True)
    w.add_argument("-o", "--output", required=True)
    w.add_argument("--manifest")
    w.add_argument("--name")
    w.add_argument("--kind", choices=("fixed", "temp"), default="temp")
    d = sp.add_parser("du-seq")
    d.add_argument("waveform")
    d.add_argument("-o", "--output", required=True)
    a = ap.parse_args(argv)
    if a.cmd == "square":
        open(a.output, "wb").write(square_frame(tuple(int(v) for v in a.area.split(",")), a.drive))
        print("square frame drive %d area %s -> %s" % (a.drive, align(tuple(int(v) for v in a.area.split(","))),
                                                       a.output))
        return 0
    if a.cmd == "raw":
        data, n = raw_update(A.load(open(a.waveform, "rb").read()), a.slot, a.temp_index, named_image(a.old),
                             named_image(a.new))
        open(a.output, "wb").write(data)
        h = fnv64(data)
        if a.manifest:
            if not a.name or not all(c.isalnum() or c == "_" for c in a.name):
                raise SystemExit("--name [A-Za-z0-9_]+ required with --manifest")
            with open(a.manifest, "a") as o:
                o.write("%s %s %d %d %016x\n" % (a.name, a.kind, a.temp_index, n, h))
        print("%s range %d: %d frames, fnv64 %016x -> %s" % (a.slot, a.temp_index, n, h, a.output))
        return 0
    if a.cmd == "du-seq":
        rows, temps = du_sequences(A.load(open(a.waveform, "rb").read()))
        with open(a.output, "w") as o:
            o.write("temps " + " ".join(str(v) for v in temps) + "\n")
            for ti, w2b, b2w in rows:
                o.write("%d %s %s\n" % (ti, w2b, b2w))
        print("DU sequences for %d temperature ranges -> %s" % (len(rows), a.output))
        return 0
    if a.cmd == "template":
        open(a.output, "wb").write(template_frame())
        print("template frame (drive 0) -> %s" % a.output)
        return 0
    return verify(a) if a.cmd == "verify" else build(a)


if __name__ == "__main__":
    sys.exit(main())
