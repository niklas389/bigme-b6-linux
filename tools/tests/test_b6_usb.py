#!/usr/bin/env python3
"""Static self-test for rootfs/overlay/etc/init.d/b6-usb (USB gadget: 2 x ACM + MTP):
shell syntax; on a gadget the mainline init already bound, MTP is added once by unbinding (not on every
start, not without umtprd); serial functions are only created when the configuration has none (the mainline
init uses acm.GS0/acm.GS1), so no duplicate ports.
Debian's b6-usb, run against a fake gadget: USB network off by default (no second serial port), on in the rescue
system, switched with "network on|off"; b6net.service only starts when it is on."""
import os
import subprocess
import sys
import tempfile

P = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "overlay", "etc", "init.d", "b6-usb")

DEB = os.path.join(os.path.dirname(P), "..", "..", "..", "..", "debian", "overlay")


def debian():
    usb = os.path.join(DEB, "usr/local/sbin/b6-usb")
    unit = open(os.path.join(DEB, "etc/systemd/system/b6net.service")).read()
    assert "ExecCondition=/usr/local/sbin/b6-usb network check" in unit
    assert "ignore_routes_with_linkdown" in open(os.path.join(DEB, "usr/local/lib/b6/b6net-up")).read()
    with tempfile.TemporaryDirectory() as t:
        g = os.path.join(t, "g")
        conf = os.path.join(g, "configs", "c.1")
        os.makedirs(os.path.join(conf, "strings", "0x409"))
        os.makedirs(os.path.join(t, "udc", "musb"))
        for f in ("acm.GS0", "acm.GS1"):
            os.makedirs(os.path.join(g, "functions", f))
            os.symlink(os.path.join(g, "functions", f), os.path.join(conf, f))
        name = lambda: open(os.path.join(conf, "strings", "0x409", "configuration")).read().strip()
        udc = lambda: open(os.path.join(g, "UDC")).read().strip()
        open(os.path.join(g, "UDC"), "w").write("musb\n")
        sc, calls = os.path.join(t, "systemctl"), os.path.join(t, "calls")
        open(sc, "w").write('#!/bin/sh\necho "$*" >> %s\n' % calls)
        os.chmod(sc, 0o755)
        # no umtprd here: the serial ports alone
        env = dict(os.environ, PATH="/usr/bin:/bin", B6_GADGET=g, B6_USB_CONF=os.path.join(t, "b6-usb.conf"), B6_SYSTEMCTL=sc,
                   B6_RESCUE_MARK=os.path.join(t, "rescue"), B6_USB_LOG=os.path.join(t, "log"), B6_UDC=os.path.join(t, "udc"),
                   B6_USB_OFF=os.path.join(t, "usb-off"))
        run = lambda *a: subprocess.run(["sh", usb, *a], env=env, capture_output=True, text=True, timeout=30)
        ports = lambda: sorted(x for x in os.listdir(conf) if x.startswith("acm."))
        assert run("network").stdout == "network: off\n" and run("network", "check").returncode == 1
        assert run("start").returncode == 0 and ports() == ["acm.GS0"] and name() == "acm" and udc() == "musb", (ports(), name())
        assert not os.path.exists(calls)
        r = run("network", "on")
        assert r.stdout == "network: on\n" and run("network", "check").returncode == 0, r
        assert open(calls).read().split("\n")[:2] == ["restart b6-usb.service", "restart b6net.service"]
        assert run("stop").returncode == 0 and ports() == ["acm.GS0", "acm.GS1"] and name() == "acm+acm" and udc() == "musb"
        os.unlink(calls)
        open(env["B6_USB_CONF"], "a").write("OTHER=1\n")
        assert run("network", "off").stdout == "network: off\n"
        assert open(calls).read().split("\n")[:2] == ["stop b6net.service", "restart b6-usb.service"]
        assert open(env["B6_USB_CONF"]).read() == "OTHER=1\nUSB_NETWORK=no\n"
        run("start")
        assert ports() == ["acm.GS0"] and udc() == "musb"
        # the rescue system: on without a setting; a setting counts there too
        open(env["B6_RESCUE_MARK"], "w").close()
        assert run("network", "check").returncode == 1
        os.unlink(env["B6_USB_CONF"])
        assert run("network", "check").returncode == 0
        assert run("network", "maybe").returncode == 2


def main():
    s = open(P).read()
    assert subprocess.run(["sh", "-n", P]).returncode == 0
    start = s[s.index("\nstart() {"):]
    bound = start[start.index('if [ -n "$(cat "$G/UDC" 2>/dev/null)" ]; then'):]
    bound = bound[:bound.index("\n\tfi\n")]
    assert '[ -e "$G/configs/c.1/ffs.mtp" ] || ! command -v umtprd > /dev/null' in bound
    assert bound.index("return 0") < bound.index('echo "" > "$G/UDC"')     # early return before unbinding
    assert "if ! ls configs/c.1 | grep -q '^acm\\.'; then" in start
    assert start.index("log=/var/log/b6-usb.log") < start.index('echo "" > "$G/UDC" 2>> "$log"')
    assert start.index("mtp_setup") < start.index('> "$G/UDC" && [ -n')       # descriptors before binding
    debian()
    print("b6-usb self-test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
