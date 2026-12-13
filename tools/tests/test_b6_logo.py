#!/usr/bin/env python3
"""Self-test for tools/b6_logo.py: container parse/build round trip on a synthetic logo partition, only images
0 and 38 replaced (others byte-identical), bar and Debian logo placed, PNG decoder vs encoder, splash PGM header;
with the real dump (dumps/2026-12-06/full/logo.bin) also the stock layout and an unchanged rest."""
import os
import struct
import sys
import zlib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import b6_logo as L  # noqa: E402

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def synthetic():
    raw0 = bytearray(b"\xff" * (L.W * L.H * 4))
    for y in range(540, 670):                       # "wordmark"
        raw0[(y * L.W + 400) * 4:(y * L.W + 700) * 4] = b"\0\0\0\xff" * 300
    for y in range(700, 720):                       # "slogan" (dropped)
        raw0[(y * L.W + 400) * 4:(y * L.W + 600) * 4] = b"\0\0\0\xff" * 200
    imgs = [bytes(raw0)] + [bytes([i]) * 100 for i in range(1, 38)] + [bytes(raw0), b"x" * 50]
    blobs = [zlib.compress(i, 6) for i in imgs]
    hdr = struct.pack("<II", L.MAGIC, 0) + b"logo".ljust(32, b"\0") + b"\xff" * (512 - 40)
    cont = L.build_container(hdr, blobs)
    return cont + b"\xab" * (2 * 1024 * 1024 - len(cont)), blobs


def main():
    data, blobs = synthetic()
    hdr, got, end = L.parse(data)
    assert got == blobs and end == len(L.build_container(hdr, blobs))
    assert L.build_container(hdr, got) == data[:end]             # round trip byte-exact
    # PNG decoder vs our encoder (grey: ink = 255 - grey)
    g = [((x * 7 + y * 3) % 256) for y in range(9) for x in range(13)]
    w, h, ink = L.decode_png(L.encode_png(13, 9, g))
    assert (w, h) == (13, 9) and ink == [255 - v for v in g]
    deb = (20, 10, [255] * 200)
    img, gray = L.build(data, deb)
    assert len(img) == len(data) and img[len(img) - 1000:] == data[len(data) - 1000:]
    h2, nb, _ = L.parse(img)
    assert h2[:4] == hdr[:4] and h2[8:] == hdr[8:]
    assert [i for i in range(len(blobs)) if nb[i] != blobs[i]] == [0, 38] and nb[0] == nb[38]
    assert zlib.decompress(nb[0]) == L.to_raw32(gray)
    W = L.W
    assert gray[600 * W + 500] == 0 and gray[710 * W + 500] == 255          # wordmark kept, slogan gone
    x, y, bw, bh = L.BAR
    assert gray[y * W + x] == 0 and gray[(y + bh - 1) * W + x + bw - 1] == 0 and gray[(y + bh // 2) * W + x + bw // 2] == 255
    assert gray[(L.DEBIAN_BOTTOM - 1) * W + W // 2] == 0 and gray[L.DEBIAN_BOTTOM * W + W // 2] == 255
    pgm = L.splash_pgm(gray)
    assert pgm.startswith(b"P5\n") and b"# bar %d %d %d %d %d\n" % (x, y, bw, bh, L.BAR_BORDER) in pgm
    assert pgm.endswith(gray) and b"\n%d %d\n255\n" % (W, L.H) in pgm
    for bad, msg in ((b"\0" * 600, "not a MediaTek"), (data[:4] + struct.pack("<I", 5) + data[8:], "inconsistent")):
        try:
            L.parse(bad)
        except L.LogoError as e:
            assert msg in str(e), e
        else:
            raise AssertionError(msg)
    real = os.path.join(REPO, "dumps", "2026-12-06", "full", "logo.bin")
    if os.path.exists(real):
        d = open(real, "rb").read()
        rh, rb, rend = L.parse(d)
        assert len(rb) == 60 and rb[0] == rb[38] and L.build_container(rh, rb) == d[:rend]
        img, _ = L.build(d, deb)
        assert len(img) == len(d) and [i for i, z in enumerate(L.parse(img)[1]) if z != rb[i]] == [0, 38]
        print("  real logo partition: 60 images, round trip exact, only 0 and 38 replaced")
    print("b6 logo self-test OK")


if __name__ == "__main__":
    main()
