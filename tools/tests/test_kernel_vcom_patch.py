#!/usr/bin/env python3
"""Self-test for tools/kernel_vcom_patch.py with a synthetic kernel (no vendor bytes besides the patch context)."""
import gzip
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "kernel_vcom_patch.py")
sys.path.insert(0, os.path.join(HERE, ".."))
import kernel_vcom_patch as P  # noqa: E402


def image(site=P.ORIG, before=P.BEFORE):
    img = bytearray(P.TARGET + 0x40)
    img[P.SITE - 4:P.SITE] = before
    img[P.SITE:P.SITE + 4] = site
    img[P.SITE + 4:P.SITE + 4 + len(P.AFTER)] = P.AFTER
    img[P.TARGET:P.TARGET + 4] = P.TARGET_INSN
    return bytes(img)


def bootimg(kernel, page=2048):
    hdr = bytearray(page)
    hdr[0:8] = b"ANDROID!"
    hdr[8:12] = struct.pack("<I", len(kernel))
    hdr[36:40] = struct.pack("<I", page)
    return bytes(hdr) + kernel + bytes(-len(kernel) % page)


def run(*args):
    return subprocess.run([sys.executable, TOOL, *args], capture_output=True, text=True).returncode


def main():
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    check("branch encoding b 0x71c4f0 -> 0x71c574 = 21 00 00 14", P.PATCH == bytes.fromhex("21000014"))
    check("state original", P.state(image()) == "original")
    check("state patched", P.state(image(P.PATCH)) == "patched")
    check("state unknown: other bytes", P.state(image(b"\0\0\0\0")) == "unknown")
    check("state unknown: wrong context", P.state(image(before=b"\0\0\0\0")) == "unknown")
    check("state unknown: short file", P.state(bytes(16)) == "unknown")
    with tempfile.TemporaryDirectory() as d:
        raw, gz, boot = (os.path.join(d, n) for n in ("Image", "kernel.gz", "boot.img"))
        open(raw, "wb").write(image())
        open(gz, "wb").write(gzip.compress(image()))
        open(boot, "wb").write(bootimg(gzip.compress(image())))
        out = os.path.join(d, "out")
        check("raw: patch exit 0", run("patch", raw, out) == 0)
        a, b = image(), open(out, "rb").read()
        check("raw: exactly 4 bytes changed at the site",
              [i for i in range(len(a)) if a[i] != b[i]] == [P.SITE + k for k in range(4) if P.ORIG[k] != P.PATCH[k]])
        check("raw: refuses an already patched kernel", run("patch", out, out + "x") == 1)
        check("raw: unpatch restores", run("unpatch", out, out + "u") == 0 and open(out + "u", "rb").read() == a)
        check("gzip: patch writes gzip", run("patch", gz, out + "g") == 0
              and P.state(gzip.decompress(open(out + "g", "rb").read())) == "patched")
        check("boot image: patch writes a patched gzip kernel", run("patch", boot, out + "b") == 0
              and P.state(gzip.decompress(open(out + "b", "rb").read())) == "patched")
        check("boot image: check reports original", run("check", boot) == 0)
        open(raw, "wb").write(image(b"\x11\x22\x33\x44"))
        check("refuses an unknown kernel", run("patch", raw, out + "n") == 1)
        check("check exit 1 on unknown", run("check", raw) == 1)
        check("usage exit 2", run("patch", raw) == 2)
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
