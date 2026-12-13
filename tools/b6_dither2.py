#!/usr/bin/env python3
"""Extract the stock e-ink driver's dither type 2 threshold map from the stock kernel Image.

The map is 512x512 bytes (each value 0..255 exactly 1024 times) used by dithering_Y8_to_Y1 for type 2
(docs/eink-driver.md "Stock mode pipeline"). It is Bigme's data: written only into work/ or an image,
never committed. The mainline driver loads it as firmware "b6/dither2.bin" (mainline/build.sh).

Usage:
  b6_dither2.py extract IMAGE -o OUT       stock kernel Image (work/boot/Image) -> 262144-byte map
  b6_dither2.py check FILE                 verify a map (size, permutation counts, SHA-256)
"""
import argparse
import hashlib
import sys

SIZE = 512 * 512
# file offset in the B6 stock 4.19 Image (VA - (_stext - 0x800)), and the SHA-256 of the map there
OFFSET = 0x1ad98b0
SHA256 = "ef4e0f4c72ac7c4bf1ca50fe52114a91b139d08f779132d54b504457919a423c"


def is_map(d):
    """Size and the permutation property (each value SIZE / 256 times)."""
    if len(d) != SIZE:
        return False
    cnt = [0] * 256
    for v in d:
        cnt[v] += 1
    return all(c == SIZE // 256 for c in cnt)


def extract(image, offset=OFFSET, sha=SHA256):
    d = image[offset:offset + SIZE]
    if not is_map(d):
        raise ValueError("no dither map at 0x%x (not the B6 stock Image?)" % offset)
    if sha and hashlib.sha256(d).hexdigest() != sha:
        raise ValueError("map at 0x%x has an unexpected SHA-256" % offset)
    return d


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    e = sub.add_parser("extract")
    e.add_argument("image")
    e.add_argument("-o", "--out", required=True)
    c = sub.add_parser("check")
    c.add_argument("file")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "extract":
            d = extract(open(a.image, "rb").read())
            open(a.out, "wb").write(d)
        else:
            d = open(a.file, "rb").read()
            if not is_map(d):
                raise ValueError("not a dither map")
            if hashlib.sha256(d).hexdigest() != SHA256:
                raise ValueError("permutation ok, but not the B6 stock map (SHA-256)")
    except (OSError, ValueError) as err:
        print("b6_dither2: %s" % err, file=sys.stderr)
        return 1
    print("ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
