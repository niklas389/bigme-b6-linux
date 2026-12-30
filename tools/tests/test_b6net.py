#!/usr/bin/env python3
"""Self-test for the USB tunnel: initramfs/b6net.c (device) and tools/b6net.py (host).

1. Python SLIP codec: escapes, split feeding, empty and oversize frames.
2. C self-test (-DB6NET_SELFTEST) and host build.
3. RFC 868 time server answers with the current time.
4. Interop: b6net (C) on a pty (stands in for ttyGS1) with a SEQPACKET socket instead of TUN;
   Python plays the host: frames written to the pty arrive as packets, packets sent to the
   socket come out of the pty as SLIP frames the Python decoder accepts.
5. Cross build (skipped without aarch64-linux-gnu-gcc).
"""
import os
import pty
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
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


def timeserver():
    assert b6net.rfc868_now(0) == struct.pack(">I", 2208988800)
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    stop = threading.Event()
    th = threading.Thread(target=b6net.time_server, args=(srv, stop), daemon=True)
    th.start()
    c = socket.create_connection(srv.getsockname(), timeout=3)
    data = b""
    while len(data) < 4:
        chunk = c.recv(4)
        if not chunk:
            break
        data += chunk
    c.close()
    stop.set()
    th.join(timeout=3)
    assert len(data) == 4 and abs(struct.unpack(">I", data)[0] - 2208988800 - time.time()) < 3, data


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
        # the interface has a carrier only while the host is heard (at the first bytes; never at the start)
        os.set_blocking(p.stderr.fileno(), False)
        err = p.stderr.read()
        assert err.index("host not there") < err.index("host connected"), err
    finally:
        a.close()                                # b6net exits on socket hangup
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
            raise AssertionError("b6net did not exit after the socket closed")
        os.close(master)
        os.close(slave)


def keepalive():
    """tools/b6net.py announces itself with empty frames, which the device's decoder ignores"""
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    master, slave = pty.openpty()
    tty.setraw(slave)
    old, b6net.KEEPALIVE_S = b6net.KEEPALIVE_S, 0.2

    def side():
        try:
            b6net.bridge(b.fileno(), slave)
        except OSError:
            pass
    threading.Thread(target=side, daemon=True).start()
    time.sleep(0.7)
    got = os.read(master, 100)
    b6net.KEEPALIVE_S = old
    assert 2 <= got.count(b"\xc0\xc0") <= 4 and not got.strip(b"\xc0"), got
    assert b6net.SlipDecoder().feed(got) == [] and old * 3 <= 15      # HOST_GONE_MS in b6net.c


def main():
    codec()
    keepalive()
    timeserver()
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
