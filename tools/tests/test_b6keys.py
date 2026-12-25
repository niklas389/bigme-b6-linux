#!/usr/bin/env python3
"""Self-test for initramfs/b6keys.c: host build, feed input_event structs through a FIFO.
A short press must not trigger; holding KEY_POWER for -t ms must run the -x command. With -M/-m: the
menu command runs while the key is still held at -m ms; releasing then runs no short command; holding
on still runs -x.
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


def run(events, wait, short=False, settle=0.0):
    """settle: wait up to this much longer for the long-press mark (b6keys runs sync() first, which
    can take a while on a busy host)"""
    with tempfile.TemporaryDirectory() as t:
        exe, fifo, mark = os.path.join(t, "b6keys"), os.path.join(t, "ev"), os.path.join(t, "fired")
        smark = os.path.join(t, "short")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        os.mkfifo(fifo)
        args = [exe, "-t", "300", "-d", fifo, "-x", "touch " + mark]
        if short:
            args += ["-s", "touch " + smark, "-S", "200"]
        p = subprocess.Popen(args, stderr=subprocess.DEVNULL)
        w = os.open(fifo, os.O_WRONLY)
        for e, delay in events:
            os.write(w, e)
            time.sleep(delay)
        time.sleep(wait)
        end = time.time() + settle
        while not os.path.exists(mark) and time.time() < end:
            time.sleep(0.05)
        fired = os.path.exists(mark)
        if short:
            fired = (fired, os.path.exists(smark))
        os.close(w)
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
        return fired


def run_menu(events, wait):
    """-t 600, -s (-S 100), -M at 150 ms: (long, short, menu) fired"""
    with tempfile.TemporaryDirectory() as t:
        exe, fifo = os.path.join(t, "b6keys"), os.path.join(t, "ev")
        marks = [os.path.join(t, n) for n in ("long", "short", "menu")]
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        os.mkfifo(fifo)
        p = subprocess.Popen([exe, "-t", "600", "-d", fifo, "-x", "touch " + marks[0], "-s", "touch " + marks[1],
                              "-S", "100", "-M", "touch " + marks[2], "-m", "150"], stderr=subprocess.DEVNULL)
        w = os.open(fifo, os.O_WRONLY)
        for e, delay in events:
            os.write(w, e)
            time.sleep(delay)
        time.sleep(wait)
        end = time.time() + 90
        while wait > 0.9 and not os.path.exists(marks[0]) and time.time() < end:   # long press: sync() first
            time.sleep(0.05)
        fired = tuple(os.path.exists(m) for m in marks)
        os.close(w)
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
        return fired


def query(events):
    """b6keys -q 139 -t 400 on a FIFO (EVIOCGKEY fails there, so only events count): exit code."""
    with tempfile.TemporaryDirectory() as t:
        exe, fifo = os.path.join(t, "b6keys"), os.path.join(t, "ev")
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-o", exe, SRC], check=True)
        os.mkfifo(fifo)
        p = subprocess.Popen([exe, "-q", "139", "-t", "400", "-d", fifo], stderr=subprocess.DEVNULL)
        w = os.open(fifo, os.O_WRONLY)
        for e in events:
            os.write(w, e)
        t0 = time.time()
        rc = p.wait(timeout=3)
        os.close(w)
        return rc, time.time() - t0


def main():
    if not shutil.which("cc"):
        print("b6keys self-test SKIPPED (no host cc)")
        return
    assert not run([(ev(EV_KEY, KEY_POWER, 1), 0.1), (ev(EV_KEY, KEY_POWER, 0), 0)], 0.5), "short press fired"
    assert not run([(ev(EV_KEY, 115, 1), 0)], 0.6), "other key fired"
    assert run([(ev(EV_KEY, KEY_POWER, 1), 0)], 0.7, settle=90), "long press did not fire"
    down, up = ev(EV_KEY, KEY_POWER, 1), ev(EV_KEY, KEY_POWER, 0)
    assert run([(down, 0.05), (up, 0)], 0.3, short=True) == (False, True), "short press: -s not run"
    assert run([(down, 0.25), (up, 0)], 0.3, short=True) == (False, False), "medium press ran -s"
    assert run([(down, 0)], 0.7, short=True, settle=90) == (True, False), "long press with -s"
    assert run_menu([(down, 0.05), (up, 0)], 0.3) == (False, True, False), "menu: short press"
    assert run_menu([(down, 0.3), (up, 0)], 0.5) == (False, False, True), "menu: held past -m, released"
    assert run_menu([(down, 0.12), (up, 0)], 0.4) == (False, False, False), "menu: between -S and -m"
    assert run_menu([(down, 0)], 1.0) == (True, False, True), "menu: held to -t"
    assert run_menu([(down, 0.3), (up, 0.05), (down, 0.05), (up, 0)], 0.3) == (False, True, True), \
        "menu: a short press after a menu press runs -s"
    assert query([ev(EV_KEY, 139, 1)])[0] == 0, "query: pressed key not seen"
    rc, dt = query([ev(EV_KEY, 115, 1)])
    assert rc == 1 and dt >= 0.3, ("query: other key or no timeout", rc, dt)
    if shutil.which("aarch64-linux-gnu-gcc"):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror",
                            "-o", os.path.join(t, "b6keys"), SRC], check=True)
    print("b6keys self-test OK")


if __name__ == "__main__":
    sys.exit(main())
