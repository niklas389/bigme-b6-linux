#!/usr/bin/env python3
"""Self-test for initramfs/b6keys.c: host build, feed input_event structs through a FIFO.
A short press must not trigger; holding KEY_POWER for -t ms must run the -x command.
Also cross-compiles it (skipped without aarch64-linux-gnu-gcc)."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "b6keys.c")
EV_KEY, KEY_POWER = 1, 116


def ev(t, code, value):
    return struct.pack("llHHi", 0, 0, t, code, value)   # struct input_event (64-bit host)


def run(events, wait):
    with tempfile.TemporaryDirectory() as t:
        exe, fifo, mark = os.path.join(t, "b6keys"), os.path.join(t, "ev"), os.path.join(t, "fired")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        os.mkfifo(fifo)
        p = subprocess.Popen([exe, "-t", "300", "-d", fifo, "-x", "touch " + mark],
                             stderr=subprocess.DEVNULL)
        w = os.open(fifo, os.O_WRONLY)
        for e, delay in events:
            os.write(w, e)
            time.sleep(delay)
        time.sleep(wait)
        fired = os.path.exists(mark)
        os.close(w)
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
        return fired


def main():
    if not shutil.which("cc"):
        print("b6keys self-test SKIPPED (no host cc)")
        return
    assert not run([(ev(EV_KEY, KEY_POWER, 1), 0.1), (ev(EV_KEY, KEY_POWER, 0), 0)], 0.5), "short press fired"
    assert not run([(ev(EV_KEY, 115, 1), 0)], 0.6), "other key fired"
    assert run([(ev(EV_KEY, KEY_POWER, 1), 0)], 0.7), "long press did not fire"
    if shutil.which("aarch64-linux-gnu-gcc"):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror",
                            "-o", os.path.join(t, "b6keys"), SRC], check=True)
    print("b6keys self-test OK")


if __name__ == "__main__":
    sys.exit(main())
