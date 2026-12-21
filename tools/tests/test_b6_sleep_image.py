#!/usr/bin/env python3
"""Self-test for tools/b6_sleep_image.py (picture of einkd's own sleep screen): PAM header as einkd's loader
reads it, size inside the loader's limit, transparent outside the card's corners, opaque inside, ink where the
drawing is, same bytes on every run, scale 2 doubles the size. einkd's side: test_einkd.py test_sleep_screen."""
import hashlib
import os
import re
import subprocess
import sys
import tempfile

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
TOOL = os.path.join(REPO, "tools", "b6_sleep_image.py")
sys.path.insert(0, os.path.join(REPO, "tools"))
import b6_sleep_image as si  # noqa: E402


def parse(data):
    m = re.match(rb"P7\nWIDTH (\d+)\nHEIGHT (\d+)\nDEPTH 2\nMAXVAL 255\nTUPLTYPE GRAYSCALE_ALPHA\nENDHDR\n", data)
    assert m, data[:80]
    w, h = int(m.group(1)), int(m.group(2))
    body = data[m.end():]
    assert len(body) == w * h * 2, (len(body), w, h)
    return w, h, body


def main():
    with tempfile.TemporaryDirectory() as t:
        out, prev = os.path.join(t, "s.pam"), os.path.join(t, "p.pgm")
        subprocess.run([sys.executable, TOOL, "-o", out, "--pgm", prev], check=True)
        data = open(out, "rb").read()
        w, h, body = parse(data)
        assert (w, h) == (si.W, si.H) and w <= 600 and h <= 600          # einkd: SLEEP_PIC_MAX
        ga = lambda x, y: (body[(y * w + x) * 2], body[(y * w + x) * 2 + 1])
        # no background: transparent wherever nothing is drawn (corners, edges, between the letters)
        for x, y in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1), (w // 2, 2), (6, h // 2), (150, 40)):
            assert ga(x, y)[1] == 0, (x, y, ga(x, y))
        opaque = sum(1 for i in range(1, len(body), 2) if body[i] == 255)
        assert 0.2 < opaque / (w * h) < 0.4, opaque / (w * h)            # the reader's body and the letters
        # the drawing: the device's outline, both eyes and three letters hold ink; its screen is paper
        greys = [body[i] for i in range(0, len(body), 2)]
        ink = sum(1 for g in greys if g < 0x30)
        assert 0.03 < ink / (w * h) < 0.15, ink / (w * h)
        assert ga(98, 118) == (si.PAPER, 255)                              # between the eyes
        row = [ga(x, 34)[0] for x in range(195, 240)]                      # through the big Z's diagonal
        assert min(row) < 0x30 and min(ga(x, 34)[1] for x in range(195, 240)) == 0
        # preview: the picture over grey, same size
        p = open(prev, "rb").read()
        assert p.startswith(b"P5\n%d %d\n255\n" % (w, h)) and len(p) == len(b"P5\n%d %d\n255\n" % (w, h)) + w * h
        # deterministic; stdout form; scale 2
        again = subprocess.run([sys.executable, TOOL], check=True, capture_output=True).stdout
        assert hashlib.sha256(again).digest() == hashlib.sha256(data).digest()
        w2, h2, _ = parse(si.pam(si.render(2)))
        assert (w2, h2) == (2 * w, 2 * h)
    print("b6_sleep_image self-test OK")


if __name__ == "__main__":
    main()
