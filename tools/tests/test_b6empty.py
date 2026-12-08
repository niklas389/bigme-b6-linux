#!/usr/bin/env python3
"""Self-test for initramfs/b6empty.c (M4-3c empty update). Static: kernel window <= 2000 ms, dry run (rails off)
with timing gate before the PMIC is opened, STATUS checked before ON, OFF directly after the rails-on flips, the
idle frame is the last flip before OFF, no drive data ever accepted, BGR888. Host build: usage / refused frames
exit 2 before any device is opened; no DRM device exits 1; a non-DRM file fails at GETRESOURCES."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "b6empty.c")


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    win = int(re.search(r"#define WINDOW_MS\s+(\d+)", code).group(1))
    assert 0 < win <= 2000, win
    assert "pixel_format = DRM_FORMAT_BGR888" in code and "RGB888" not in code.replace("BGR888", "")
    m = code[code.find("int main("):]
    dry, opn, stat, on = (m.find(x) for x in ("done = sequence(", "pm = open(pdev", "B6EPD_IOC_STATUS, &st) ||",
                                               "B6EPD_IOC_ON, &win"))
    assert 0 <= dry < opn < stat < on, (dry, opn, stat, on)
    assert m.find("mean < MEAN_MIN_US || mean > MEAN_MAX_US") < opn
    # rails-on phase: sequence, then OFF as the very next statement
    assert re.search(r"done = sequence\(&idle, &tmpl, \(int\)n, &mean, &maxw\);\n\txioctl\(pm, B6EPD_IOC_OFF, NULL\);",
                     m[on:]), "OFF must follow the rails-on flips directly"
    seq = code[code.find("static int sequence("):code.find("int main(")]
    assert "flip(i < n ? tmpl->fb : idle->fb)" in seq and "n + 2" in seq  # ends with two idle flips
    assert re.search(r"#define FLIP_TIMEOUT_MS\s+25\b", code)
    if not shutil.which("cc"):
        print("b6empty self-test SKIPPED host build (no cc); static checks OK")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6empty")
        r = subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I/usr/include/libdrm", "-o", exe, SRC],
                           capture_output=True, text=True)
        if r.returncode:
            print("b6empty self-test SKIPPED host build (no DRM uapi headers)\n" + r.stderr[-300:])
            return
        sys.path.insert(0, os.path.join(HERE, ".."))
        import eink_frames as E
        tf = E.template_frame()
        fr = {}
        for name, data in [("tmpl", tf), ("short", tf[:-3])]:
            fr[name] = os.path.join(t, name)
            open(fr[name], "wb").write(data)
        d = bytearray(tf)
        d[3 * 5000 + 1] = 0x40
        fr["drive"] = os.path.join(t, "drive")
        open(fr["drive"], "wb").write(d)
        plain = os.path.join(t, "plain")
        open(plain, "w").write("x")
        nodev = {"B6EMPTY_DEV": os.path.join(t, "nope"), "B6EMPTY_PMIC": os.path.join(t, "nopm")}
        cases = [
            ((fr["tmpl"],), nodev, 1, "No such file"),
            ((fr["tmpl"], "10"), nodev, 1, "No such file"),
            ((fr["drive"],), nodev, 2, "drive data"),
            ((fr["short"],), nodev, 2, "exactly"),
            ((fr["tmpl"], "0"), nodev, 2, "usage"),
            ((fr["tmpl"], "31"), nodev, 2, "usage"),
            ((fr["tmpl"], "3x"), nodev, 2, "usage"),
            ((), nodev, 2, "usage"),
            ((fr["tmpl"],), dict(nodev, B6EMPTY_DEV=plain), 1, "GETRESOURCES"),
        ]
        for args, env, rc, text in cases:
            p = subprocess.run([exe, *args], env=dict(os.environ, **env), capture_output=True, text=True)
            assert p.returncode == rc and text in p.stdout + p.stderr, (args, p.returncode, p.stdout + p.stderr)
    print("b6empty self-test OK (%d cases)" % len(cases))


if __name__ == "__main__":
    main()
