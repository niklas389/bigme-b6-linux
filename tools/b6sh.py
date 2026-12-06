#!/usr/bin/env python3
"""Run one shell command on the B6 over the USB ACM serial shell of initramfs/init.

Usage: b6sh.py /dev/ttyACMx 'command' [timeout_s]
       b6sh.py /dev/ttyACMx --push local_file remote_path    (raw gzip, md5-checked)
Prints the command's output (stdout+stderr). The device shell echoes input, so the
command is followed by an end marker that is split in the echoed copy ("__B6_E""ND")
and only matches in the real output.
Host access: the port belongs to group uucp (`setfacl -m u:$USER:rw /dev/ttyACMx` or join uucp).
"""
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
        # ash asks for the cursor position (ESC[6n) at its first prompt after boot, when no terminal
        # is attached; unanswered, it takes our command text as the reply and garbles it. Answer it
        # like a terminal would; ash ignores an unrequested reply.
        os.write(fd, b"\x1b[1;1R\n")
        time.sleep(0.3)
        termios.tcflush(fd, termios.TCIFLUSH)
        tag = "%d_%d" % (os.getpid(), int(time.time()))
        mark, split = "__B6_END_" + tag, '__B6_E""ND_' + tag
        c = cmd.rstrip()
        if c.endswith("&") and not c.endswith("&&"):
            c += " :"          # "{ cmd &; }" is a syntax error; "{ cmd & :; }" is not
        todo = ("{ %s; } 2>&1; echo %s\n" % (c, split)).encode()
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


def push(dev, local, remote, timeout=300.0, devtty="/dev/ttyGS0"):
    """Copy a file to the device as raw gzip bytes; returns the md5.

    The device-side tty is switched to raw mode without echo (stty -F), the host waits for
    a ready marker, sends exactly len(gz) bytes, and `head -c` reads them. Needs busybox
    stty, head, gunzip, md5sum on the device."""
    data = open(local, "rb").read()
    gz = gzip.compress(data, 9)
    tag = "%d_%d" % (os.getpid(), int(time.time()))
    rdy, end = "__B6_RDY_" + tag, "__B6_END_" + tag
    cmd = ("stty -F %s raw -echo 2>/dev/null; echo %s; head -c %d > %s.gz; stty -F %s sane 2>/dev/null; "
           "gunzip -f %s.gz && chmod 755 %s; md5sum %s; echo %s\n") % (
        devtty, rdy[:6] + '""' + rdy[6:], len(gz), remote, devtty, remote, remote, remote,
        end[:6] + '""' + end[6:])
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
    try:
        tty.setraw(fd)
        time.sleep(0.3)
        termios.tcflush(fd, termios.TCIFLUSH)
        _xfer(fd, cmd.encode(), rdy, 20)
        out = _xfer(fd, gz, end, timeout)
    finally:
        os.close(fd)
    want = hashlib.md5(data).hexdigest()
    if want not in out:
        raise RuntimeError("md5 mismatch: want %s, got:\n%s" % (want, out[-500:]))
    return want


def _xfer(fd, todo, mark, timeout):
    """Write todo while reading; return what was read once mark + newline has arrived."""
    os.set_blocking(fd, False)
    buf, t0 = b"", time.time()
    while time.time() - t0 < timeout:
        r, w, _ = select.select([fd], [fd] if todo else [], [], 0.5)
        if w:
            try:
                todo = todo[os.write(fd, todo[:4096]):]
            except BlockingIOError:
                pass
        if r:
            try:
                buf += os.read(fd, 65536)
            except BlockingIOError:
                continue
            if not todo and mark.encode() + b"\n" in buf.replace(b"\r", b""):
                return buf.decode(errors="replace")
    raise TimeoutError("no %s within %.0f s (%d bytes unsent)" % (mark, timeout, len(todo)))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    if sys.argv[2] == "--push":
        print("pushed, md5", push(sys.argv[1], sys.argv[3], sys.argv[4]))
        return
    sys.stdout.write(run(sys.argv[1], sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 20.0))


if __name__ == "__main__":
    main()
