#!/usr/bin/env python3
"""Self-test for tools/b6trace_check.py and tools/ko_layout.py (synthetic data, no device data):
template properties (window sizes, gate clock per data line, start pulse on lines 1-2), a synthetic frame built
to the spec passes, a corrupted control bit / byte 0 / drive outside the window / value 3 fail, idle frame
checks, drive-map decoding order (4 px per clock MSB first), events summary, ko_layout on a minimal ELF."""
import io
import os
import struct
import sys
import tempfile
from contextlib import redirect_stdout

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import b6trace_check as C  # noqa: E402
import ko_layout as K  # noqa: E402


def frame_bytes(tmpl, drive=None):
    ltl, ftl = C.dims()
    buf = bytearray(ltl * ftl * 3)
    buf[2::3] = tmpl
    if drive:
        for (y, x), v in drive.items():
            buf[(y * ltl + x) * 3 + 1] = v
    return buf


def pack(kind, frame, data):
    return C.HDR.pack(b"B6FR", kind, frame, frame % 10 if kind == 0 else 11, 123, len(data), 0) + bytes(data)


def elf_with_this_module(size, name_off, relocs):
    """Minimal ELF64 with .gnu.linkonce.this_module and its .rela section."""
    names = b"\0.shstrtab\0.gnu.linkonce.this_module\0.rela.gnu.linkonce.this_module\0"
    tm = bytearray(size)
    tm[name_off:name_off + 4] = b"test"
    rela = b"".join(struct.pack("<QQq", o, 0x101, 0) for o in relocs)
    body = names + bytes(tm) + rela
    shoff = 64 + len(body)
    hdr = bytearray(64)
    hdr[:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<Q", hdr, 0x28, shoff)
    struct.pack_into("<HHH", hdr, 0x3a, 64, 4, 1)
    def sh(name, off, sz, typ=1):
        return struct.pack("<IIQQQQIIQQ", name, typ, 0, 0, off, sz, 0, 0, 1, 0)
    n_tm, n_rela = names.index(b".gnu.linkonce.this_module"), names.index(b".rela.gnu.linkonce.this_module")
    secs = sh(0, 0, 0, 0) + sh(1, 64, len(names), 3) + sh(n_tm, 64 + len(names), size) + \
        sh(n_rela, 64 + len(names) + size, len(rela), 4)
    return bytes(hdr) + body + secs


def main():
    ltl, ftl = C.dims()
    assert (ltl, ftl) == (432, 1089)
    tmpl = C.template()
    x0, x1, y0, y1 = C.drive_window()
    assert (x1 - x0) * 4 == 1448 and y1 - y0 == 1072
    # data enable exactly over the data window, gate clock once per line, start pulse only on lines 1-2
    assert sum(1 for v in tmpl if v & 0x08) == 362 * 1072
    for y in (0, 5, 600, y1 - 1):
        assert sum(1 for x in range(ltl) if tmpl[y * ltl + x] & 0x10) == 288, y
    assert not any(tmpl[y1 * ltl + x] & 0x10 for x in range(ltl))
    assert {y for y in range(ftl) for x in range(ltl) if tmpl[y * ltl + x] & 0x20} == {1, 2}
    assert {y for y in range(ftl) for x in range(ltl) if tmpl[y * ltl + x] & 0x03} == {0}
    assert all(v < 0x40 for v in tmpl)

    good = frame_bytes(tmpl, {(y0, x0): 0b01100000, (y0 + 1, x1 - 1): 0b00000010})
    r = C.check_frame(good, 0, tmpl)
    assert r["ctrl_mismatch"] == 0 and r["byte0_nonzero"] == 0 and r["drive_outside"] == 0, r
    assert r["drive_hist"][1] == 1 and r["drive_hist"][2] == 2 and r["drive_hist"][3] == 0, r
    m = C.drive_map(good)
    w = (x1 - x0) * 4
    assert m[0:4] == bytes([1, 2, 0, 0]) and m[w + w - 1] == 2, (m[0:4], m[2 * w - 1])

    bad = bytearray(good)
    bad[2] ^= 0x10
    assert C.check_frame(bad, 0, tmpl)["ctrl_mismatch"] == 1
    bad = bytearray(good)
    bad[0] = 1
    assert C.check_frame(bad, 0, tmpl)["byte0_nonzero"] == 1
    bad = frame_bytes(tmpl, {(0, 0): 0x40})
    assert C.check_frame(bad, 0, tmpl)["drive_outside"] == 1
    r = C.check_frame(frame_bytes(tmpl, {(y0, x1): 0x55, (y0, x1 + C.PAD_CLOCKS - 1): 0x55}), 0, tmpl)
    assert r["drive_pad"] == 2 and r["drive_outside"] == 0, r
    assert C.check_frame(frame_bytes(tmpl, {(y0, x1 + C.PAD_CLOCKS): 0x55}), 0, tmpl)["drive_outside"] == 1
    bad = frame_bytes(tmpl, {(y0, x0): 0xc0})
    assert C.check_frame(bad, 0, tmpl)["drive_hist"][3] == 1
    assert C.check_frame(bytes(ltl * ftl * 3), 1, tmpl)["idle_nonzero"] == 0
    assert C.check_frame(bytes([1]) + bytes(ltl * ftl * 3 - 1), 1, tmpl)["idle_nonzero"] == 1

    with tempfile.TemporaryDirectory() as t:
        f = os.path.join(t, "frames")
        e = os.path.join(t, "events")
        open(f, "wb").write(pack(0, 7, good) + pack(1, 0, bytes(ltl * ftl * 3)))
        open(e, "w").write("1 PWRREQ 1 0\n2 SET 0x01 0xaf\n3 FRAME 7 7\n4 IDLE 0 11\n")
        out = io.StringIO()
        with redirect_stdout(out):
            rc = C.main([f, "--events", e, "--pgm", os.path.join(t, "pgm")])
        assert rc == 0 and "spec check: OK" in out.getvalue() and "events: 1 frames" in out.getvalue(), out.getvalue()
        assert os.path.getsize(os.path.join(t, "pgm", "frame0007.pgm")) > 1448 * 1072
        open(f, "wb").write(pack(0, 8, bad))
        with redirect_stdout(io.StringIO()):
            assert C.main([f]) == 1

    assert K.layout(elf_with_this_module(0x3c0, 0x18, [0x368, 0x170])) == "this_module 0x3c0 name 0x18 relocs 0x170 0x368"
    print("b6trace_check / ko_layout self-test OK")


if __name__ == "__main__":
    sys.exit(main())
