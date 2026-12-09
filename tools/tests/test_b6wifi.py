#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-wifi (the parts that run without the hardware).

1. Shell syntax; unknown command -> exit 2.
2. mac(): the first call generates a locally administered unicast MAC (02:xx:xx:xx:xx:xx) and
   stores it; later calls return the same address; only the address goes to stdout.
3. Mainline: with a b6-consys directory (B6_CONSYS) "status" reports it; up/down use it, not the Android chroot."""
import os
import re
import subprocess
import tempfile

B6WIFI = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "overlay", "usr",
                      "local", "sbin", "b6-wifi")


def main():
    subprocess.run(["sh", "-n", B6WIFI], check=True)
    assert subprocess.run(["sh", B6WIFI, "bogus"], capture_output=True).returncode == 2
    src = open(B6WIFI).read()
    fn = re.search(r"^mac\(\) \{\n.*?^\}\n", src, re.M | re.S).group(0)
    with tempfile.TemporaryDirectory() as t:
        mf = os.path.join(t, "lib", "mac")
        script = 'log() { echo "log: $*"; }\nMACFILE=%s\n%s\nmac\n' % (mf, fn)
        runs = [subprocess.run(["sh", "-c", script], capture_output=True, text=True, check=True) for _ in range(2)]
        a, b = runs[0].stdout.strip(), runs[1].stdout.strip()
        assert re.fullmatch(r"02(:[0-9a-f]{2}){5}", a), runs[0]
        assert a == b == open(mf).read().strip(), (a, b)
        assert "new WiFi MAC" in runs[0].stderr and not runs[1].stderr, runs
    with tempfile.TemporaryDirectory() as t:
        for f, v in (("wifi", "0\n"), ("power", "0\n")):
            open(os.path.join(t, f), "w").write(v)
        r = subprocess.run(["sh", B6WIFI, "status"], capture_output=True, text=True,
                           env={**os.environ, "B6_CONSYS": t, "B6_ANDROID": "/nonexistent"})
        assert r.returncode == 0 and "b6-consys: wifi 0, power 0" in r.stdout and "module" not in r.stdout, r
    up = src[src.index("up() {"):]
    assert up.index("if mainline; then up_mainline; return; fi") < up.index("insmod")
    um = src[src.index("up_mainline() {"):src.index("up() {")]
    assert um.index('echo 1 > "$CONSYS/wifi"') < um.index("setmac") < um.index("ip link set wlan0 up")
    dn = src[src.index("down() {"):src.index("status() {")]
    assert 'echo 0 > "$CONSYS/wifi"' in dn
    print("b6-wifi self-test OK")


if __name__ == "__main__":
    main()
