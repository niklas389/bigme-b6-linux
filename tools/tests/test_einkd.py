#!/usr/bin/env python3
"""Self-test for einkd/ (display service).

1. Host build of einkd.c with -DEINKD_SELFTEST: rotation, coalescing, mode switch, REGAL fallback,
   delayed clean, profiles, double-buffer invariant.
2. Host build of einkd (fake hardware, -F) and einkctl: real socket + canvas round trip.
3. einkterm: parser/font/render self-test, and a host run on einkd -F with a generated PSF2 font.
4. einkkbd: layout/modifier self-test, and touch + soft-key events through a FIFO -> output bytes.
5. Cross build with einkd/build.sh (skipped without aarch64-linux-gnu-gcc).
"""
import os
import re
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "einkd")
W, H, PH = 1072, 1448, 1072


def cc(out, src, *extra):
    subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", *extra, "-o", out,
                    os.path.join(SRC, src)], check=True)


def read_line(p, timeout=3.0):
    r, _, _ = select.select([p.stdout], [], [], timeout)
    if not r:
        raise AssertionError("einkd printed no update within %.0f s" % timeout)
    return p.stdout.readline().strip()


def panel(x, y, w, h):
    x1, y1 = x + w - 1, y + h - 1
    return "(%d,%d)~(%d,%d)" % (y, PH - 1 - x1, y1, PH - 1 - x)


def main():
    if not shutil.which("cc"):
        print("einkd self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        st = os.path.join(t, "selftest")
        cc(st, "einkd.c", "-DEINKD_SELFTEST")
        out = subprocess.run([st], check=True, capture_output=True, text=True).stdout
        assert "self-test OK" in out, out

        d, ctl = os.path.join(t, "einkd"), os.path.join(t, "einkctl")
        cc(d, "einkd.c")
        cc(ctl, "einkctl.c")
        env = dict(os.environ, EINKD_SOCK=os.path.join(t, "s"), EINKD_CANVAS=os.path.join(t, "c"))
        p = subprocess.Popen([d, "-F", "-n"], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        try:
            for _ in range(50):
                if os.path.exists(env["EINKD_SOCK"]):
                    break
                time.sleep(0.05)

            def ctl_run(*args):
                subprocess.run([ctl, *args], env=env, check=True)

            ctl_run("fill", "0", "10", "20", "30", "40", "fast")
            line = read_line(p)
            assert line == "update buf=1 mode=0xb2 dither=3 area=%s" % panel(10, 20, 30, 40), line
            with open(env["EINKD_CANVAS"], "rb") as f:
                c = f.read()
            assert len(c) == W * H and c[20 * W + 10] == 0 and c[20 * W + 9] == 0xff
            ctl_run("profile", "comic")
            ctl_run("update", "0", "0", "8", "8")          # auto -> regal -> hd (no key on host)
            line = read_line(p)
            assert re.fullmatch(r"update buf=0 mode=0xb1 dither=4 area=.*", line), line
            ctl_run("clean")
            line = read_line(p)
            assert line == "update buf=1 mode=0x4 dither=0 area=(0,0)~(1447,1071)", line
            pgm = os.path.join(t, "img.pgm")
            with open(pgm, "wb") as f:
                f.write(b"P5\n# test\n4 2\n255\n" + bytes(range(8)))
            ctl_run("pgm", pgm, "100", "200", "gc16")
            line = read_line(p)
            assert line.endswith("area=%s" % panel(100, 200, 4, 2)), line
            with open(env["EINKD_CANVAS"], "rb") as f:
                c = f.read()
            assert c[200 * W + 100:200 * W + 104] == bytes(range(4))
            assert c[201 * W + 100:201 * W + 104] == bytes(range(4, 8))
            bad = subprocess.run([ctl, "fill", "300"], env=env, capture_output=True)
            assert bad.returncode == 2
        finally:
            p.terminate()
            err = p.communicate(timeout=5)[1]
        assert "profile comic" in err and "stopped" in err, err

        ts = os.path.join(t, "einkterm-st")
        cc(ts, "einkterm.c", "-DEINKTERM_SELFTEST")
        assert "self-test OK" in subprocess.run([ts], check=True, capture_output=True, text=True).stdout
        term = os.path.join(t, "einkterm")
        cc(term, "einkterm.c")
        # 8x16 PSF2, 128 glyphs, no Unicode table: printable non-space glyphs are solid blocks
        font = os.path.join(t, "f.psf")
        glyphs = b"".join((b"\xff" if 0x21 <= i < 0x7f else b"\x00") * 16 for i in range(128))
        with open(font, "wb") as f:
            f.write(struct.pack("<8I", 0x864AB572, 0, 32, 0, 128, 16, 16, 8) + glyphs)
        p = subprocess.Popen([d, "-F", "-n"], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        try:
            for _ in range(50):
                if os.path.exists(env["EINKD_SOCK"]):
                    break
                time.sleep(0.05)
            r = subprocess.run([term, "-f", font, "-s", "1", "-i", os.path.join(t, "in"),
                                "printf", "ab c"], env=env, capture_output=True, text=True, timeout=10)
            assert r.returncode == 0 and "134 cols x 90 rows" in r.stderr, r.stderr
            line = read_line(p)
            assert line.startswith("update ") and "mode=0xb2" in line, line
        finally:
            p.terminate()
            p.communicate(timeout=5)
        with open(env["EINKD_CANVAS"], "rb") as f:
            c = f.read()
        oy = (H - 90 * 16) // 2

        def px(col, row, dx=3, dy=5):
            return c[(oy + row * 16 + dy) * W + col * 8 + dx]
        # "ab c": a, b black; space white; c black; row 1 holds "[process exited]";
        # the cursor block (inverted space) ends at row 2 col 0, its old place (4, 0) is white again
        assert px(0, 0) == 0 and px(1, 0) == 0 and px(2, 0) == 0xff and px(3, 0) == 0
        assert px(4, 0) == 0xff and px(5, 0) == 0xff and px(1, 1) == 0
        assert px(0, 2) == 0 and px(1, 2) == 0xff

        ks = os.path.join(t, "einkkbd-st")
        cc(ks, "einkkbd.c", "-DEINKKBD_SELFTEST")
        assert "self-test OK" in subprocess.run([ks], check=True, capture_output=True, text=True).stdout
        kbd = os.path.join(t, "einkkbd")
        cc(kbd, "einkkbd.c")
        evf, outf = os.path.join(t, "touch"), os.path.join(t, "kbd-out")
        os.mkfifo(evf)
        os.mkfifo(outf)
        rd = os.open(outf, os.O_RDONLY | os.O_NONBLOCK)
        p = subprocess.Popen([d, "-F", "-n"], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        try:
            for _ in range(50):
                if os.path.exists(env["EINKD_SOCK"]):
                    break
                time.sleep(0.05)
            k = subprocess.Popen([kbd, "-f", font, "-d", evf, "-o", outf], env=env,
                                 stderr=subprocess.PIPE, text=True)
            wr = os.open(evf, os.O_WRONLY)

            def ev(typ, code, val):
                return struct.pack("llHHi", 0, 0, typ, code, val)
            EV_SYN, EV_KEY, EV_ABS = 0, 1, 3

            def tap(x=None, y=None):
                # like fts_ts_b6: the tracking ID is repeated in every report while down;
                # coordinates only when they changed
                pos = b"" if x is None else ev(EV_ABS, 0x35, x) + ev(EV_ABS, 0x36, y)
                os.write(wr, ev(EV_ABS, 0x39, 0) + pos + ev(EV_SYN, 0, 0))
                for _ in range(6):
                    os.write(wr, ev(EV_ABS, 0x39, 0) + ev(EV_SYN, 0, 0))
                time.sleep(0.05)
                os.write(wr, ev(EV_ABS, 0x39, -1) + ev(EV_SYN, 0, 0))
                time.sleep(0.05)
            tap(10, 1032 + 50)                         # q
            tap()                                      # same place again: q
            tap(10, 1032 + 2 * 104 + 50)               # Shift
            tap(1071, 1032 + 50)                       # P
            tap(1071, 1447)                            # Enter
            tap(500, 500)                              # above the keyboard: nothing
            os.write(wr, ev(EV_KEY, 139, 1) + ev(EV_KEY, 139, 0) + ev(EV_SYN, 0, 0))   # soft key Esc
            os.write(wr, ev(EV_KEY, 115, 1) + ev(EV_KEY, 115, 0) + ev(EV_SYN, 0, 0))   # Ctrl-C
            time.sleep(0.3)
            got = b""
            try:
                while True:
                    chunk = os.read(rd, 100)
                    if not chunk:
                        break
                    got += chunk
            except BlockingIOError:
                pass
            assert got == b"qqP\r\x1b\x03", got
            os.close(wr)
            k.wait(timeout=5)
            line = read_line(p)                        # initial keyboard draw
            assert "mode=0x4" in line, line
        finally:
            p.terminate()
            p.communicate(timeout=5)
            os.close(rd)

        if shutil.which("aarch64-linux-gnu-gcc"):
            subprocess.run(["bash", os.path.join(SRC, "build.sh")], check=True,
                           env=dict(os.environ, OUT=os.path.join(t, "arm")), capture_output=True)
            for b in ("einkd", "einkctl", "einkterm", "einkkbd"):
                data = open(os.path.join(t, "arm", b), "rb").read()
                assert data[:4] == b"\x7fELF" and int.from_bytes(data[18:20], "little") == 183
    print("einkd self-test OK")


if __name__ == "__main__":
    sys.exit(main())
