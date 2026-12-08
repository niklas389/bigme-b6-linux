#!/usr/bin/env python3
"""Self-test for initramfs/b6i2cget.c (host build): usage errors and the safety refusals exit 2 before any
device is opened: the adapter under the 0x11008000 controller (display/EPD bus, found through a fake sysfs),
an adapter whose controller is unknown, addresses 0x68/0x62 on any bus; an allowed bus with no device node
exits 1. Real reads need a real adapter (done on the device)."""
import os
import shutil
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6i2cget.c")


def run(exe, env, *args):
    p = subprocess.run([exe, *args], env=env, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def main():
    if not shutil.which("cc"):
        print("b6i2cget self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6i2cget")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        # fake sysfs: i2c-0 under the touch controller, i2c-1 under the display controller (stock numbering),
        # i2c-3 under the display controller (other numbering), i2c-7 missing
        sysd = os.path.join(t, "sys")
        for bus, ctl in ((0, "11007000.i2c"), (1, "11008000.i2c1"), (2, "11009000.i2c"), (3, "11008000.i2c")):
            os.makedirs(os.path.join(t, "platform", ctl, "i2c-%d" % bus))
            os.makedirs(sysd, exist_ok=True)
            os.symlink(os.path.join(t, "platform", ctl, "i2c-%d" % bus), os.path.join(sysd, "i2c-%d" % bus))
        devd = os.path.join(t, "dev")
        os.makedirs(devd)                         # empty: an opened node would not exist
        env = dict(os.environ, B6I2C_DEVDIR=devd, B6I2C_SYSDIR=sysd)
        cases = [
            ((), 2, "usage"),
            (("2", "0x36"), 2, "usage"),
            (("x", "0x36", "0"), 2, "usage"),
            (("2", "0x80", "0"), 2, "usage"),
            (("2", "0x36", "0x100"), 2, "usage"),
            (("2", "0x36", "0xff", "2"), 2, "usage"),
            (("2", "0x36", "0", "0"), 2, "usage"),
            (("1", "0x2c", "0"), 2, "refused"),       # display / EPD bus (stock numbering)
            (("3", "0x36", "0"), 2, "refused"),       # display / EPD bus under another number
            (("7", "0x36", "0"), 2, "refused"),       # controller unknown
            (("2", "0x68", "0"), 2, "refused"),       # TPS65185 address on another bus
            (("0", "104", "0"), 2, "refused"),        # 0x68 decimal
            (("2", "0x62", "0"), 2, "refused"),       # SYV776A address
            (("2", "0x36", "0", "12"), 1, "i2c-2"),   # allowed, but no node in the test dir
            (("0", "0x38", "0xa3"), 1, "i2c-0"),
        ]
        for args, code, text in cases:
            rc, out = run(exe, env, *args)
            assert rc == code and text in out, (args, rc, out)
    print("b6i2cget self-test OK (%d cases)" % len(cases))


if __name__ == "__main__":
    main()
