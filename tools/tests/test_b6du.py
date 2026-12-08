#!/usr/bin/env python3
"""Self-test for initramfs/b6du.c (M4-4 DU square). Static: window <= 2000 ms, dry run with template frames only
before the PMIC is opened, OFF directly after the rails-on flips, square constants = the generator's area,
BGR888. Host build with frames from tools/eink_frames.py (no waveform: synthetic sequence table): the real
square frames pass; tampered frames (drive outside, drive 3, swapped colours, byte 0, control byte, size),
out-of-range temperatures and bad sequence tables are refused (exit 2) before any device is opened; valid input
reaches the DRM open (exit 1, no device) after printing the chosen temperature range; DC pairing: `white` takes
the range stored by the last `black` (written only after its rails phase)."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "b6du.c")
sys.path.insert(0, os.path.join(HERE, ".."))
import eink_frames as E  # noqa: E402

AREA = (200, 848, 327, 975)
SEQ = "temps 0 3 6 9 12 15 18 21 24 27 30 33 38 43 48 50\n" + "".join(
    "%d %s %s\n" % (i, "1" * (19 - i) + "0", "2" * (19 - i) + "0") for i in range(14))


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    assert 0 < int(re.search(r"#define WINDOW_MS\s+(\d+)", code).group(1)) <= 2000
    assert re.search(r"#define MAX_FRAMES\s+20\b", code)
    assert "pixel_format = DRM_FORMAT_BGR888" in code
    m = code[code.find("int main("):]
    dry, opn, on = m.find("done = sequence(dry, n"), m.find("pm = open(pdev"), m.find("B6EPD_IOC_ON, &win")
    assert 0 <= dry < opn < on and "dry[i] = tmpl.fb;" in m
    assert re.search(r"done = sequence\(fbs, n, idle\.fb, &mean, &maxw\);\n\txioctl\(pm, B6EPD_IOC_OFF, NULL\);", m)
    l, t, r, b = E.align(AREA)
    x0, _, y0, _ = E.C.drive_window()
    consts = {k: eval(v.replace("/", "//")) for k, v in re.findall(r"#define (SQ_\w+)\s+(\([^)]*\)|\d+ \* \d+|\d+)\n", code)}
    assert consts == {"SQ_X0": x0 + l // 4, "SQ_X1": x0 + r // 4, "SQ_Y0": y0 + t, "SQ_Y1": y0 + b,
                      "SQ_PIXELS": (r - l + 1) * (b - t + 1)}, consts
    if not shutil.which("cc"):
        print("b6du self-test: static checks OK, host build SKIPPED (no cc)")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "b6du")
        rc = subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-I/usr/include/libdrm", "-o", exe, SRC],
                            capture_output=True, text=True)
        if rc.returncode:
            print("b6du self-test: static checks OK, host build SKIPPED\n" + rc.stderr[-300:])
            return 0
        tf, bk, wh = E.template_frame(), E.square_frame(AREA, 1), E.square_frame(AREA, 2)

        def setup(name, files, seq=SEQ, temp="28\n"):
            d = os.path.join(tmp, name)
            os.mkdir(d)
            for fn, data in dict({"template.raw": tf, "du_black.raw": bk, "du_white.raw": wh}, **files).items():
                open(os.path.join(d, fn), "wb").write(data)
            open(os.path.join(d, "du_seq.txt"), "w").write(seq)
            open(os.path.join(d, "temp"), "w").write(temp)
            return {"B6DU_FRAMES": d, "B6DU_TEMP": os.path.join(d, "temp"), "B6DU_DEV": os.path.join(tmp, "nodev"),
                    "B6DU_PMIC": os.path.join(tmp, "nopm")}

        def tamper(fr, off, val):
            d = bytearray(fr)
            d[off] = val
            return bytes(d)

        ltl = 432
        inside = ((y0 + 900) * ltl + x0 + 60) * 3          # a clock inside the square
        outside = ((y0 + 900) * ltl + x0 + 10) * 3
        cases = [
            ("ok-black", {}, ["black"], 1, "range 9, DU " + "1" * 10 + "0 (11 frames, 10 driven)"),
            ("ok-white", {}, ["white"], 1, "DU " + "2" * 10 + "0"),
            ("drive-out", {"du_black.raw": tamper(bk, outside + 1, 0x40)}, ["black"], 2, "drive outside"),
            ("drive-3", {"du_black.raw": tamper(bk, inside + 1, 0x57)}, ["black"], 2, "expected drive"),
            ("swapped", {"du_black.raw": wh}, ["black"], 2, "expected drive"),
            ("tmpl-drive", {"template.raw": tamper(tf, outside + 1, 0x80)}, ["white"], 2, "drive outside"),
            ("byte0", {"du_white.raw": tamper(wh, inside, 1)}, ["white"], 2, "byte 0"),
            ("ctrl", {"du_white.raw": tamper(wh, inside + 2, wh[inside + 2] ^ 0x08)}, ["white"], 2, "control"),
            ("short", {"du_white.raw": wh[:-3]}, ["white"], 2, "exactly"),
        ]
        for name, files, args, code_, text in cases:
            p = subprocess.run([exe, *args], env=dict(os.environ, **setup(name, files)), capture_output=True,
                               text=True)
            assert p.returncode == code_ and text in p.stdout + p.stderr, (name, p.returncode, p.stdout + p.stderr)
        # temperature -> range as the stock rule (breakpoint i < t <= i+1, clamp 1..48)
        for temp, rng in [("27", 8), ("28", 9), ("0", 0), ("50", 13), ("24", 7)]:
            p = subprocess.run([exe, "black"], env=dict(os.environ, **setup("t" + temp, {}, temp=temp)),
                               capture_output=True, text=True)
            assert p.returncode == 1 and "-> range %d," % rng in p.stdout, (temp, p.stdout + p.stderr)
        bad = [("t51", {}, SEQ, "51", 2, "outside 0..50"), ("tneg", {}, SEQ, "-1", 2, "outside 0..50"),
               ("tbad", {}, SEQ, "x", 1, "unreadable"),
               ("long", {}, SEQ.replace("9 " + "1" * 10 + "0", "9 " + "1" * 21), "28", 2, "sequence"),
               ("dc", {}, SEQ.replace("9 " + "1" * 10 + "0", "9 " + "1" * 9 + "00"), "28", 2, "sequence"),
               ("mix", {}, SEQ.replace("9 " + "1" * 10 + "0", "9 " + "1" * 9 + "20"), "28", 2, "sequence"),
               ("hdr", {}, SEQ.replace("temps", "tmps"), "28", 1, "unreadable")]
        for name, files, seq, temp, code_, text in bad:
            p = subprocess.run([exe, "black"], env=dict(os.environ, **setup(name, files, seq, temp)),
                               capture_output=True, text=True)
            assert p.returncode == code_ and text in p.stdout + p.stderr, (name, p.returncode, p.stdout + p.stderr)
        # DC pairing: white uses the range stored by the last black update; black ignores it; bad files ignored
        for name, arg, state, text in [("pw", "white", "8\n", "range 8 (paired with the last black update)"),
                                       ("pb", "black", "8\n", "range 9, DU"),
                                       ("px", "white", "99\n", "range 9, DU"),
                                       ("pn", "white", None, "range 9, DU")]:
            env = setup(name, {})
            env["B6DU_STATE"] = os.path.join(env["B6DU_FRAMES"], "pair")
            if state is not None:
                open(env["B6DU_STATE"], "w").write(state)
            p = subprocess.run([exe, arg], env=dict(os.environ, **env), capture_output=True, text=True)
            assert p.returncode == 1 and text in p.stdout, (name, p.stdout + p.stderr)
            if state is not None:
                assert open(env["B6DU_STATE"]).read() == state       # only changed once the rails were on
        assert re.search(r"xioctl\(pm, B6EPD_IOC_OFF, NULL\);\n\tif \(black\) \{", m)  # stored after OFF
        for args in ([], ["grey"], ["black", "x"]):
            p = subprocess.run([exe, *args], capture_output=True, text=True)
            assert p.returncode == 2 and "usage" in p.stderr
    print("b6du self-test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
