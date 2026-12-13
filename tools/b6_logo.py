#!/usr/bin/env python3
"""Boot logo for the B6 (`logo` partition, docs/bootloader.md "Boot logo").

The partition is MediaTek's logo container: a 512-byte header (magic 0x58881688, data size, name "logo"), then
the data: image count, data size, one offset per image (from the data start), the images as zlib streams.
On the B6: 60 images; image 0 = LK's boot logo, image 38 = the kernel logo (identical); both 1072 x 1448, 32 bit
(B, G, R, A or R, G, B, A: the logo is grey, so the order does not matter). The others are the charging screens
and digits and stay byte-identical (their zlib streams are copied).

  b6_logo.py list LOGO.bin
  b6_logo.py build LOGO.bin --debian openlogo.svg -o OUTDIR

`build` takes the Bigme wordmark from the stock image 0 (rows WORDMARK, slogan and "Loading" dropped), adds an
empty progress bar (BAR) and the Debian Open Use Logo (rendered with rsvg-convert, drawn black) at the bottom,
and writes OUTDIR/logo.bin (partition image: new container, rest of the partition as in the input),
OUTDIR/boot-splash.pgm (the same picture for einkd, bar geometry in a "# bar X Y W H" comment: einkd fills it
while the system starts) and OUTDIR/preview.png. Inputs and outputs stay in work/ (Bigme's logo, never in git).
"""
import argparse
import os
import struct
import subprocess
import sys
import zlib

MAGIC = 0x58881688
W, H = 1072, 1448
WORDMARK = (530, 690)             # rows of the Bigme wordmark in the stock image (ink 539..672)
BAR = (336, 800, 400, 24)         # x, y, w, h of the progress bar frame (3 px border)
BAR_BORDER = 3
DEBIAN_H = 200                    # height of the Debian logo, bottom edge at DEBIAN_BOTTOM
DEBIAN_BOTTOM = 1330
BOOT_IMAGES = (0, 38)             # LK logo, kernel logo


class LogoError(Exception):
    pass


def parse(data):
    """-> (header 512 bytes, [zlib streams], container length)"""
    if len(data) < 520 or struct.unpack_from("<I", data, 0)[0] != MAGIC:
        raise LogoError("not a MediaTek logo partition")
    size = struct.unpack_from("<I", data, 4)[0]
    b = data[512:512 + size]
    if len(b) < 8 or len(b) != size:
        raise LogoError("inconsistent logo header")
    n, tot = struct.unpack_from("<II", b, 0)
    if tot != size or not 0 < n < 1000:
        raise LogoError("inconsistent logo header")
    offs = struct.unpack_from("<%dI" % n, b, 8)
    ends = list(offs[1:]) + [tot]
    if offs[0] != 8 + 4 * n or any(e < o for o, e in zip(offs, ends)):
        raise LogoError("bad image offsets")
    return data[:512], [b[o:e] for o, e in zip(offs, ends)], 512 + size


def build_container(header, blobs):
    n = len(blobs)
    offs, pos = [], 8 + 4 * n
    for z in blobs:
        offs.append(pos)
        pos += len(z)
    body = struct.pack("<II", n, pos) + struct.pack("<%dI" % n, *offs) + b"".join(blobs)
    h = bytearray(header)
    struct.pack_into("<I", h, 4, pos)
    return bytes(h) + body


def decode_png(data):
    """8-bit RGBA / RGB / grey(+alpha) PNG, non-interlaced -> (w, h, list of alpha 0..255 per pixel)"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise LogoError("not a PNG")
    pos, idat, ihdr = 8, b"", None
    while pos < len(data):
        ln, t = struct.unpack_from(">I4s", data, pos)
        c = data[pos + 8:pos + 8 + ln]
        if t == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", c)
        elif t == b"IDAT":
            idat += c
        pos += 12 + ln
    w, h, depth, ctype, _, _, inter = ihdr
    ch = {0: 1, 2: 3, 4: 2, 6: 4}.get(ctype)
    if depth != 8 or ch is None or inter:
        raise LogoError("unsupported PNG (depth %d, type %d)" % (depth, ctype))
    raw, stride = zlib.decompress(idat), w * ch
    out, prev = [], bytearray(stride)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - ch] if i >= ch else 0
            b, c = prev[i], prev[i - ch] if i >= ch else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        prev = line
        for x in range(w):
            px = line[x * ch:(x + 1) * ch]
            out.append(px[-1] if ch in (2, 4) else 255 - px[0])     # alpha, or ink from grey
    return w, h, out


def encode_png(w, h, gray):
    raw = b"".join(b"\0" + bytes(gray[y * w:(y + 1) * w]) for y in range(h))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def compose(stock_raw, deb):
    """stock image 0 (32 bit) + Debian logo (w, h, alpha) -> grey W x H"""
    if len(stock_raw) != W * H * 4:
        raise LogoError("image 0 is not %d x %d x 32 bit" % (W, H))
    g = bytearray(b"\xff" * (W * H))
    src = stock_raw[0::4]
    y0, y1 = WORDMARK
    g[y0 * W:y1 * W] = src[y0 * W:y1 * W]
    x, y, bw, bh = BAR
    for yy in range(y, y + bh):
        for xx in range(x, x + bw):
            if yy < y + BAR_BORDER or yy >= y + bh - BAR_BORDER or xx < x + BAR_BORDER or xx >= x + bw - BAR_BORDER:
                g[yy * W + xx] = 0
    dw, dh, alpha = deb
    ox, oy = (W - dw) // 2, DEBIAN_BOTTOM - dh
    for yy in range(dh):
        for xx in range(dw):
            a = alpha[yy * dw + xx]
            if a:
                g[(oy + yy) * W + ox + xx] = 255 - a
    return bytes(g)


def to_raw32(gray):
    out = bytearray(len(gray) * 4)
    for i in range(3):
        out[i::4] = gray
    out[3::4] = b"\xff" * len(gray)
    return bytes(out)


def splash_pgm(gray):
    return b"P5\n# b6 boot splash (tools/b6_logo.py)\n# bar %d %d %d %d %d\n%d %d\n255\n" % (
        BAR + (BAR_BORDER, W, H)) + gray


def render_svg(svg, height):
    r = subprocess.run(["rsvg-convert", "-h", str(height), svg], capture_output=True, check=True)
    return decode_png(r.stdout)


def build(data, deb, level=9):
    header, blobs, end = parse(data)
    for i in BOOT_IMAGES:
        if i >= len(blobs) or len(zlib.decompress(blobs[i])) != W * H * 4:
            raise LogoError("image %d missing or not the boot logo size" % i)
    gray = compose(zlib.decompress(blobs[0]), deb)
    z = zlib.compress(to_raw32(gray), level)
    new = list(blobs)
    for i in BOOT_IMAGES:
        new[i] = z
    cont = build_container(header, new)
    if len(cont) > len(data):
        raise LogoError("new container larger than the partition")
    tail = data[len(cont):] if len(cont) >= end else bytes(end - len(cont)) + data[end:]
    return cont + tail, gray


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    a = sub.add_parser("list")
    a.add_argument("logo")
    a = sub.add_parser("build")
    a.add_argument("logo")
    a.add_argument("--debian", required=True)
    a.add_argument("-o", "--out", required=True)
    args = ap.parse_args()
    data = open(args.logo, "rb").read()
    if args.cmd == "list":
        _, blobs, end = parse(data)
        for i, z in enumerate(blobs):
            print("%2d %7d bytes zlib, %8d raw" % (i, len(z), len(zlib.decompress(z))))
        print("container %d of %d bytes" % (end, len(data)))
        return 0
    img, gray = build(data, render_svg(args.debian, DEBIAN_H))
    os.makedirs(args.out, exist_ok=True)
    for name, b in (("logo.bin", img), ("boot-splash.pgm", splash_pgm(gray)), ("preview.png", encode_png(W, H, gray))):
        with open(os.path.join(args.out, name), "wb") as f:
            f.write(b)
    print("%s: logo.bin (%d bytes), boot-splash.pgm, preview.png" % (args.out, len(img)))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except LogoError as e:
        print("b6_logo: %s" % e, file=sys.stderr)
        sys.exit(1)
