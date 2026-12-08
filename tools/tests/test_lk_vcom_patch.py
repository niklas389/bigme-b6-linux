#!/usr/bin/env python3
"""Self-test for tools/lk_vcom_patch.py with a synthetic LK image (no vendor bytes besides the patch context)."""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "lk_vcom_patch.py")
sys.path.insert(0, os.path.join(HERE, ".."))
import lk_vcom_patch as P  # noqa: E402


def image(site_bytes=P.ORIG, before=P.BEFORE, magic=True):
    img = bytearray(P.OFF + 0x100)
    if magic:
        img[0:4] = (0x58881688).to_bytes(4, "little")
        img[8:10] = b"lk"
    img[P.OFF - 4:P.OFF] = before
    img[P.OFF:P.OFF + 4] = site_bytes
    img[P.OFF + 4:P.OFF + 4 + len(P.AFTER)] = P.AFTER
    return bytes(img)


def run(*args):
    return subprocess.run([sys.executable, TOOL, *args], capture_output=True, text=True).returncode


def main():
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    check("branch encoding b.n 0x4802b534 -> 0x4802b598 = 30 e0", P.branch(P.SITE, P.TARGET) == b"\x30\xe0")
    check("file offset 0x2b734", P.OFF == 0x2B734)
    check("state original", P.state(image()) == "original")
    check("state patched", P.state(image(P.PATCH)) == "patched")
    check("state unknown: other bytes at site", P.state(image(b"\x00\x00\x00\x00")) == "unknown")
    check("state unknown: wrong context", P.state(image(before=b"\x00\x00\x00\x00")) == "unknown")
    check("state unknown: no LK header", P.state(image(magic=False)) == "unknown")
    with tempfile.TemporaryDirectory() as d:
        orig, out, back = (os.path.join(d, n) for n in ("o.bin", "p.bin", "u.bin"))
        open(orig, "wb").write(image())
        check("patch exit 0", run("patch", orig, out) == 0)
        a, b = open(orig, "rb").read(), open(out, "rb").read()
        diff = [i for i in range(len(a)) if a[i] != b[i]]
        check("patch changes exactly 2 bytes at the site", diff == [P.OFF, P.OFF + 1])
        check("patch refuses an already patched image", run("patch", out, os.path.join(d, "x")) == 1)
        check("unpatch exit 0", run("unpatch", out, back) == 0)
        check("unpatch restores the original", open(back, "rb").read() == a)
        open(orig, "wb").write(image(b"\x11\x22\x33\x44"))
        check("patch refuses an unknown image", run("patch", orig, out + "2") == 1)
        check("check exit 1 on unknown", run("check", orig) == 1)
        check("usage exit 2", run("patch", orig) == 2)
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
