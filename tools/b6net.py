#!/usr/bin/env python3
"""Host side of the B6 USB network: IP over the device's second USB serial port (SLIP framing,
same as initramfs/b6net.c), NAT to the host's uplink and a DNS forwarder. Runs in the foreground;
Ctrl-C undoes every change.

  sudo tools/b6net.py [--serial PATH] [--no-nat]

Addresses: device 172.16.42.1 (usbnet0), host 172.16.42.2 (b6net0), point to point.
NAT: with firewalld running, runtime-only firewall-cmd changes (b6net0 into zone "trusted",
masquerade in the uplink's zone); without firewalld an nftables table "b6net". ip_forward is
set to 1 and restored on exit. DNS: UDP 172.16.42.2:53 is relayed to the first IPv4 nameserver
of /etc/resolv.conf. Time: an RFC 868 server on 172.16.42.2:37 (TCP) for the device's busybox
`rdate` (b6-time service): the device has no other time source. Python stdlib only.
"""
import argparse
import fcntl
import os
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
import tty

END, ESC, ESC_END, ESC_ESC = 0xC0, 0xDB, 0xDC, 0xDD
MAXPKT = 2048
HOST_IP, DEV_IP, IFNAME = "172.16.42.2", "172.16.42.1", "b6net0"
SERIAL = "/dev/serial/by-id/usb-Bigme_bigme-b6-linux-if02"
TUNSETIFF, IFF_TUN, IFF_NO_PI = 0x400454CA, 0x0001, 0x1000
RFC868_EPOCH = 2208988800                       # seconds from 1900-01-01 to 1970-01-01


def slip_encode(pkt):
    return (bytes([END]) + pkt.replace(bytes([ESC]), bytes([ESC, ESC_ESC]))
            .replace(bytes([END]), bytes([ESC, ESC_END])) + bytes([END]))


class SlipDecoder:
    """Byte-stream to packets; empty frames and frames over MAXPKT are dropped (as b6net.c)."""

    def __init__(self):
        self.buf, self.esc, self.overflow = bytearray(), False, False

    def feed(self, data):
        out = []
        for c in data:
            if c == END:
                if self.buf and not self.overflow:
                    out.append(bytes(self.buf))
                self.buf, self.esc, self.overflow = bytearray(), False, False
                continue
            if self.esc:
                self.esc = False
                c = END if c == ESC_END else ESC if c == ESC_ESC else c
            elif c == ESC:
                self.esc = True
                continue
            if len(self.buf) < MAXPKT:
                self.buf.append(c)
            else:
                self.overflow = True
        return out


def open_tun(name):
    fd = os.open("/dev/net/tun", os.O_RDWR)
    fcntl.ioctl(fd, TUNSETIFF, struct.pack("16sH", name.encode(), IFF_TUN | IFF_NO_PI))
    return fd


def open_serial(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(fd)
    return fd


def sh(*cmd, check=True):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if check and r.returncode:
        raise RuntimeError("%s: %s" % (" ".join(cmd), r.stderr.strip()))
    return r


class Nat:
    """Forwarding + masquerade for 172.16.42.0/24; remembers what to undo."""

    def __init__(self):
        self.undo = []

    def up(self):
        old = open("/proc/sys/net/ipv4/ip_forward").read().strip()
        self._sysctl("1")
        self.undo.append(lambda: self._sysctl(old))
        fw = shutil.which("firewall-cmd") and sh("firewall-cmd", "--state", check=False).returncode == 0
        if fw:
            route = sh("ip", "-4", "route", "show", "default").stdout.split()
            uplink = route[route.index("dev") + 1] if "dev" in route else None
            zone = (sh("firewall-cmd", "--get-zone-of-interface=" + uplink, check=False).stdout.strip()
                    if uplink else "") or sh("firewall-cmd", "--get-default-zone").stdout.strip()
            if sh("firewall-cmd", "--zone=trusted", "--query-interface=" + IFNAME, check=False).returncode:
                sh("firewall-cmd", "--zone=trusted", "--add-interface=" + IFNAME)
                self.undo.append(lambda: sh("firewall-cmd", "--zone=trusted", "--remove-interface=" + IFNAME,
                                            check=False))
            if sh("firewall-cmd", "--zone=" + zone, "--query-masquerade", check=False).returncode:
                sh("firewall-cmd", "--zone=" + zone, "--add-masquerade")
                self.undo.append(lambda: sh("firewall-cmd", "--zone=" + zone, "--remove-masquerade",
                                            check=False))
            return "firewalld (runtime): %s -> trusted, masquerade in zone %s (uplink %s)" % (IFNAME, zone, uplink)
        rules = """table ip b6net {
  chain post { type nat hook postrouting priority 100; ip saddr 172.16.42.0/24 oifname != "%s" masquerade; }
  chain fwd { type filter hook forward priority 0;
    iifname "%s" accept; oifname "%s" ct state established,related accept; }
}""" % (IFNAME, IFNAME, IFNAME)
        subprocess.run(["nft", "-f", "-"], input=rules, text=True, check=True)
        self.undo.append(lambda: sh("nft", "delete", "table", "ip", "b6net", check=False))
        return "nftables table ip b6net"

    @staticmethod
    def _sysctl(v):
        with open("/proc/sys/net/ipv4/ip_forward", "w") as f:
            f.write(v)

    def down(self):
        while self.undo:
            self.undo.pop()()


def upstream_dns():
    for line in open("/etc/resolv.conf"):
        p = line.split()
        if len(p) >= 2 and p[0] == "nameserver" and ":" not in p[1] and not p[1].startswith("127."):
            return p[1]
    return None


def dns_forwarder(upstream, stop):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((HOST_IP, 53))
    s.settimeout(0.5)

    def relay(query, client):
        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        u.settimeout(3)
        try:
            u.sendto(query, (upstream, 53))
            s.sendto(u.recvfrom(4096)[0], client)
        except OSError:
            pass
        finally:
            u.close()
    while not stop.is_set():
        try:
            q, client = s.recvfrom(4096)
        except socket.timeout:
            continue
        threading.Thread(target=relay, args=(q, client), daemon=True).start()
    s.close()


def rfc868_now(now=None):
    """RFC 868 time: 32-bit big-endian seconds since 1900 (wraps in 2036, as the protocol)."""
    return struct.pack(">I", (int(time.time() if now is None else now) + RFC868_EPOCH) & 0xFFFFFFFF)


def time_server(sock, stop):
    """Answer every TCP connection on the bound, listening sock with the current time."""
    sock.settimeout(0.5)
    while not stop.is_set():
        try:
            c, _ = sock.accept()
        except socket.timeout:
            continue
        except OSError:
            break
        try:
            c.sendall(rfc868_now())
        except OSError:
            pass
        c.close()
    sock.close()


KEEPALIVE_S = 5


def bridge(tun, ser):
    dec, sent = SlipDecoder(), 0.0
    while True:
        # an empty frame tells the device that this side is there (its interface has a carrier only then)
        if time.monotonic() - sent >= KEEPALIVE_S:
            os.write(ser, b"\xc0\xc0")
            sent = time.monotonic()
        r, _, _ = select.select([tun, ser], [], [], KEEPALIVE_S)
        if tun in r:
            os.write(ser, slip_encode(os.read(tun, MAXPKT)))
        if ser in r:
            data = os.read(ser, 4096)
            if not data:
                raise OSError("serial port closed")
            for pkt in dec.feed(data):
                try:
                    os.write(tun, pkt)
                except OSError:
                    pass                       # malformed packet: the kernel rejects it


def _term(*_):
    raise KeyboardInterrupt


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--serial", default=SERIAL)
    ap.add_argument("--no-nat", action="store_true", help="only the link, no forwarding/NAT/DNS")
    a = ap.parse_args()
    if os.geteuid() != 0:
        sys.exit("b6net: needs root (TUN, addresses, NAT): sudo %s" % " ".join(sys.argv))
    signal.signal(signal.SIGTERM, _term)
    ser = open_serial(a.serial)
    tun = open_tun(IFNAME)
    sh("ip", "addr", "add", HOST_IP, "peer", DEV_IP, "dev", IFNAME)
    sh("ip", "link", "set", IFNAME, "up", "mtu", "1500")
    nat, stop = Nat(), threading.Event()
    try:
        print("b6net: %s <-> %s, host %s, device %s" % (IFNAME, a.serial, HOST_IP, DEV_IP))
        ts = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        ts.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        ts.bind((HOST_IP, 37))
        ts.listen(4)
        threading.Thread(target=time_server, args=(ts, stop), daemon=True).start()
        print("b6net: time (RFC 868) on %s:37" % HOST_IP)
        if not a.no_nat:
            print("b6net: NAT via " + nat.up())
            up = upstream_dns()
            if up:
                threading.Thread(target=dns_forwarder, args=(up, stop), daemon=True).start()
                print("b6net: DNS %s:53 -> %s" % (HOST_IP, up))
            else:
                print("b6net: no IPv4 nameserver in /etc/resolv.conf, DNS not forwarded")
        print("b6net: running, Ctrl-C to stop")
        bridge(tun, ser)
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        nat.down()
        os.close(tun)                          # removes b6net0 and its address
        os.close(ser)
        print("b6net: stopped, changes undone")


if __name__ == "__main__":
    main()
