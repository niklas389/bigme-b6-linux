#!/usr/bin/env python3
"""Self-test for tools/eink_frames.py on synthetic data (no Bigme waveform, no device captures): index/last
quantization, temperature range, area alignment, pixel placement (line, clock, MSB-first), control template and
byte 0, the 24 px overrun into the next row for full-width updates only, area masking, screen<->layer rotation,
and build -> b6trace_check -> verify round trip through the CLI with a synthetic waveform."""
import io
import os
from array import array
import subprocess
import sys
import tempfile
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
import b6trace_check as C  # noqa: E402
import eink_frames as E  # noqa: E402
import test_awf_dump as TA  # noqa: E402


def drive_at(fr, line, px):
    """Drive value of layer pixel px (may be >= 1448: pad) on layer row `line`, read from a DSI frame."""
    ltl, _ = C.dims()
    x0, _, y0, _ = C.drive_window()
    b = fr[((y0 + line) * ltl + x0 + px // 4) * 3 + 1]
    return (b >> (6 - 2 * (px % 4))) & 3


def main():
    idx, last = E.index_map(bytes([0x00, 0xff, 0x80]), bytes([0xff, 0x00, 0x87]))
    assert list(idx) == [31, 31 << 5, (16 << 5) | 16] and last == bytes([0xf0, 0x00, 0x80])
    temps = [0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 33, 38, 43, 48, 50]
    assert E.temp_index(temps, 26) == 8 and E.temp_index(temps, 27) == 8 and E.temp_index(temps, 28) == 9
    assert E.temp_index(temps, 60) == 13
    assert E.align((517, 48, 572, 792)) == (512, 48, 575, 792) and E.align((0, 0, 1447, 1071)) == (0, 0, 1447, 1071)

    tab_f = bytes((i % 3) for i in range(1024))              # drive = index % 3
    idx = E.array("H", bytes(2 * E.LW * E.LH))               # all index 0 -> drive 0
    idx[2 * E.LW + 5] = 1                                    # row 2, px 5 -> drive 1
    idx[1 * E.LW + 3] = 2                                    # row 1, px 3 -> drive 2; also row 0 pad px 1451
    idx[700 * E.LW + 512] = 1                                # inside the aligned area (517 -> 512)
    idx[700 * E.LW + 600] = 1                                # outside the area
    fr = E.frame(tab_f, idx)
    assert drive_at(fr, 2, 5) == 1 and drive_at(fr, 1, 3) == 2 and drive_at(fr, 0, E.LW + 3) == 2
    assert drive_at(fr, 1, E.LW + 5) == 1
    ltl, ftl = C.dims()
    x0, _, y0, _ = C.drive_window()
    assert fr[((y0 + 2) * ltl + x0 + 1) * 3 + 1] == 0b00010000  # px 5 = 2nd pixel of clock 1, bits 5..4
    assert fr[2::3] == C.template() and not any(fr[0::3])
    r = C.check_frame(fr, 0, C.template())
    assert r["ctrl_mismatch"] == 0 and r["drive_outside"] == 0 and r["drive_pad"] == 2, r  # row 0 pad (row 1 px 3), row 1 pad (row 2 px 5)
    part = E.frame(tab_f, idx, area=(517, 1, 572, 800))
    assert drive_at(part, 700, 512) == 1 and drive_at(part, 700, 600) == 0 and drive_at(part, 1, 3) == 0
    assert drive_at(part, 0, E.LW + 3) == 0 and drive_at(part, 2, 5) == 0
    upd = E.update([tab_f, bytes(1024)], idx)
    assert [k for k, _ in upd] == [0, 0, 1] and not any(upd[2][1])

    screen = bytes((x * 7 + y * 3) & 0xff for y in range(E.LW) for x in range(E.LH))
    layer = E.screen_to_layer(screen)
    assert layer[0 * E.LW + 10] == screen[10 * E.LH + (E.LH - 1)]  # layer (px 10, row 0) = screen (1071, 10)
    assert E.layer_to_screen(layer) == screen

    with tempfile.TemporaryDirectory() as t:
        wf = os.path.join(t, "wf.bin")
        open(wf, "wb").write(TA.build())
        old = os.path.join(t, "old.pgm")
        new = os.path.join(t, "new.pgm")
        open(old, "wb").write(b"P5 1072 1448 255\n" + bytes([255]) * (E.LH * E.LW))
        img = bytearray([255]) * (E.LH * E.LW)
        for y in range(100, 140):
            img[y * E.LH + 200:y * E.LH + 260] = bytes(60)   # black box on the portrait screen
        open(new, "wb").write(b"P5 1072 1448 255\n" + bytes(img))
        out = os.path.join(t, "frames")
        with redirect_stdout(io.StringIO()):
            assert E.main(["build", wf, old, new, "--slot", "GC16", "--temp-index", "0", "-o", out]) == 0
            assert C.main([out]) == 0
        o = io.StringIO()
        with redirect_stdout(o):
            rc = E.main(["verify", out, wf, "--slot", "GC16", "--temp-index", "0", "--png", os.path.join(t, "s.png")])
        assert rc == 0 and "0 bytes differ, idle frame equal" in o.getvalue(), o.getvalue()
        o = io.StringIO()
        with redirect_stdout(o):
            rc = E.main(["verify", out, wf, "--slot", "GC16", "--temp-index", "0", "--old", old, "--new", new])
        assert rc == 0 and "0 bytes differ" in o.getvalue(), o.getvalue()
        with redirect_stdout(io.StringIO()):
            assert E.main(["verify", out, wf, "--slot", "GC16", "--temp-index", "0", "--old", new, "--new", old]) == 1
        # raw (M4-5): the concatenated frames of `build` without headers and idle frame; manifest line with FNV
        rawp, man = os.path.join(t, "u.raw"), os.path.join(t, "man.txt")
        with redirect_stdout(io.StringIO()):
            assert E.main(["raw", wf, "--slot", "GC16", "--temp-index", "0", "--old", old, "--new", new, "-o", rawp,
                           "--manifest", man, "--name", "gc16_t", "--kind", "temp"]) == 0
        recs = [r["data"] for r in C.read_frames(open(out, "rb").read())]
        rawd = open(rawp, "rb").read()
        assert rawd == b"".join(recs[:-1]) and not any(recs[-1])
        assert open(man).read() == "gc16_t temp 0 %d %016x\n" % (len(recs) - 1, E.fnv64(rawd))
        try:
            with redirect_stdout(io.StringIO()):
                E.main(["raw", wf, "--slot", "GC16", "--temp-index", "0", "--old", "white", "--new", "white", "-o",
                        rawp, "--manifest", man, "--name", "bad name"])
            raise AssertionError("bad manifest name accepted")
        except SystemExit:
            pass
        fr0 = next(C.read_frames(open(out, "rb").read()))["data"]
        # screen (200..259, 100..139) -> layer px = cy, row = 1071 - cx: drive "toward black" (1) in frame 0
        # unchanged white is index 30->31 (last = new & 0xf0), which the synthetic table drives toward white (2)
        assert drive_at(fr0, E.LH - 1 - 230, 120) == 1 and drive_at(fr0, E.LH - 1 - 100, 120) == 2
    # template frame (M4-2): equals a waveform frame whose drive is 0 everywhere; only control bits 0..5 in byte 2
    tf = E.template_frame()
    assert len(tf) == 432 * 1089 * 3 and tf == E.frame(bytes(1024), array("H", bytes(2 * E.LW * E.LH)))
    assert not any(tf[0::3]) and not any(tf[1::3]) and all(v & 0xc0 == 0 for v in tf[2::3]) and any(tf[2::3])
    # square frame (M4-4): equals the general generator for old white / new black-square images with a table
    # that drives index W2B; drive only inside the aligned area, no pad clocks, template and byte 0 intact
    area = (203, 848, 330, 975)                                  # aligns to 200..335
    for d in (1, 2):
        sq = E.square_frame(area, d)
        old = bytes([0xff]) * (E.LW * E.LH)
        new = bytearray(old)
        for y in range(848, 976):
            new[y * E.LW + 200:y * E.LW + 336] = bytes(136)
        gi, _ = E.index_map(bytes(v & 0xf0 for v in old), bytes(new))
        tf2 = [0] * 1024
        tf2[E.W2B] = d
        assert sq == E.frame(tf2, gi, area=area)
        assert drive_at(sq, 848, 200) == d and drive_at(sq, 975, 335) == d and drive_at(sq, 847, 200) == 0
        assert drive_at(sq, 900, 199) == 0 and drive_at(sq, 900, 336) == 0 and drive_at(sq, 976, 250) == 0
        assert sq[2::3] == C.template() and not any(sq[0::3])
        r = C.check_frame(sq, 0, C.template())
        assert r["ctrl_mismatch"] == 0 and r["drive_outside"] == 0 and r["drive_pad"] == 0, r
        vals = {(b >> s) & 3 for b in sq[1::3] for s in (0, 2, 4, 6)}
        assert vals == {0, d}, vals
        assert sum(drive_at(sq, y, x) == d for y in (848, 900, 975) for x in range(190, 345)) == 3 * 136
    try:
        E.square_frame((1440, 0, 1450, 10), 1)
        raise AssertionError("area outside the layer accepted")
    except ValueError:
        pass
    assert E.fnv64(b"") == 0xcbf29ce484222325 and E.fnv64(b"a") == 0xaf63dc4c8601ec8c
    r16 = E.layer_to_screen(E.named_image("ramp16"))               # portrait: black left, white right, 16 bands
    assert r16[0] == 0 and r16[E.LH - 1] == 255 and len(set(r16[:E.LH])) == 16 and r16[5 * E.LH + 300] == r16[300]
    assert E.named_image("white") == bytes([255]) * (E.LW * E.LH) and not any(E.named_image("black"))
    # stock dither type 3: black stays 0, white -> 240, only B/W, grey share rises with the level; area only
    ramp = bytes(x * 255 // (E.LW - 1) for _ in range(E.LH) for x in range(E.LW))
    d = E.dither3(ramp)
    assert set(d) <= {0, 240} and d[0] == 0 and d[E.LW - 1] == 240
    share = [sum(d[y * E.LW + x] == 240 for y in range(E.LH)) / E.LH for x in (300, 724, 1100)]
    assert share[0] < share[1] < share[2] and 0.35 < share[1] < 0.65, share
    p = E.dither3(ramp, (101, 203, 700, 650))
    assert all(p[y * E.LW + x] == ramp[y * E.LW + x] for y in (202, 651) for x in range(0, E.LW, 37))
    assert all(p[y * E.LW + x] in (0, 240) for y in (203, 650) for x in range(101, 701, 13))
    # optional: byte-exact against the stock A2 capture (local data, never committed)
    cap = os.path.join(HERE, "..", "..", "work", "device", "2026-12-13_a2cap")
    wfp = os.path.join(HERE, "..", "..", "dumps", "waveform.bin")
    if os.path.exists(os.path.join(cap, "frames2")) and os.path.exists(wfp):
        r = subprocess.run([sys.executable, os.path.join(HERE, "..", "eink_frames.py"), "verify", "--slot", "A2",
                            "--temp-index", "8", "--old", os.path.join(cap, "A.pgm"), "--new",
                            os.path.join(cap, "B.pgm"), "--dither3", os.path.join(cap, "frames2"), wfp],
                           capture_output=True, text=True)
        assert r.returncode == 0 and " 0 bytes differ" in r.stdout, r.stdout + r.stderr
        print("stock A2 capture: byte-exact")
    print("eink_frames self-test OK")


if __name__ == "__main__":
    sys.exit(main())
