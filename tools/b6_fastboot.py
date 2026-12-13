#!/usr/bin/env python3
"""b6_fastboot.py [SECONDS]: bring the B6 into LK fastboot through the MediaTek preloader tool handshake.

Start it, then reboot or power on the device with USB connected. The preloader's USB port (0e8d:2000) is up for
about a second per boot; the host sends "FASTBOOT", the preloader answers "TOOBTSAF" and LK starts in fastboot
(0e8d:201c). Every preloader appearance is answered: after a mainline reboot LK reboots once more (crash-dump pass)
and the first pass's mode is lost (2026-12-13). Needs user access to 0e8d tty devices (udev uaccess rule,
docs/bootloader.md "Fastboot from mainline"). Linux's `reboot bootloader` does not reach fastboot on mainline.
"""
import glob
import os
import select
import sys
import termios
import time

SYS = os.environ.get("B6_FB_SYS", "/sys/bus/usb/devices")
DEV = os.environ.get("B6_FB_DEV", "/dev")


def find_port():
    """tty of the preloader port (0e8d:2000) or None"""
    for d in sorted(glob.glob(os.path.join(SYS, "*"))):
        try:
            with open(os.path.join(d, "idVendor")) as f:
                v = f.read().strip()
            with open(os.path.join(d, "idProduct")) as f:
                p = f.read().strip()
        except OSError:
            continue
        if (v, p) == ("0e8d", "2000"):
            t = glob.glob(os.path.join(d, "*", "tty", "tty*"))
            if t:
                return os.path.join(DEV, os.path.basename(t[0]))
    return None


def handshake(dev, timeout=3.0):
    """send FASTBOOT until the reply TOOBTSAF; returns everything read"""
    fd = None
    end = time.time() + timeout
    while fd is None:
        try:
            fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
        except OSError:
            if time.time() > end:            # node exists before udev grants access
                raise
            time.sleep(0.02)
    try:
        if os.isatty(fd):
            a = termios.tcgetattr(fd)
            a[0] = a[1] = a[3] = 0
            a[2] |= termios.CLOCAL | termios.CREAD
            a[6][termios.VMIN] = a[6][termios.VTIME] = 0
            termios.tcsetattr(fd, termios.TCSANOW, a)
        buf = b""
        while time.time() < end and b"TOOBTSAF" not in buf:
            os.write(fd, b"FASTBOOT")
            if select.select([fd], [], [], 0.1)[0]:
                try:
                    buf += os.read(fd, 64)
                except OSError:
                    break
        return buf
    finally:
        os.close(fd)


def main(argv):
    end = time.time() + float(argv[1] if len(argv) > 1 else 180)
    done = 0
    while time.time() < end:
        dev = find_port()
        if not dev:
            time.sleep(0.02)
            continue
        reply = handshake(dev)
        ok = b"TOOBTSAF" in reply
        done += ok
        print("%s: %s" % (dev, "fastboot requested" if ok else "no answer %r" % reply[-32:]), flush=True)
        while find_port() and time.time() < end:  # wait until this preloader pass is over
            time.sleep(0.1)
        if ok and done >= 2:
            break
    print("handshakes: %d" % done)
    return 0 if done else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
