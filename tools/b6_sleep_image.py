#!/usr/bin/env python3
"""Picture for einkd's own sleep screen: a small sleeping e-reader, no background (own drawing).

Usage: tools/b6_sleep_image.py [-o OUT.pam] [--scale S] [--pgm PREVIEW.pgm]

einkd shows the screen blurred and faded while the reader sleeps and puts this picture at the bottom right
(einkd/einkd.c "einkd's own sleep screen"; installed as /usr/share/b6/sleep.pam by debian/build.sh, other path:
EINKD_SLEEP_IMAGE). Output: PAM (P7), GRAYSCALE_ALPHA, 8 bit; alpha 0 wherever nothing is drawn (the owner
2026-12-21: no card behind it), so the reader (white body) and the letters lie directly on the faded screen.
--pgm writes the picture over mid grey as a PGM, to look at it. Shapes are signed distances, edges are
anti-aliased from the distance (no supersampling), so the output is the same on every host.
"""
import argparse
import math
import sys

W, H = 250, 230           # at scale 1 (about 21 x 19 mm on the 300 ppi panel)
INK, SOFT, PAPER = 0x00, 0x70, 0xff


def sd_round_box(x, y, cx, cy, hw, hh, r):
    dx, dy = abs(x - cx) - (hw - r), abs(y - cy) - (hh - r)
    return math.hypot(max(dx, 0.0), max(dy, 0.0)) + min(max(dx, dy), 0.0) - r


def sd_segment(x, y, ax, ay, bx, by):
    px, py, vx, vy = x - ax, y - ay, bx - ax, by - ay
    t = max(0.0, min(1.0, (px * vx + py * vy) / (vx * vx + vy * vy)))
    return math.hypot(px - vx * t, py - vy * t)


def sd_lower_arc(x, y, cx, cy, r):
    """the lower half of a circle line (a closed eye, a smile)"""
    if y >= cy:
        return abs(math.hypot(x - cx, y - cy) - r)
    return min(math.hypot(x - (cx - r), y - cy), math.hypot(x - (cx + r), y - cy))


def cover(d):
    """coverage of a pixel whose centre is d outside (+) or inside (-) an edge"""
    return max(0.0, min(1.0, 0.5 - d))


def shapes():
    """(distance function, half line width or None for a filled shape, grey) in paint order; device leans 9 deg"""
    a = math.radians(-9)
    ca, sa = math.cos(a), math.sin(a)
    ox, oy = 98.0, 128.0                     # device centre

    def dev(f):                              # a shape given in the device's own (upright, centred) coordinates
        def g(x, y):
            u, v = x - ox, y - oy
            return f(u * ca + v * sa, -u * sa + v * ca)
        return g

    out = [
        (dev(lambda u, v: sd_round_box(u, v, 0, 0, 52, 72, 13)), None, PAPER),       # body, filled
        (dev(lambda u, v: sd_round_box(u, v, 0, 0, 52, 72, 13)), 2.6, INK),          # body outline
        (dev(lambda u, v: sd_round_box(u, v, 0, -7, 41, 54, 4)), 1.1, SOFT),         # screen
        (dev(lambda u, v: sd_segment(u, v, -9, 60, 9, 60)), 1.6, SOFT),              # key below the screen
        (dev(lambda u, v: sd_lower_arc(u, v, -17, -12, 8.5)), 2.1, INK),             # closed eyes
        (dev(lambda u, v: sd_lower_arc(u, v, 17, -12, 8.5)), 2.1, INK),
        (dev(lambda u, v: sd_lower_arc(u, v, 0, 8, 6.5)), 1.7, INK),                 # smile
    ]
    for cx, cy, s, lw in ((168, 96, 8.0, 1.8), (190, 66, 11.0, 2.2), (216, 34, 14.0, 2.6)):   # z z Z
        for ax, ay, bx, by in ((-s, -s, s, -s), (s, -s, -s, s), (-s, s, s, s)):
            out.append((lambda x, y, p=(cx + ax, cy + ay, cx + bx, cy + by): sd_segment(x, y, *p), lw, INK))
    return out


def render(scale=1):
    """rows of (grey, alpha)"""
    w, h = W * scale, H * scale
    sh = shapes()
    rows = []
    for py in range(h):
        row = []
        for px in range(w):
            x, y = (px + 0.5) / scale, (py + 0.5) / scale
            g, alpha = float(PAPER), 0.0
            for f, lw, col in sh:                                        # "over", on a transparent ground
                d = f(x, y) * scale
                c = cover(d) if lw is None else cover(abs(d) - lw * scale)
                if c > 0:
                    out = c + alpha * (1 - c)
                    g = (col * c + g * alpha * (1 - c)) / out
                    alpha = out
            row.append((int(g + 0.5), int(alpha * 255 + 0.5)))
        rows.append(row)
    return rows


def pam(rows):
    h, w = len(rows), len(rows[0])
    head = "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 2\nMAXVAL 255\nTUPLTYPE GRAYSCALE_ALPHA\nENDHDR\n" % (w, h)
    return head.encode() + bytes(v for row in rows for ga in row for v in ga)


def pgm_preview(rows, back=0xb0):
    h, w = len(rows), len(rows[0])
    return b"P5\n%d %d\n255\n" % (w, h) + bytes((g * a + back * (255 - a) + 127) // 255 for row in rows for g, a in row)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("-o", "--out", default="-")
    ap.add_argument("--scale", type=int, default=1, choices=(1, 2))
    ap.add_argument("--pgm")
    a = ap.parse_args()
    rows = render(a.scale)
    data = pam(rows)
    if a.out == "-":
        sys.stdout.buffer.write(data)
    else:
        with open(a.out, "wb") as f:
            f.write(data)
    if a.pgm:
        with open(a.pgm, "wb") as f:
            f.write(pgm_preview(rows))


if __name__ == "__main__":
    main()
