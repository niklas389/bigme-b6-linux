#!/usr/bin/env python3
"""Self-test of tools/b6_dither2.py: synthetic Image with a permutation map at the known offset (no
Bigme data), rejects of broken maps; with work/boot/Image the real map is extracted and checked."""
import hashlib
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import b6_dither2 as D  # noqa: E402


def main():
    rnd = random.Random(3)
    m = bytearray(v for v in range(256) for _ in range(D.SIZE // 256))
    rnd.shuffle(m)
    m = bytes(m)
    img = bytes(rnd.randrange(256) for _ in range(1000)) + bytes(D.OFFSET - 1000) + m + bytes(4096)
    assert D.is_map(m)
    assert D.extract(img, sha=hashlib.sha256(m).hexdigest()) == m
    for bad in (m[:-1], m[:-1] + bytes([m[0]]) if m[-1] != m[0] else m[:-1] + bytes([(m[0] + 1) & 0xff])):
        assert not D.is_map(bad)
    try:
        D.extract(img)                       # permutation, but not the stock SHA
        raise AssertionError("wrong map accepted")
    except ValueError:
        pass
    try:
        D.extract(img, offset=D.OFFSET + 1, sha=None)
        raise AssertionError("shifted window accepted")
    except ValueError:
        pass
    real = os.path.join(HERE, "..", "..", "work", "boot", "Image")
    if os.path.exists(real):
        d = D.extract(open(real, "rb").read())
        assert hashlib.sha256(d).hexdigest() == D.SHA256
        print("b6_dither2 self-test OK (+ stock Image)")
    else:
        print("b6_dither2 self-test OK")


if __name__ == "__main__":
    main()
