#!/usr/bin/env python3
"""Self-test for tools/ksymvers.py: a synthetic image with a PREL32 ksymtab (sorted names, {value_off, name_off}),
the CRC table directly behind it, and a synthetic vendor .ko with a __versions section; checks the found table,
the output file, and that a wrong vendor CRC aborts."""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import ksymvers as K  # noqa: E402


def image(names, crcs):
    strings = b"\0" + b"".join(n.encode() + b"\0" for n in names)
    pad = bytes(0x400)
    tab_off = len(pad) + len(strings)
    tab_off += (-tab_off) % 8
    img = bytearray(pad + strings)
    img += bytes(tab_off - len(img))
    sp = len(pad) + 1
    for i, n in enumerate(names):
        p = tab_off + 8 * i
        img += struct.pack("<ii", -p, sp - (p + 4))
        sp += len(n) + 1
    img += b"".join(struct.pack("<I", c) for c in crcs) + bytes(64)
    return bytes(img), tab_off


def ko(versions):
    names = b"\0.shstrtab\0__versions\0"
    vers = b"".join(struct.pack("<Q", c) + n.encode().ljust(56, b"\0") for n, c in versions)
    shoff = 64 + len(names) + len(vers)
    hdr = bytearray(64)
    hdr[:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<Q", hdr, 0x28, shoff)
    struct.pack_into("<HHH", hdr, 0x3a, 64, 3, 1)
    sh = lambda n, o, s, t: struct.pack("<IIQQQQIIQQ", n, t, 0, 0, o, s, 0, 0, 1, 0)
    return bytes(hdr) + names + vers + sh(0, 0, 0, 0) + sh(1, 64, len(names), 3) + \
        sh(names.index(b"__versions"), 64 + len(names), len(vers), 1)


def main():
    names = sorted("sym_%03d" % i for i in range(120))
    crcs = [(0x9e3779b9 * (i + 1)) & 0xffffffff for i in range(len(names))]
    img, tab = image(names, crcs)
    start, end, found = K.find_ksymtab(img)
    assert (start, end, found) == (tab, tab + 8 * len(names), names), (start, end, tab)
    with tempfile.TemporaryDirectory() as t:
        open(os.path.join(t, "Image"), "wb").write(img)
        kd = os.path.join(t, "ko")
        os.mkdir(kd)
        open(os.path.join(kd, "a.ko"), "wb").write(ko([(names[i], crcs[i]) for i in range(0, 120, 2)]))
        out = os.path.join(t, "Module.symvers")
        assert K.main([os.path.join(t, "Image"), kd, "-o", out]) == 0
        lines = open(out).read().splitlines()
        assert len(lines) == 120 and lines[5] == "0x%08x\t%s\tvmlinux\tEXPORT_SYMBOL" % (crcs[5], names[5])
        open(os.path.join(kd, "b.ko"), "wb").write(ko([(names[1], crcs[1] ^ 1)]))
        try:
            K.main([os.path.join(t, "Image"), kd, "-o", out])
            raise AssertionError("wrong CRC not detected")
        except ValueError:
            pass
    print("ksymvers self-test OK")


if __name__ == "__main__":
    sys.exit(main())
