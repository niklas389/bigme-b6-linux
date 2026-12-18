#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-wifi (the parts that run without the hardware).

1. Shell syntax; unknown command -> exit 2.
2. mac(): the first call generates a locally administered unicast MAC (02:xx:xx:xx:xx:xx) and
   stores it; later calls return the same address; only the address goes to stdout.
3. Mainline: with a b6-consys directory (B6_CONSYS) "status" reports it; up/down use it, not the Android chroot.
4. Country: automatic from the time zone (zone.tab), configured value wins, "auto" resets, invalid codes
   rejected without touching the config; every change applied with "iw reg set"; set at every "up"."""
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
    # rfkill switch (kernel #127+): found by name among other rfkill devices, preferred over debugfs
    with tempfile.TemporaryDirectory() as t:
        for n, name, soft in (("rfkill0", "phy0", "0"), ("rfkill3", "b6-consys-wifi", "1")):
            os.mkdir(os.path.join(t, n))
            open(os.path.join(t, n, "name"), "w").write(name + "\n")
            open(os.path.join(t, n, "soft"), "w").write(soft + "\n")
        r = subprocess.run(["sh", B6WIFI, "status"], capture_output=True, text=True,
                           env={**os.environ, "B6_RFKILL_CLASS": t, "B6_CONSYS": "/nonexistent",
                                "B6_ANDROID": "/nonexistent"})
        assert r.returncode == 0 and "rfkill rfkill3 b6-consys-wifi: soft 1" in r.stdout and "module" not in r.stdout, r
    up = src[src.index("up() {"):]
    assert up.index("if mainline; then up_mainline; return; fi") < up.index("insmod")
    um = src[src.index("up_mainline() {"):src.index("up() {")]
    assert um.index('echo 0 > "$r/soft"') < um.index('echo 1 > "$CONSYS/wifi"') < um.index("setmac") < \
        um.index("ip link set wlan0 up")
    assert '[ "$(cat "$r/soft")" = 1 ] && die' in um     # a failed kernel start blocks the switch again
    assert um.index("wait_for /sys/class/net/wlan0") < um.index('[ "$(cat "$w/type" 2>/dev/null)" = wlan ]') < \
        um.index("setmac")                               # wiphy switch (phy0) unblocked before the interface goes up
    dn = src[src.index("down() {"):src.index("status() {")]
    assert dn.index('echo 1 > "$r/soft"') < dn.index("wait_gone /sys/class/net/wlan0") < dn.index('echo 0 > "$CONSYS/wifi"')
    with tempfile.TemporaryDirectory() as t:
        conf, tz, zt, iwlog = (os.path.join(t, n) for n in ("b6-wifi.conf", "timezone", "zone.tab", "iw.log"))
        open(conf, "w").write("# comment\nCOUNTRY=\n")
        open(tz, "w").write("Europe/Berlin\n")
        open(zt, "w").write("# comment\nAT\t+4813+01620\tEurope/Vienna\nDE\t+5230+01322\tEurope/Berlin\n")
        iw = os.path.join(t, "iw")
        iw_ok = ('#!/bin/sh\necho "$*" >> %s\n[ "$1 $2" = "reg get" ] && printf "global\\ncountry DE: DFS-ETSI\\n"\n'
                 'exit 0\n' % iwlog)
        open(iw, "w").write(iw_ok)
        os.chmod(iw, 0o755)
        lt = os.path.join(t, "localtime")                # absent first: /etc/timezone decides (Alpine)
        env = {**os.environ, "B6_WIFI_CONF": conf, "B6_TZ": tz, "B6_ZONETAB": zt, "B6_IW": iw, "B6_RUN": t, "B6_LOCALTIME": lt,
               "B6_CONSYS": "/nonexistent", "B6_ANDROID": "/nonexistent"}

        def run(*a):
            return subprocess.run(["sh", B6WIFI, *a], capture_output=True, text=True, env=env)
        r = run("country")
        assert r.returncode == 0 and "country: DE (automatic)" in r.stdout and "kernel: DE" in r.stdout, r
        assert not os.path.exists(iwlog) or "reg set" not in open(iwlog).read()   # reading changes nothing
        r = run("country", "at")
        assert r.returncode == 0 and "country: AT (configured)" in r.stdout, r
        assert open(conf).read() == "# comment\nCOUNTRY=AT\n"
        assert open(iwlog).read().splitlines()[-3:] == ["reg reload", "reg set AT", "reg get"]   # db once per boot
        for bad in ("DEU", "d", "1A", "DE;reboot"):
            r = run("country", bad)
            assert r.returncode == 2 and "invalid country" in r.stderr, (bad, r)
        assert open(conf).read() == "# comment\nCOUNTRY=AT\n"
        r = run("country", "auto")
        assert "country: DE (automatic)" in r.stdout and open(iwlog).read().splitlines()[-3:] == ["reg get", "reg set DE", "reg get"], r
        assert open(iwlog).read().count("reg reload") == 1
        # a database the kernel rejects: logged, retried at the next call
        os.remove(os.path.join(t, "b6-wifi.regdb"))
        open(iw, "w").write('#!/bin/sh\necho "$*" >> %s\n[ "$1 $2" = "reg reload" ] && exit 195\n'
                            '[ "$1 $2" = "reg get" ] && printf "global\\ncountry 00: DFS-UNSET\\n"\nexit 0\n' % iwlog)
        r = run("country", "de")
        assert "regulatory.db not loaded" in r.stdout and "kernel: 00" in r.stdout, r
        assert not os.path.exists(os.path.join(t, "b6-wifi.regdb"))
        open(iw, "w").write(iw_ok)
        r = run("country", "auto")
        assert "regulatory.db not loaded" not in r.stdout and open(iwlog).read().count("reg reload") == 3, r
        open(tz, "w").write("Pacific/Nowhere\n")
        assert "country: 00 (automatic)" in run("country").stdout
        os.symlink("../usr/share/zoneinfo/Europe/Vienna", lt)   # Debian: timedated sets only the link
        assert "country: AT (automatic)" in run("country").stdout
        os.unlink(conf)
        r = run("country", "00")
        assert "country: 00 (configured)" in r.stdout and open(conf).read() == "COUNTRY=00\n", r
    um = src[src.index("up_mainline() {"):]
    um = um[:um.index("\n}\n")]
    # mainline: before the WiFi start (a domain change during the firmware start hung the driver), once
    assert um.index("set_country") < um.index('echo 0 > "$r/soft"') < um.index('echo 1 > "$CONSYS/wifi"')
    assert um.count("set_country") == 1
    body = src[src.index("up() {"):]
    body = body[:body.index("\n}\n")]
    assert body.index('wait_for /sys/class/net/wlan0') < body.index("set_country") < body.index("setmac")
    print("b6-wifi self-test OK")


if __name__ == "__main__":
    main()
