#!/usr/bin/env python3
"""ko_layout.py MODULE.ko: print the layout of its .gnu.linkonce.this_module section (struct module) as
"this_module SIZE name OFFSET relocs OFF1 OFF2..." so a module can be checked against the stock kernel's layout
(kmod/build.sh; vendor modules: 0x3c0, name 0x18, relocations for init 0x170 and exit 0x368). Python stdlib only."""
import struct
import sys


def sections(d):
    shoff = struct.unpack_from("<Q", d, 0x28)[0]
    es, n, si = struct.unpack_from("<HHH", d, 0x3a)
    sh = [struct.unpack_from("<IIQQQQIIQQ", d, shoff + i * es) for i in range(n)]
    so = sh[si][4]
    name = lambda o: d[so + o:d.index(b"\0", so + o)].decode()
    return {name(s[0]): s for s in sh}


def layout(d):
    if d[:4] != b"\x7fELF" or d[4] != 2 or d[5] != 1:
        raise ValueError("not a 64-bit little-endian ELF file")
    s = sections(d)
    tm = s[".gnu.linkonce.this_module"]
    body = d[tm[4]:tm[4] + tm[5]]
    nz = next(i for i, b in enumerate(body) if b)
    rel = s.get(".rela.gnu.linkonce.this_module")
    offs = sorted(struct.unpack_from("<Q", d, rel[4] + i)[0] for i in range(0, rel[5], 24)) if rel else []
    return "this_module %#x name %#x relocs %s" % (tm[5], nz, " ".join("%#x" % o for o in offs))


if __name__ == "__main__":
    print(layout(open(sys.argv[1], "rb").read()))
