#!/usr/bin/env python3
"""b6_fastboot.py: port lookup in a fake sysfs, handshake against a pty that plays the preloader."""
import os
import pty
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))


def main():
    with tempfile.TemporaryDirectory() as t:
        os.environ["B6_FB_SYS"] = os.path.join(t, "sys")
        import b6_fastboot as fb
        fb.SYS = os.environ["B6_FB_SYS"]

        def dev(name, v, p, tty=None):
            d = os.path.join(fb.SYS, name)
            os.makedirs(d)
            open(os.path.join(d, "idVendor"), "w").write(v + "\n")
            open(os.path.join(d, "idProduct"), "w").write(p + "\n")
            if tty:
                os.makedirs(os.path.join(d, name + ":1.0", "tty", tty))
            return d
        dev("5-1", "1d6b", "0104", "ttyACM0")
        assert fb.find_port() is None
        dev("5-2", "0e8d", "201c")                       # LK fastboot: no tty
        assert fb.find_port() is None
        dev("5-3", "0e8d", "2000", "ttyACM3")
        assert fb.find_port() == "/dev/ttyACM3", fb.find_port()

        m, s = pty.openpty()
        got = []

        def preloader():
            buf = b""
            os.write(m, b"READY")
            while b"FASTBOOT" not in buf:
                buf += os.read(m, 64)
            got.append(buf)
            os.write(m, b"TOOBTSAF")
        th = threading.Thread(target=preloader, daemon=True)
        th.start()
        reply = fb.handshake(os.ttyname(s), timeout=3)
        th.join(2)
        assert b"TOOBTSAF" in reply and got and b"FASTBOOT" in got[0], (reply, got)
    print("b6_fastboot self-test OK")


if __name__ == "__main__":
    main()
