#!/usr/bin/env python3
"""Self-test for initramfs/b6vcomread.c (host build): usage errors and every refusal exit 2 before any GPIO or
I2C access: a bus that is not under the 0x11008000 controller, PWRUP (GPIO19) not output low, WAKEUP (GPIO45)
not output high, pins missing. Allowed bus and pins with no device node exit 1. Real reads need the device."""
import os
import shutil
import subprocess
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "initramfs", "b6vcomread.c")


def pins(p19, p45):
    # pinctrl-paris format: "%03d: mode dir out in drive(2) smt ies pullen pullup"
    return ("pin 18 (GPIO18) 18:pinctrl_paris 018: 0000000000\n"
            "pin 19 (GPIO19) 19:pinctrl_paris 019: %s\n"
            "pin 45 (GPIO45) 45:pinctrl_paris 045: %s\n") % (p19, p45)


def main():
    if not shutil.which("cc"):
        print("b6vcomread self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "b6vcomread")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        sysd = os.path.join(t, "sys")
        os.makedirs(sysd)
        for bus, ctl in ((0, "11007000.i2c"), (3, "11008000.i2c")):
            os.makedirs(os.path.join(t, "platform", ctl, "i2c-%d" % bus))
            os.symlink(os.path.join(t, "platform", ctl, "i2c-%d" % bus), os.path.join(sysd, "i2c-%d" % bus))
        devd = os.path.join(t, "dev")
        os.makedirs(devd)
        pf = os.path.join(t, "pins")
        cases = [
            ((), None, 2, "usage"),
            (("x",), None, 2, "usage"),
            (("0",), pins("0100000010", "0110000010"), 2, "not the EPD bus"),
            (("7",), pins("0100000010", "0110000010"), 2, "not the EPD bus"),
            (("3",), pins("0110000010", "0110000010"), 2, "GPIO19"),     # PWRUP high
            (("3",), pins("0000000010", "0110000010"), 2, "GPIO19"),     # PWRUP input
            (("3",), pins("1100000010", "0110000010"), 2, "GPIO19"),     # PWRUP not GPIO mode
            (("3",), pins("0100000010", "0100000010"), 2, "GPIO45"),     # WAKEUP low
            (("3",), "", 2, "GPIO19"),                                   # pins missing
            (("3",), pins("0100000010", "0110000010"), 1, "i2c-3"),      # allowed, no node
        ]
        for args, pin_text, code, text in cases:
            if pin_text is None:
                pin_text = pins("0100000010", "0110000010")
            open(pf, "w").write(pin_text)
            env = dict(os.environ, B6VR_SYSDIR=sysd, B6VR_DEVDIR=devd, B6VR_PINS=pf)
            p = subprocess.run([exe, *args], env=env, capture_output=True, text=True)
            assert p.returncode == code and text in p.stdout + p.stderr, (args, p.returncode, p.stdout + p.stderr)
    print("b6vcomread self-test OK (%d cases)" % len(cases))


if __name__ == "__main__":
    main()
