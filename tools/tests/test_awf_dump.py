#!/usr/bin/env python3
"""Self-test for tools/awf_dump.py on a synthetic waveform (no Bigme data): MTK header stripped, plain and
obfuscated payloads (fake key), temperature list, both block groups, per-temperature tables, transition
sequences, slot names, classification, and refusal of a wrong key / missing key / truncated table."""
import io
import os
import struct
import sys
import tempfile
from contextlib import redirect_stdout

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import awf_dump as A  # noqa: E402

KEY = b"testkey1234"


def table(frames):
    out = struct.pack("<HH", len(frames), max(1, len(frames).bit_length()))
    for f in frames:
        out += bytes(f)
    return out


def block(tables):
    offs, body, pos = [], b"", 128
    for t in tables:
        offs.append(pos)
        body += t
        pos += len(t)
    return struct.pack("<32I", *(offs + [0] * (32 - len(offs)))) + body


def build():
    init = [[1] * 1024, [2] * 1024]                                        # every transition the same
    du = [[(1 if n == 0 else 2 if n == 31 else 0) if o != n else 0 for o in range(32) for n in range(32)]] * 3
    gc = [[((o * 32 + n) >> f) % 3 or 1 for o in range(32) for n in range(32)] for f in range(5)]
    null = [[0] * 1024]
    blocks = [block([table(init), table(init)]), block([table(du)]), block([table(gc)]), block([table(null)])]
    p = bytearray(0xe0)
    p[0] = 5
    p[1:1 + 12] = b"test.awf 1.0"
    p[0x80:0x83] = bytes([0, 10, 20])
    pos, offs = 0xe0, []
    for b in blocks:
        offs.append(pos)
        pos += len(b)
    struct.pack_into("<3I", p, 0xa0, *offs[:3])                            # INIT, GC16, GC4
    struct.pack_into("<I", p, 0xcc, offs[3])                               # GLD16
    p += b"".join(blocks)
    return bytes(p)


def main():
    p = build()
    mtk = struct.pack("<II", A.MTK_MAGIC, len(p)) + b"waveform".ljust(0x1f8, b"\0") + p + b"\xff" * 64
    assert A.load(mtk) == p
    info = A.parse(A.load(mtk))
    assert info["name"] == "test.awf 1.0" and info["temps"] == [0, 10, 20], info
    assert [b["slot"] for b in info["blocks"]] == ["INIT", "GC16", "GC4", "GLD16"]
    assert [len(b["tables"]) for b in info["blocks"]] == [2, 1, 1, 1]
    kinds = [b["kind"] for b in info["blocks"]]
    assert kinds[0].startswith("one sequence") and kinds[3] == "null (no drive)", kinds
    assert kinds[1] == "black/white only; unchanged pixels driven: none", kinds
    assert kinds[2] == "grey levels; unchanged pixels driven: all", kinds
    du = info["blocks"][1]["tables"][0]
    assert A.sequence(p, du, 31, 0) == [1, 1, 1] and A.sequence(p, du, 0, 31) == [2, 2, 2]
    assert A.sequence(p, du, 16, 16) == [0, 0, 0]

    obf = bytes(b ^ KEY[i % 11] ^ 0x80 for i, b in enumerate(p))           # what an OTA file looks like
    assert obf[0] not in A.PLAIN_VERSIONS
    assert A.load(obf, KEY) == p
    for bad in (None, b"wrongkey123"):
        try:
            A.load(obf, bad)
            raise AssertionError("accepted key %r" % bad)
        except ValueError:
            pass
    try:
        A.parse(p[:-100])
        raise AssertionError("truncated table accepted")
    except ValueError:
        pass

    with tempfile.TemporaryDirectory() as t:
        f, k = os.path.join(t, "wf.bin"), os.path.join(t, "key")
        open(f, "wb").write(obf)
        open(k, "wb").write(KEY)
        out = io.StringIO()
        with redirect_stdout(out):
            assert A.main([f, "--key-file", k]) == 0
        assert "test.awf 1.0" in out.getvalue() and "block 3  GLD16" in out.getvalue(), out.getvalue()
        out = io.StringIO()
        with redirect_stdout(out):
            assert A.main([f, "--key-file", k, "--seq", "1", "0", "31", "0"]) == 0
        assert out.getvalue().strip() == "111", out.getvalue()
    print("awf_dump self-test OK")


if __name__ == "__main__":
    sys.exit(main())
