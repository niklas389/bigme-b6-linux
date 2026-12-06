#!/usr/bin/env python3
"""Run one shell command on the B6 over the USB ACM serial shell of initramfs/init.

Usage: b6sh.py /dev/ttyACMx 'command' [timeout_s]
Prints the command's output (stdout+stderr). The device shell echoes input, so the
command is followed by an end marker that is split in the echoed copy ("__B6_E""ND")
and only matches in the real output.
Host access: the port belongs to group uucp (`setfacl -m u:$USER:rw /dev/ttyACMx` or join uucp).
"""
import os
import select
import sys
import termios
import time
import tty


def run(dev, cmd, timeout=20.0):
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
    try:
        tty.setraw(fd)
        time.sleep(0.3)
        termios.tcflush(fd, termios.TCIFLUSH)
        tag = "%d_%d" % (os.getpid(), int(time.time()))
        mark, split = "__B6_END_" + tag, '__B6_E""ND_' + tag
        os.write(fd, ("{ %s; } 2>&1; echo %s\n" % (cmd, split)).encode())
        buf, t0 = b"", time.time()
        while time.time() - t0 < timeout:
            r, _, _ = select.select([fd], [], [], 0.5)
            if r:
                buf += os.read(fd, 65536)
                if mark.encode() + b"\n" in buf.replace(b"\r", b""):
                    break
        out = buf.decode(errors="replace").replace("\r", "")
        if mark not in out:
            raise TimeoutError("no end marker within %.0f s; partial output:\n%s" % (timeout, out))
        out = out.split(mark)[0]
        if split in out:  # drop the echoed command line(s)
            out = out.split(split, 1)[1].split("\n", 1)[-1]
        return out
    finally:
        os.close(fd)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    sys.stdout.write(run(sys.argv[1], sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 20.0))


if __name__ == "__main__":
    main()
