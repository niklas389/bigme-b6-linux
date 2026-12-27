#!/usr/bin/env python3
"""Self-test for the portable e-ink engine core (mainline/eink/eink_core.c, step E1 of docs/eink-engine.md):
builds the host harness mainline/eink/eink_host.c and checks it byte for byte against the Python reference
(tools/awf_dump.py parser, tools/b6trace_check.py control template, tools/eink_frames.py index and frames) on a
synthetic waveform: table lookup (plain and MTK-wrapped), temperature ranges, mode map, template, rotation,
full-screen / partial / full-width-band updates, the "last" image, and refusal of bad input.

With B6_WAVEFORM=dumps/waveform.bin it also compares a GC16 and a DU update on the real waveform (outputs go to a
temporary directory and are removed; nothing waveform-derived is written to the repository).
"""
import os
import random
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
import awf_dump as A  # noqa: E402
import b6trace_check as C  # noqa: E402
import eink_frames as E  # noqa: E402
import test_awf_dump as TA  # noqa: E402

SRC = os.path.join(ROOT, "mainline", "eink")
CFLAGS = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wvla", "-Wframe-larger-than=2048",
          "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def build(d):
    exe = os.path.join(d, "eink_host")
    subprocess.run(["cc", *CFLAGS, "-o", exe, os.path.join(SRC, "eink_core.c"), os.path.join(SRC, "eink_host.c")],
                   check=True)
    return exe


def run(exe, *args, ok=True, fast=False):
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0")   # the CLI exits right after use
    env.pop("EINK_FAST", None)
    if fast:
        env["EINK_FAST"] = "1"                               # eink_frame_init + eink_frame_rows
    r = subprocess.run([exe, *map(str, args)], capture_output=True, text=True, env=env)
    if ok and r.returncode:
        raise AssertionError("%s %s: %d %s" % (exe, args, r.returncode, r.stderr))
    return r


def check_update(exe, d, wfpath, wf, slot, ti, old, new, area=None, fast=False):
    o, n, out = (os.path.join(d, x) for x in ("old", "new", "out"))
    open(o, "wb").write(old)
    open(n, "wb").write(new)
    r = run(exe, "frames", wfpath, A.SLOTS.index(slot), ti, o, n, out, *(area or ()), fast=fast)
    tab = E.table(wf, slot, ti)
    last = bytes(v & 0xf0 for v in old)
    idx, newlast = E.index_map(last, new)
    data = open(out, "rb").read()
    fs = len(E.frame(tab[0], idx, area=area))
    assert len(data) == fs * len(tab), (len(data), fs, len(tab))
    for f in range(len(tab)):
        exp = E.frame(tab[f], idx, area=area)
        got = data[f * fs:(f + 1) * fs]
        if got != exp:
            i = next(i for i in range(fs) if got[i] != exp[i])
            raise AssertionError("%s ti %d area %s fast %s frame %d differs at byte %d" % (slot, ti, area, fast, f, i))
    if area:
        l, t, rr, b = E.align(area)
        m = bytearray(last)
        for y in range(t, b + 1):
            m[y * E.LW + l:y * E.LW + rr + 1] = newlast[y * E.LW + l:y * E.LW + rr + 1]
        newlast = bytes(m)
    assert r.stdout.split() == ["frames", str(len(tab)), "last", "%016x" % E.fnv64(newlast)], r.stdout


def main():
    rnd = random.Random(6)
    with tempfile.TemporaryDirectory() as d:
        exe = build(d)
        wf = TA.build()
        wfpath = os.path.join(d, "wf")
        open(wfpath, "wb").write(wf)
        mtk = struct.pack("<II", A.MTK_MAGIC, len(wf)) + b"waveform".ljust(0x1f8, b"\0") + wf + b"\xff" * 64
        mtkpath = os.path.join(d, "wf.mtk")
        open(mtkpath, "wb").write(mtk)

        # parser: same tables as awf_dump
        info = A.parse(wf)
        exp = ["version 5", "check 0", "temps " + " ".join(map(str, info["temps"]))]
        for b in sorted(info["blocks"], key=lambda b: A.SLOTS.index(b["slot"])):
            exp += ["%d %d %d" % (A.SLOTS.index(b["slot"]), t["temp_index"], t["frames"]) for t in b["tables"]]
        for p in (wfpath, mtkpath):
            assert run(exe, "info", p).stdout.split("\n")[:-1] == exp, run(exe, "info", p).stdout

        # panel type = part of the waveform's name (plain and MTK-wrapped); never matched past the name's end
        for p in (wfpath, mtkpath):
            for name, want in (("test.awf", 0), ("awf 1.0", 0), ("ED060KC6C1", -22), ("test.awf 1.0x", -22), ("", -22)):
                assert int(run(exe, "panel", p, name).stdout) == want, (p, name)

        # temperature ranges (stock clamp 1..48, breakpoint i < t <= i+1, max 13)
        for t in (-5, 0, 1, 9, 10, 11, 20, 21, 47, 60):
            got = int(run(exe, "range", wfpath, t).stdout)
            assert got == E.temp_index(info["temps"], min(max(t, 1), 48)), (t, got)

        # mode map (HD -> GC16, A2 from the file, built auto-clean A2 0x11 refused, unknown -> GC16)
        slot = {k: A.SLOTS.index(k) for k in A.SLOTS}
        modes = {0x01: slot["INIT"], 0x02: slot["DU"], 0xb2: slot["DU"], 0x04: slot["GC16"], 0xb0: slot["GC16"],
                 0x20: slot["GL16"], 0x40: slot["GLR16"], 0xb4: slot["GLR16"], 0x21: slot["GC16"],
                 0xb1: slot["GC16"], 0x800000b1: slot["GC16"], 0x08: slot["GC4"], 0x10: slot["A2"], 0x11: -95,
                 0xb3: slot["A2"], 0x89: slot["A2"], 0x77: slot["GC16"]}
        for m, s in modes.items():
            assert int(run(exe, "mode", m).stdout) == s, hex(m)

        # control template
        tp = os.path.join(d, "tmpl")
        run(exe, "template", tp)
        assert open(tp, "rb").read() == C.template()

        # rotation
        screen = bytes((x * 7 + y * 3) & 0xff for y in range(E.LW) for x in range(E.LH))
        sp, lp = os.path.join(d, "scr"), os.path.join(d, "lay")
        open(sp, "wb").write(screen)
        run(exe, "rotate", sp, lp)
        assert open(lp, "rb").read() == E.screen_to_layer(screen)

        # updates: random old/new images, every table of every block, full screen and areas
        old = bytes(rnd.getrandbits(8) for _ in range(E.LW * E.LH))
        new = bytes(rnd.getrandbits(8) for _ in range(E.LW * E.LH))
        for b in info["blocks"]:
            for t in b["tables"]:
                check_update(exe, d, wfpath, wf, b["slot"], t["temp_index"], old, new)
        gc = "GC16"
        for area in [(517, 48, 572, 792), (0, 100, 1447, 300), (0, 1000, 1447, 1071), (1440, 0, 1447, 1071),
                     (0, 0, 7, 0), (3, 5, 1446, 1070), (0, 0, 1447, 0), (0, 1071, 1447, 1071)]:
            check_update(exe, d, wfpath, wf, gc, 0, old, new, area)
            check_update(exe, d, wfpath, wf, gc, 0, old, new, area, fast=True)    # fast path, stale buffer
        for b in info["blocks"]:
            for t in b["tables"]:
                check_update(exe, d, wfpath, wf, b["slot"], t["temp_index"], old, new, fast=True)

        # refusals
        o, n = os.path.join(d, "old"), os.path.join(d, "new")
        assert run(exe, "frames", wfpath, slot["GC16"], 0, o, n, os.path.join(d, "x"), 10, 5, 9, 5,
                   ok=False).returncode == 1                                 # l > r
        assert run(exe, "frames", wfpath, slot["GC16"], 0, o, n, os.path.join(d, "x"), 0, 0, 1448, 5,
                   ok=False).returncode == 1                                 # r outside the layer
        assert run(exe, "frames", wfpath, slot["DU"], 0, o, n, os.path.join(d, "x"),
                   ok=False).returncode == 1                                 # slot absent
        # a drive value of 3 anywhere in a table is refused by eink_wf_check
        info0 = A.parse(wf)
        t0 = info0["blocks"][0]["tables"][0]
        bad3 = bytearray(wf)
        bad3[t0["offset"] + 4 + 517] = 3
        b3 = os.path.join(d, "bad3")
        open(b3, "wb").write(bad3)
        assert run(exe, "info", b3).stdout.split("\n")[1] == "check -22"
        obf = bytearray(wf)
        obf[0] = 0x37
        op = os.path.join(d, "obf")
        open(op, "wb").write(obf)
        r = run(exe, "info", op, ok=False)
        assert r.returncode == 1 and "-95" in r.stderr, r.stderr
        trunc = os.path.join(d, "trunc")
        open(trunc, "wb").write(wf[:-100])                                   # last table runs past the end
        assert "error -22" in run(exe, "info", trunc).stdout
        open(trunc, "wb").write(wf[:0x90])
        assert run(exe, "info", trunc, ok=False).returncode == 1
        bad = bytearray(mtk)
        struct.pack_into("<I", bad, 4, len(wf) + 1000)                       # MTK size past the end
        open(trunc, "wb").write(bad)
        assert run(exe, "info", trunc, ok=False).returncode == 1

        real = os.environ.get("B6_WAVEFORM")
        if real:
            rwf = A.load(open(real, "rb").read())
            assert run(exe, "info", real).stdout.split("\n")[1] == "check 0"      # real waveform: drives 0..2 only
            assert run(exe, "panel", real, "ED060KC6C1").stdout == "0\n"
            ramp = E.named_image("ramp16")
            white = bytes([0xff]) * (E.LW * E.LH)
            check_update(exe, d, real, rwf, "GC16", 8, white, ramp)
            check_update(exe, d, real, rwf, "DU", 9, ramp, white, (200, 848, 327, 975))
            check_update(exe, d, real, rwf, "GC16", 8, white, ramp, fast=True)
            check_update(exe, d, real, rwf, "DU", 9, ramp, white, (200, 848, 327, 975), fast=True)
            print("real waveform: GC16 r8 and DU r9 match")
    print("ok")


if __name__ == "__main__":
    main()
