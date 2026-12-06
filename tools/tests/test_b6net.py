#!/usr/bin/env python3
"""Self-test for the USB tunnel: initramfs/b6net.c (device) and tools/b6net.py (host).

1. Python SLIP codec: escapes, split feeding, empty and oversize frames.
2. C self-test (-DB6NET_SELFTEST) and host build.
3. Interop: b6net (C) on a pty (stands in for ttyGS1) with a SEQPACKET socket instead of TUN;
   Python plays the host: frames written to the pty arrive as packets, packets sent to the
   socket come out of the pty as SLIP frames the Python decoder accepts.
4. Cross build (skipped without aarch64-linux-gnu-gcc).
"""
import os
import pty
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import tty

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import b6net  # noqa: E402

SRC = os.path.join(HERE, "..", "..", "initramfs", "b6net.c")


def codec():
    pkt = bytes([0x45, 0xC0, 0x01, 0xDB, 0xDC, 0x00])
    enc = b6net.slip_encode(pkt)
    assert enc == bytes([0xC0, 0x45, 0xDB, 0xDC, 0x01, 0xDB, 0xDD, 0xDC, 0x00, 0xC0]), enc.hex()
    d = b6net.SlipDecoder()
    got = []
    for i in range(len(enc)):                    # one byte at a time
        got += d.feed(enc[i:i + 1])
    assert got == [pkt]
    assert d.feed(b"\xc0\xc0") == []             # empty frames
    assert d.feed(b"\x11" * (b6net.MAXPKT + 5) + b"\xc0") == []   # oversize dropped
    assert d.feed(b"\x22\xc0" + enc + enc) == [b"\x22", pkt, pkt]


def interop(exe):
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    master, slave = pty.openpty()
    tty.setraw(slave)
    p = subprocess.Popen([exe, "-s", os.ttyname(slave), "-f", str(b.fileno())], pass_fds=[b.fileno()],
                         stderr=subprocess.PIPE, text=True)
    b.close()
    try:
        time.sleep(0.3)
        pkts = [bytes(range(256)) * 4, b"\xc0\xdb" * 100, b"x"]
        os.write(master, b"".join(b6net.slip_encode(x) for x in pkts[:2]) + b"\xc0\xc0")
        a.settimeout(3)
        assert [a.recv(4096), a.recv(4096)] == pkts[:2]
        dec, out = b6net.SlipDecoder(), []
        for x in pkts:
            a.send(x)
        t0 = time.time()
        while len(out) < 3 and time.time() - t0 < 3:
            if select.select([master], [], [], 0.2)[0]:
                out += dec.feed(os.read(master, 65536))
        assert out == pkts, [len(x) for x in out]
    finally:
        a.close()                                # b6net exits on socket hangup
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
            raise AssertionError("b6net did not exit after the socket closed")
        os.close(master)
        os.close(slave)


def main():
    codec()
    if not shutil.which("cc"):
        print("b6net self-test OK (codec only, no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        st, exe = os.path.join(t, "st"), os.path.join(t, "b6net")
        flags = ["cc", "-O1", "-Wall", "-Wextra", "-Werror"]
        subprocess.run(flags + ["-DB6NET_SELFTEST", "-o", st, SRC], check=True)
        assert "self-test OK" in subprocess.run([st], check=True, capture_output=True, text=True).stdout
        subprocess.run(flags + ["-o", exe, SRC], check=True)
        interop(exe)
        if shutil.which("aarch64-linux-gnu-gcc"):
            subprocess.run(["aarch64-linux-gnu-gcc", "-static", "-Os", "-Wall", "-Wextra", "-Werror", "-o",
                            os.path.join(t, "arm"), SRC], check=True)
    print("b6net self-test OK")


if __name__ == "__main__":
    main()
