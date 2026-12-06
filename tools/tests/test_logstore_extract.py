#!/usr/bin/env python3
"""Self-test for logstore_extract.py: builds a synthetic expdb with two log entries."""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "logstore_extract.py")


def main():
    size = 0x400000
    d = bytearray(size)
    base, hdr = size - 0x200000, size - 0x200
    a, b = b"[1] first boot\n[2] end\n", b"[1] second boot\n[3] mt_power_off new\n"
    d[base:base + len(a)] = a
    d[base + 0x100:base + 0x100 + len(b)] = b
    struct.pack_into("<I", d, hdr, 0x5678ef90)
    struct.pack_into("<6I", d, hdr + 0x34, 1, 0, len(a), 5, 0x100, 0x100 + len(b))
    with tempfile.TemporaryDirectory() as t:
        src, out = os.path.join(t, "expdb.bin"), os.path.join(t, "out")
        open(src, "wb").write(d)
        r = subprocess.run([sys.executable, TOOL, src, out], capture_output=True, text=True, check=True)
        files = sorted(os.listdir(out))
        assert files == ["00_type1.txt", "01_type5.txt"], files
        assert "mt_power_off new" in open(os.path.join(out, "01_type5.txt")).read()
        assert "last LK: [2] end" in r.stdout, r.stdout
    print("logstore_extract self-test OK")


if __name__ == "__main__":
    sys.exit(main())
