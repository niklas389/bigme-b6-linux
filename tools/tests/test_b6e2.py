#!/usr/bin/env python3
"""Self-test for initramfs/b6e2.c (E2a test client, docs/m4-display-safety.md "E2 review and plan").

b6e2 checks every update of the e-ink engine against its own model (engine rules + the fast generator of
eink_core.c). This test checks that model independently on the host, on a synthetic waveform with all slots b6e2
uses (no Bigme data):
  * the engine rules (first update INIT at range 13 full screen, full refresh, unknown areas after a failed update
    forcing GC16 over their union, auto = DU only if new and last are black/white in the aligned area, temperature
    range, damage rectangle -> layer rotation, XRGB8888 luma) are re-implemented here in Python;
  * the frames of every step come from the reference path `eink_host frames` (eink_frame, which test_eink_core.py
    checks byte for byte against tools/eink_frames.py), and their FNV must equal what `b6e2 model` prints.
Also: b6e2 builds with -Werror under ASan/UBSan, refuses a broken waveform, and its run mode refuses without the
power-stub engine (no debugfs here).
"""
import os
import random
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
import eink_frames as E  # noqa: E402
import test_awf_dump as TA  # noqa: E402

SRC = os.path.join(ROOT, "mainline", "eink")
CFLAGS = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
          "-fno-sanitize-recover=all", "-I", SRC]
LW, LH = 1448, 1072
SW, SH = LH, LW
SLOT = {"init": 0, "gc16": 1, "du": 3, "gl16": 9, "glr16": 10}
NFRAMES = {"init": 4, "gc16": 3, "du": 2, "gl16": 3, "glr16": 2}
TEMPS = [3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 33, 36, 39, 42]   # 14 ranges: INIT uses range 13

# the script of b6e2.c: name, x1, y1, x2, y2, kind, waveform, full, clip, xrgb, fault
SCRIPT = [
    ("modeset: first update is INIT", 0, 0, SW, SH, 0, "auto", 0, 0, 0, 0),
    ("gc16 ramp", 100, 200, 700, 900, 2, "gc16", 0, 1, 0, 0),
    ("auto black on white -> du", 300, 1000, 500, 1100, 1, "auto", 0, 1, 0, 0),
    ("auto ramp -> gc16", 600, 1100, 1000, 1400, 2, "auto", 0, 1, 0, 0),
    ("gl16 noise", 50, 50, 250, 150, 3, "gl16", 0, 1, 0, 0),
    ("glr16 noise", 800, 40, 1060, 180, 3, "glr16", 0, 1, 0, 0),
    ("du explicit", 10, 1200, 90, 1440, 1, "du", 0, 1, 0, 0),
    ("full refresh gc16", 400, 400, 410, 410, 0, "gc16", 1, 1, 0, 0),
    ("xrgb8888 whole plane auto", 0, 0, SW, SH, 3, "auto", 0, 0, 1, 0),
    ("fault: copy skipped -> underrun", 200, 300, 600, 600, 2, "gc16", 0, 1, 1, 1),
    ("after underrun: du forced gc16", 500, 500, 700, 700, 1, "du", 0, 1, 1, 0),
    ("fault: vblanks stalled -> watchdog", 100, 900, 300, 1100, 2, "gc16", 0, 1, 1, 1),
    ("after watchdog: auto forced gc16", 150, 950, 200, 1000, 0, "auto", 0, 1, 1, 0),
    ("disable during update", 700, 200, 1000, 500, 2, "gc16", 0, 1, 1, 0),
]


# the E2b steps of b6e2.c: name, x1, y1, x2, y2, kind, waveform
ESTEPS = {
    "init": (0, 0, SW, SH, 0, "init"), "white": (0, 0, SW, SH, 0, "gc16"), "ramp": (0, 0, SW, SH, 4, "gc16"),
    "square": (436, 624, 636, 824, 1, "du"), "unsquare": (436, 624, 636, 824, 0, "du"),
    "text": (100, 1080, 972, 1320, 5, "gl16"), "textr": (100, 1080, 972, 1320, 6, "glr16"),
}


def waveform(seed=7):
    rnd = random.Random(seed)
    blocks, slots = [], []
    for name, slot in SLOT.items():
        tables = [TA.table([[rnd.randrange(3) for _ in range(1024)] for _ in range(NFRAMES[name] + ti % 2)])
                  for ti in range(len(TEMPS))]
        blocks.append(TA.block(tables))
        slots.append(slot)
    p = bytearray(0xe0)
    p[0] = 5
    p[1:1 + 8] = b"test e2a"
    p[0x80:0x80 + len(TEMPS)] = bytes(TEMPS)
    pos = 0xe0
    for slot, b in zip(slots, blocks):
        struct.pack_into("<I", p, 0xa0 + 4 * slot, pos)
        pos += len(b)
    return bytes(p + b"".join(blocks))


def nframes(name, ti):
    return NFRAMES[name] + ti % 2


def temp_range(t):
    t = min(max(t, 1), 48)
    i = 0
    while i + 1 < len(TEMPS) and TEMPS[i + 1] < t:
        i += 1
    return min(i, 13)


def pixel(kind, x, y, x1, x2):
    if kind == 0:
        return 0xff
    if kind == 1:
        return 0
    if kind == 2:
        return ((x - x1) * 16 // (x2 - x1)) * 17
    if kind == 4:
        return (y * 16 // SH) * 17
    if kind in (5, 6):
        cx, cy, gx, gy = x // 14, y // 24, x % 14, y % 24
        h = ((cx * 2654435761) ^ (cy * 40503) ^ (0x9e37 if kind == 6 else 0)) & 0xffffffff
        h ^= h >> 13
        on = 2 <= gx < 12 and 4 <= gy < 20 and h % 7 and (h >> ((gx - 2) // 2 + 5 * ((gy - 4) // 4))) & 1
        return 0 if on else 0xff
    return (x * 7 + y * 3) & 0xff


def luma(v):
    r, g, b = v, 255 - v, v ^ 0x5a
    return (76 * r + 150 * g + 29 * b) >> 8


def rect_layer(x1, y1, x2, y2):
    """screen [x1,x2) x [y1,y2) -> inclusive layer rect (l, t, r, b)"""
    return (y1, LH - x2, y2 - 1, LH - 1 - x1)


def union(a, b):
    return (min(a[0], b[0]), min(a[1], b[1]), max(a[2], b[2]), max(a[3], b[3]))


def overlap(a, b):
    return a[0] <= b[2] and b[0] <= a[2] and a[1] <= b[3] and b[1] <= a[3]


class Sim:
    """The engine rules of mtk_eink.c, written independently of b6e2.c's model."""

    def __init__(self):
        self.screen = bytearray([0xff]) * (SW * SH)          # what the engine reads (8 bit)
        self.b8 = bytearray(SW * SH)                          # contents of the two buffers (8 bit / luma)
        self.b32 = bytearray(SW * SH)
        self.cur = bytearray([0xff]) * (LW * LH)
        self.last = bytearray([0xf0]) * (LW * LH)
        self.known = False
        self.unk = None

    def draw(self, buf, x1, y1, x2, y2, kind, xrgb):
        for y in range(y1, y2):
            row = y * SW
            for x in range(x1, x2):
                v = pixel(kind, x, y, x1, x2)
                buf[row + x] = luma(v) if xrgb else v

    def copy(self, buf, x1, y1, x2, y2):
        for cy in range(y1, y2):
            for cx in range(x1, x2):
                self.cur[(LH - 1 - cx) * LW + cy] = buf[cy * SW + cx]

    def bw(self, area):
        l, t, r, b = E.align(area) if hasattr(E, "align") else area
        for y in range(t, b + 1):
            for x in range(l, r + 1):
                i = y * LW + x
                n, la = self.cur[i], self.last[i]
                if 0x10 <= n < 0xf0 or la not in (0, 0xf0):
                    return False
        return True

    def update(self, area, wf, full, temp, fail):
        forced = False
        if not self.known:
            wf, forced = "init", True
        if full or wf == "init":
            area = (0, 0, LW - 1, LH - 1)
        if self.unk and overlap(area, self.unk) and wf != "init":
            area, wf, forced = union(area, self.unk), "gc16", True
        if wf == "auto":
            wf = "du" if self.bw(area) else "gc16"
        ti = 13 if wf == "init" else temp_range(temp)
        res = {"wf": wf, "forced": forced, "area": area, "range": ti, "n": nframes(wf, ti), "old": bytes(self.last),
               "new": bytes(self.cur), "fail": fail}
        l, t, r, b = E.align(area)
        for y in range(t, b + 1):
            for x in range(l, r + 1):
                i = y * LW + x
                self.last[i] = self.cur[i] & 0xf0
        if fail:
            self.unk = union(self.unk, area) if self.unk else area
        else:
            self.known = True
            if self.unk and area[0] <= self.unk[0] and area[2] >= self.unk[2] and area[1] <= self.unk[1] \
                    and area[3] >= self.unk[3]:
                self.unk = None
        return res


def main():
    with tempfile.TemporaryDirectory() as d:
        b6e2, host = os.path.join(d, "b6e2"), os.path.join(d, "eink_host")
        subprocess.run(["cc", *CFLAGS, "-o", b6e2, os.path.join(ROOT, "initramfs", "b6e2.c"),
                        os.path.join(SRC, "eink_core.c")], check=True)
        subprocess.run(["cc", *CFLAGS, "-o", host, os.path.join(SRC, "eink_core.c"),
                        os.path.join(SRC, "eink_host.c")], check=True)
        wfp = os.path.join(d, "wf.bin")
        open(wfp, "wb").write(waveform())
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0", B6E2_WF=wfp, B6E2_DBG=os.path.join(d, "nodbg"))
        temp = 22
        out = subprocess.run([b6e2, "model", str(temp)], capture_output=True, text=True, env=env, check=True).stdout
        steps = [ln for ln in out.splitlines() if ln.startswith("step ")]
        assert len(steps) == len(SCRIPT), out

        sim = Sim()
        for i, (s, line) in enumerate(zip(SCRIPT, steps)):
            name, x1, y1, x2, y2, kind, wf, full, clip, xrgb, fault = s
            assert line.startswith("step %d %s: " % (i, name)), (line, name)
            buf = sim.b32 if xrgb else sim.b8
            if xrgb and i and not SCRIPT[i - 1][9]:
                sim.draw(buf, 0, 0, SW, SH, 3, True)
            sim.draw(buf, x1, y1, x2, y2, kind, xrgb)
            whole = full or not clip
            if whole:
                sim.copy(buf, 0, 0, SW, SH)
                area = (0, 0, LW - 1, LH - 1)
            else:
                sim.copy(buf, x1, y1, x2, y2)
                area = rect_layer(x1, y1, x2, y2)
            x = sim.update(area, wf, full, temp, fault)
            # frames from the reference generator
            o, n, f = (os.path.join(d, k) for k in ("old", "new", "frames"))
            open(o, "wb").write(x["old"])
            open(n, "wb").write(x["new"])
            r = subprocess.run([host, "frames", wfp, str(SLOT[x["wf"]]), str(x["range"]), o, n, f,
                                *map(str, x["area"])], capture_output=True, text=True, env=env, check=True)
            assert r.stdout.startswith("frames %d " % x["n"]), (name, r.stdout)
            fnv = E.fnv64(open(f, "rb").read())
            exp = "waveform %s%s area %d %d %d %d range %d frames %d fnv %016x%s" % (
                x["wf"], " (forced)" if x["forced"] else "", *x["area"], x["range"], x["n"], fnv,
                " fail" if x["fail"] else "")
            got = line[len("step %d %s: " % (i, name)):]
            assert got == exp, "step %d %s\n  b6e2 %s\n  sim  %s" % (i, name, got, exp)

        # expectations the script is meant to exercise
        got = {s[0]: ln[len("step %d %s: " % (i, s[0])):] for i, (s, ln) in enumerate(zip(SCRIPT, steps))}
        assert got["modeset: first update is INIT"].startswith("waveform init (forced) area 0 0 1447 1071 range 13")
        assert got["auto black on white -> du"].startswith("waveform du ")
        assert got["auto ramp -> gc16"].startswith("waveform gc16 ")
        assert got["after underrun: du forced gc16"].startswith("waveform gc16 (forced) ")
        assert got["after watchdog: auto forced gc16"].startswith("waveform gc16 (forced) ")
        assert got["full refresh gc16"].startswith("waveform gc16 area 0 0 1447 1071 ")

        # E2b steps: the same independent check (one process, partial steps after a full-screen first step)
        order = ["init", "ramp", "white", "square", "unsquare", "text", "textr"]
        out = subprocess.run([b6e2, "stepmodel", str(temp), *order], capture_output=True, text=True, env=env,
                             check=True).stdout.splitlines()
        assert len(out) == len(order), out
        sim = Sim()
        for i, (name, line) in enumerate(zip(order, out)):
            x1, y1, x2, y2, kind, wf = ESTEPS[name]
            sim.draw(sim.b8, x1, y1, x2, y2, kind, False)
            sim.copy(sim.b8, x1, y1, x2, y2)
            x = sim.update(rect_layer(x1, y1, x2, y2), wf, 0, temp, 0)
            o, n, f = (os.path.join(d, k) for k in ("old", "new", "frames"))
            open(o, "wb").write(x["old"])
            open(n, "wb").write(x["new"])
            subprocess.run([host, "frames", wfp, str(SLOT[x["wf"]]), str(x["range"]), o, n, f, *map(str, x["area"])],
                           capture_output=True, text=True, env=env, check=True)
            exp = "step %d %s: waveform %s%s area %d %d %d %d range %d frames %d fnv %016x" % (
                i, name, x["wf"], " (forced)" if x["forced"] else "", *x["area"], x["range"], x["n"],
                E.fnv64(open(f, "rb").read()))
            assert line == exp, "\n  b6e2 %s\n  sim  %s" % (line, exp)
        assert out[3].startswith("step 3 square: waveform du area 624 436 823 635 ")
        # the text pattern is black/white and not trivial
        vals = [pixel(5, x, y, 100, 972) for y in range(1080, 1320, 3) for x in range(100, 972, 3)]
        assert set(vals) == {0, 0xff} and 0.1 < vals.count(0) / len(vals) < 0.5, vals.count(0) / len(vals)
        for bad in (["square"], ["init", "nosuch"]):
            r = subprocess.run([b6e2, "stepmodel", "22", *bad], capture_output=True, text=True, env=env)
            assert r.returncode == 2 and "refused" in r.stdout, (bad, r.stdout)
        r = subprocess.run([b6e2, "steps", "init"], capture_output=True, text=True, env=env)
        if not os.path.exists("/dev/b6-epd-pmic"):
            assert r.returncode == 2 and "refused" in r.stdout, r.stdout     # no engine debugfs here

        # a waveform with a drive value 3 is refused before anything else
        bad = bytearray(waveform())
        m = re.search(rb"test e2a", bad)
        assert m
        first_table = struct.unpack_from("<I", bad, 0xa0)[0] + 128 + 4
        bad[first_table + 100] = 3
        open(wfp, "wb").write(bad)
        r = subprocess.run([b6e2, "model", "22"], capture_output=True, text=True, env=env)
        assert r.returncode == 1 and "not valid" in r.stdout, (r.returncode, r.stdout)
        # run mode refuses without the power-stub engine's debugfs
        open(wfp, "wb").write(waveform())
        r = subprocess.run([b6e2, "run"], capture_output=True, text=True, env=env)
        if not os.path.exists("/dev/b6-epd-pmic"):
            assert r.returncode == 2 and "refused" in r.stdout, (r.returncode, r.stdout)
    print("ok")


if __name__ == "__main__":
    main()
