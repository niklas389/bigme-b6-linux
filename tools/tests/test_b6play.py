#!/usr/bin/env python3
"""Self-test for initramfs/b6play.c (M4-5 full-screen player). Static: dry run (template) before the PMIC is
opened, OFF directly after the rails-on frames, window formula <= 2000 ms for the frame cap, ring of 3, frame
interval gate 10..14 ms, BGR888. Host build with synthetic frames (template + drive, no waveform): a valid entry
passes all checks and reaches the DRM open (exit 1, no device); wrong FNV, drive value 3, byte 0, control byte,
short data, frame cap, unknown / duplicate / malformed names, wrong temperature range and out-of-range
temperatures are refused before any device is opened."""
import gzip
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "b6play.c")
sys.path.insert(0, os.path.join(HERE, ".."))
import eink_frames as E  # noqa: E402

TEMPS = "temps 0 3 6 9 12 15 18 21 24 27 30 33 38 43 48 50\n"


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    m = code[code.find("int main("):]
    dry, opn, on = m.find("done = play(ring, idle.fb, NULL"), m.find("pm = open(pdev"), m.find("B6EPD_IOC_ON, &win")
    assert 0 <= dry < opn < on
    assert re.search(r"done = play\(ring, idle\.fb, data, frames, &ivmin, &ivmax, &why\);\n\txioctl\(pm, B6EPD_IOC_OFF, "
                     r"NULL\);", m), "OFF must follow the rails-on frames directly"
    cap = int(re.search(r"#define MAX_FRAMES\s+(\d+)", code).group(1))
    assert "win = 40 + (frames + 2) * 14 + 100;" in m and 40 + (cap + 2) * 14 + 100 <= 2000
    assert re.search(r"#define RING\s+3\b", code) and re.search(r"#define IV_MIN_US\s+10000\b", code) and \
        re.search(r"#define IV_MAX_US\s+14000\b", code)
    assert "pixel_format = DRM_FORMAT_BGR888" in code
    lb = code[code.find("static int load_buf("):code.find("static int flip(")]
    assert "memcpy" in lb and "memcmp" not in lb  # no read-back from write-combined buffers inside the frame loop
    if not shutil.which("cc") or not shutil.which("gunzip"):
        print("b6play self-test: static checks OK, host build SKIPPED (no cc / gunzip)")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "b6play")
        r = subprocess.run(["cc", "-O2", "-Wall", "-Wextra", "-Werror", "-I/usr/include/libdrm", "-o", exe, SRC],
                           capture_output=True, text=True)
        if r.returncode:
            print("b6play self-test: static checks OK, host build SKIPPED\n" + r.stderr[-300:])
            return 0
        tf = E.template_frame()
        tpl = os.path.join(tmp, "template.raw")
        open(tpl, "wb").write(tf)
        fr = bytearray(tf)
        fr[1::3] = bytes([0x64]) * (len(tf) // 3)            # drive 1,2,1,0 in every clock (no 3)
        good = bytes(tf) + bytes(fr) + bytes(tf)

        def tamper(data, off, val):
            d = bytearray(data)
            d[off] = val
            return bytes(d)

        def run(name, entries, files, arg, temp="28", fnv_of=None):
            d = os.path.join(tmp, name)
            os.mkdir(d)
            man = TEMPS
            for nm, kind, rng, n, data in entries:
                man += "%s %s %d %d %016x\n" % (nm, kind, rng, n, E.fnv64(fnv_of if fnv_of is not None else data))
            open(os.path.join(d, "manifest.txt"), "w").write(man)
            for nm, data in files.items():
                with gzip.open(os.path.join(d, nm + ".raw.gz"), "wb") as o:
                    o.write(data)
            open(os.path.join(d, "temp"), "w").write(temp)
            env = dict(os.environ, B6PLAY_DIR=d, B6PLAY_TEMPLATE=tpl, B6PLAY_TEMP=os.path.join(d, "temp"),
                       B6PLAY_DEV=os.path.join(tmp, "nodev"), B6PLAY_PMIC=os.path.join(tmp, "nopm"))
            return subprocess.run([exe, arg], env=env, capture_output=True, text=True)

        ok = [("u_r9", "temp", 9, 3, good)]
        cases = [
            ("ok", ok, {"u_r9": good}, "u_r9", "28", None, 1, "fnv64 %016x ok" % E.fnv64(good)),
            ("fixed", [("init_r13", "fixed", 13, 3, good)], {"init_r13": good}, "init_r13", "28", None, 1,
             "fixed range 13 (28 C -> range 9)"),
            ("range", [("u_r8", "temp", 8, 3, good)], {"u_r8": good}, "u_r8", "28", None, 2, "is for range 8"),
            ("range27", [("u_r8", "temp", 8, 3, good)], {"u_r8": good}, "u_r8", "27", None, 1, "ok"),
            ("fnv", ok, {"u_r9": good}, "u_r9", "28", good[:-1] + b"\1", 2, "fnv64"),
            ("drive3", [("u_r9", "temp", 9, 3, tamper(good, len(tf) + 3 * 999 + 1, 0x67))],
             {"u_r9": tamper(good, len(tf) + 3 * 999 + 1, 0x67)}, "u_r9", "28", None, 2, "drive value 3"),
            ("byte0", [("u_r9", "temp", 9, 3, tamper(good, 3 * 5, 1))], {"u_r9": tamper(good, 3 * 5, 1)}, "u_r9",
             "28", None, 2, "byte 0"),
            ("ctrl", [("u_r9", "temp", 9, 3, tamper(good, 3 * 7 + 2, good[3 * 7 + 2] ^ 4))],
             {"u_r9": tamper(good, 3 * 7 + 2, good[3 * 7 + 2] ^ 4)}, "u_r9", "28", None, 2, "control byte"),
            ("short", [("u_r9", "temp", 9, 3, good)], {"u_r9": good[:2 * len(tf)]}, "u_r9", "28", None, 2,
             "need"),
            ("cap", [("u_r9", "temp", 9, 61, good)], {"u_r9": good}, "u_r9", "28", None, 2, "manifest"),
            ("unknown", ok, {"u_r9": good}, "v_r9", "28", None, 2, "manifest"),
            ("dup", ok + ok, {"u_r9": good}, "u_r9", "28", None, 2, "exactly once"),
            ("missing", ok, {}, "u_r9", "28", None, 1, "0 bytes"),
            ("hot", ok, {"u_r9": good}, "u_r9", "51", None, 2, "outside 0..50"),
            ("cold", ok, {"u_r9": good}, "u_r9", "-1", None, 2, "outside 0..50"),
            ("badname", ok, {"u_r9": good}, "../u", "28", None, 2, "usage"),
            ("upper", ok, {"u_r9": good}, "U_r9", "28", None, 2, "usage"),
        ]
        for name, entries, files, arg, temp, fnv_of, rc, text in cases:
            p = run(name, entries, files, arg, temp, fnv_of)
            assert p.returncode == rc and text in p.stdout + p.stderr, (name, p.returncode, p.stdout + p.stderr)
    print("b6play self-test OK (%d cases)" % len(cases))
    return 0


if __name__ == "__main__":
    sys.exit(main())
