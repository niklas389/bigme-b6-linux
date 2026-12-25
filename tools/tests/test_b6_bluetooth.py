#!/usr/bin/env python3
"""Self-test for b6-bluetooth (on/off/address with a fake sysfs) and its unit and package (docs/bluetooth.md). The
driver part is in test_b6_consys.py."""
import os
import re
import subprocess
import tempfile
import threading
import time

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SH = os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-bluetooth")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def main():
    subprocess.run(["sh", "-n", SH], check=True)
    with tempfile.TemporaryDirectory() as d:
        def w(p, t):
            p = os.path.join(d, p)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            open(p, "w").write(t)
        for i, (name, typ) in enumerate((("b6-consys-wifi", "wlan"), ("b6-consys-bt", "bluetooth"))):
            w("rfkill/rfkill%d/name" % i, name + "\n")
            w("rfkill/rfkill%d/type" % i, typ + "\n")
            w("rfkill/rfkill%d/soft" % i, "1\n")
        w("dev/bt_address", "")
        os.makedirs(d + "/bt")
        env = dict(os.environ, B6_BT_ADDR=d + "/state/addr", B6_BT_DEV=d + "/dev", B6_RFKILL_CLASS=d + "/rfkill",
                   B6_BT_CLASS=d + "/bt", B6_BT_TIMEOUT="3")

        def run(*a):
            return subprocess.run(["sh", SH, *a], env=env, capture_output=True, text=True)
        assert run("status").stdout == "off\n"
        soft = d + "/rfkill/rfkill1/soft"

        def kernel():                          # hci0 appears after the unblock
            for _ in range(100):
                if open(soft).read().strip() == "0":
                    break
                time.sleep(0.02)
            time.sleep(0.2)
            w("rfkill/rfkill2/type", "bluetooth\n")
            w("rfkill/rfkill2/name", "hci0\n")
            w("rfkill/rfkill2/soft", "1\n")
            os.makedirs(d + "/bt/hci0")
        t = threading.Thread(target=kernel)
        t.start()
        r = run("on")
        t.join()
        assert r.returncode == 0, r.stderr
        a = open(d + "/dev/bt_address").read()
        assert re.fullmatch(r"02(:[0-9a-f]{2}){5}\n", a), "address"
        assert os.stat(d + "/state/addr").st_mode & 0o077 == 0
        assert open(d + "/rfkill/rfkill2/soft").read().strip() == "0"
        assert open(d + "/rfkill/rfkill0/soft").read().strip() == "1", "WiFi's switch is not touched"
        assert run("status").stdout == "on\n"
        assert run("address").returncode == 0 and open(d + "/dev/bt_address").read() == a, "the address stays"
        assert a.strip() not in r.stdout + r.stderr
        os.rmdir(d + "/bt/hci0")
        assert run("off").returncode == 0 and open(soft).read().strip() == "1"
        env["B6_BT_TIMEOUT"] = "1"
        r = run("on")                          # hci0 never comes
        assert r.returncode == 1 and "no hci0" in r.stderr
        env["B6_BT_DEV"] = d + "/none"
        assert run("on").returncode == 1
        assert run().returncode == 2
    u = rd("debian", "overlay", "etc", "systemd", "system", "b6-bluetooth.service")
    assert "ExecStart=/usr/local/sbin/b6-bluetooth on" in u and "ExecStop=/usr/local/sbin/b6-bluetooth off" in u
    assert "[Install]" not in u
    pk = rd("debian", "pkg.sh")
    assert re.search(r"for f in [^;]*\bb6-bluetooth\b[^;]*;", pk) and re.search(r'deb base [^\n]*\bbluez\b', pk)
    assert re.search(r"\bbluez\b", rd("debian", "build.sh"))
    print("b6-bluetooth self-test OK")


if __name__ == "__main__":
    main()
