#!/usr/bin/env python3
"""Reference model of Bigme's image processing (stock SurfaceFlinger, docs/eink-driver.md "Image processing").

SkiaImageProcesser::createProcessShader draws a runtime shader over every composed frame when
vendor.xrz.global_contrast / global_color_enhance / global_brightness_level is > 0 (colorMode 0 on the
B6): contrast (gamma curve weighted by luminance), brightness (gamma), colour enhance ("saturation":
HSL step, then the 64^3 colour table /system/etc/g_c001, a 512x512 BMP in 8x8 tiles of 64x64). The
frame is 8 bit per channel; the stock e-ink driver converts it to grey with (306 R + 601 G + 117 B +
512) >> 10. For grey input the whole chain is a table over 256 levels: curve() returns it.

The colour table is Bigme's data: never commit it (read it from work/super/system/system/etc/g_c001).

Usage:
  bigme_image.py curve --table FILE [--contrast N] [--brightness N] [--enhance N]   256 levels, one line
  bigme_image.py table-identity OUT.bmp                                               synthetic test table
"""
import argparse
import math
import struct
import sys


def load_table(path):
    """BMP (32 or 24 bit, 512x512, bottom-up) -> function (x, y) -> (r, g, b), y = 0 top row (stbi_load)."""
    d = open(path, "rb").read()
    if d[:2] != b"BM":
        raise ValueError("not a BMP")
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    bpp = struct.unpack_from("<H", d, 28)[0]
    if (w, h) != (512, 512) or bpp not in (24, 32) or struct.unpack_from("<I", d, 30)[0] != 0:
        raise ValueError("unexpected BMP layout %dx%d %d bpp" % (w, h, bpp))
    n = bpp // 8

    def px(x, y):
        o = off + ((511 - y) * 512 + x) * n
        b, g, r = d[o:o + 3]
        return r, g, b
    return px


def f32(v):
    return struct.unpack("<f", struct.pack("<f", v))[0]


def grey(c, contrast=0, brightness=0, enhance=0, px=None):
    """One grey level 0..255 through the shader and the driver's grey conversion (float32 steps as in C)."""
    v = f32(c / 255.0)
    if contrast > 0:
        lum = f32(f32(f32(v * f32(0.2126)) + f32(v * f32(0.7152))) + f32(v * f32(0.0722)))
        base = max(0.5, f32(1.0 - f32(contrast * f32(0.01))))
        g = f32(f32(base * 1.5) + f32(f32(base - f32(base * 1.5)) * lum))
        v = min(max(f32(1.0 - f32(math.pow(f32(1.0 - v), g))), 0.0), 1.0)
    if brightness > 0:
        v = f32(math.pow(v, f32(f32(1.001) - f32(brightness / f32(100.0)))))
    rgb = [v, v, v]
    if enhance > 0 and px is not None:
        blue = f32(v * 63.0)
        f = f32(blue - math.floor(blue))
        q1y = math.floor(math.floor(blue) / 8.0)
        q1x = math.floor(blue) - q1y * 8
        q2y = math.floor(math.ceil(blue) / 8.0)
        q2x = math.ceil(blue) - q2y * 8
        t = f32(63.0 * v)
        a = px(int(math.floor(f32(q1x * 64.0 + t))), int(math.floor(f32(q1y * 64.0 + t))))
        b = px(int(math.floor(f32(q2x * 64.0 + t))), int(math.floor(f32(q2y * 64.0 + t))))
        rgb = []
        for ca, cb in zip(a, b):
            ca, cb = f32(ca / f32(255.0)), f32(cb / f32(255.0))
            rgb.append(min(max(f32(ca + f32(f32(cb - ca) * f)), 0.0), 1.0))
    o = [int(f32(f32(min(max(x, 0.0), 1.0) * f32(255.0)) + 0.5)) for x in rgb]
    return (306 * o[0] + 601 * o[1] + 117 * o[2] + 512) >> 10


def curve(contrast=0, brightness=0, enhance=0, px=None):
    return [grey(c, contrast, brightness, enhance, px) for c in range(256)]


def identity_table():
    """A colour table that maps every colour to itself (BMP bytes), for tests without Bigme's data."""
    rows = []
    for y in range(512):
        row = bytearray()
        for x in range(512):
            bq = (y // 64) * 8 + x // 64
            r, g = (x % 64) * 255 // 63, (y % 64) * 255 // 63
            row += bytes((bq * 255 // 63, g, r, 0))
        rows.append(bytes(row))
    pix = b"".join(reversed(rows))
    hdr = b"BM" + struct.pack("<IHHI", 54 + len(pix), 0, 0, 54)
    hdr += struct.pack("<IiiHHIIiiII", 40, 512, 512, 1, 32, 0, len(pix), 2835, 2835, 0, 0)
    return hdr + pix


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("curve")
    c.add_argument("--table")
    c.add_argument("--contrast", type=int, default=0)
    c.add_argument("--brightness", type=int, default=0)
    c.add_argument("--enhance", type=int, default=0)
    t = sub.add_parser("table-identity")
    t.add_argument("out")
    a = ap.parse_args(argv)
    if a.cmd == "curve":
        px = load_table(a.table) if a.table else None
        print(" ".join(map(str, curve(a.contrast, a.brightness, a.enhance, px))))
    else:
        open(a.out, "wb").write(identity_table())
    return 0


if __name__ == "__main__":
    sys.exit(main())
