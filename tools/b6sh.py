#!/usr/bin/env python3
"""Run one shell command on the B6 over the USB ACM serial shell of initramfs/init.

Usage: b6sh.py /dev/ttyACMx 'command' [timeout_s]
       b6sh.py /dev/ttyACMx --push local_file remote_path    (gzip+base64, md5-checked)
Prints the command's output (stdout+stderr). The device shell echoes input, so the
command is followed by an end marker that is split in the echoed copy ("__B6_E""ND")
and only matches in the real output.
Host access: the port belongs to group uucp (`setfacl -m u:$USER:rw /dev/ttyACMx` or join uucp).
"""
import base64
import gzip
import hashlib
import os
import re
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
        todo = ("{ %s; } 2>&1; echo %s\n" % (cmd, split)).encode()
        os.set_blocking(fd, False)
        buf, t0 = b"", time.time()
        # Write and read interleaved: the device echoes input, and an unread echo
        # would block a large write (push) for good.
        while time.time() - t0 < timeout:
            r, w, _ = select.select([fd], [fd] if todo else [], [], 0.5)
            if w:
                try:
                    n = os.write(fd, todo[:4096])
                    todo = todo[n:]
                except BlockingIOError:
                    pass
            if r:
                try:
                    buf += os.read(fd, 65536)
                except BlockingIOError:
                    continue
                if not todo and mark.encode() + b"\n" in buf.replace(b"\r", b""):
                    break
        out = buf.decode(errors="replace").replace("\r", "")
        if mark not in out:
            raise TimeoutError("no end marker within %.0f s; partial output:\n%s" % (timeout, out))
        out = out.split(mark)[0]
        # drop the echoed command; the device tty wraps long lines, so allow newlines inside
        m = re.search("\n?".join(map(re.escape, split)), out)
        if m:
            out = out[m.end():].split("\n", 1)[-1]
        return out
    finally:
        os.close(fd)


def push(dev, local, remote, timeout=300.0):
    """Copy a file to the device; returns the remote md5. Needs base64, gunzip, md5sum (busybox)."""
    data = open(local, "rb").read()
    b64 = base64.encodebytes(gzip.compress(data, 9)).decode()
    tmp = remote + ".gz.b64"
    cmd = "stty -echo; cat > %s <<'__B6PUSH__'\n%s__B6PUSH__\n" % (tmp, b64)
    cmd += "base64 -d %s | gunzip > %s && rm %s && chmod 755 %s; md5sum %s; stty echo" % (
        tmp, remote, tmp, remote, remote)
    out = run(dev, cmd, timeout)
    want = hashlib.md5(data).hexdigest()
    if want not in out:
        raise RuntimeError("md5 mismatch: want %s, got:\n%s" % (want, out[-500:]))
    return want


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    if sys.argv[2] == "--push":
        print("pushed, md5", push(sys.argv[1], sys.argv[3], sys.argv[4]))
        return
    sys.stdout.write(run(sys.argv[1], sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 20.0))


if __name__ == "__main__":
    main()
