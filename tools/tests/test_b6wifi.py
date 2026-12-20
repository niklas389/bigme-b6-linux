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
    test_powersave(src)
    test_wpa3(src)
    print("b6-wifi self-test OK")


WPA_SAMPLE = """ctrl_interface=/run/wpa_supplicant
update_config=1

network={
\tssid="A"
\tpsk="secret pass}"
}

network={
\tssid="B"
\tpsk=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
}
network={
\tssid="C"
\tkey_mgmt=NONE
}
network={
\tssid="D"
\tpsk="x12345678"
\tkey_mgmt=WPA-PSK
\tieee80211w=0
\tdisabled=1
}
network={
\tssid="E"
\tpsk="y12345678"
\tkey_mgmt=SAE WPA-PSK WPA-PSK-SHA256
\tieee80211w=1
}
network={
\tssid="F"
\tkey_mgmt=WPA-EAP
\tidentity="u"
\tpassword="p"
}
network={
\tssid="G"
\tpsk="old wpa1 only"
\tproto=WPA
}
network={
\tssid="H"
\tpsk="pmf required"
\tieee80211w=2
}
"""


def test_powersave(src):
    """power save: POWER_SAVE in the config, bit 20 of the driver's quirks before a WiFi start, iw at run time"""
    um = src[src.index("up_mainline() {"):]
    um = um[:um.index("\n}\n")]
    assert um.index("set_country") < um.index("ps_quirk") < um.index('echo 0 > "$r/soft"') and um.count("ps_quirk") == 1
    assert "PS_BIT=1048576" in src and 1 << 20 == 1048576
    with tempfile.TemporaryDirectory() as t:
        conf, q, net, iwlog, iw = (os.path.join(t, n) for n in ("b6-wifi.conf", "quirks", "net", "iw.log", "iw"))
        open(conf, "w").write("COUNTRY=DE\n")
        open(q, "w").write("262379\n")
        open(iw, "w").write('#!/bin/sh\necho "$*" >> %s\n' % iwlog)
        os.chmod(iw, 0o755)
        os.mkdir(net)
        env = {**os.environ, "B6_WIFI_CONF": conf, "B6_IW": iw, "B6_RUN": t, "B6_WIFI_QUIRKS": q, "B6_NET": net,
               "B6_CONSYS": "/nonexistent", "B6_ANDROID": "/nonexistent"}

        def run(*a):
            return subprocess.run(["sh", B6WIFI, *a], capture_output=True, text=True, env=env)
        assert run("powersave").stdout == "powersave: on (active)\n"     # no POWER_SAVE line: on (default)
        assert open(conf).read() == "COUNTRY=DE\n"
        r = run("powersave", "on")                       # WiFi off: stored, taken at the next start
        assert r.stdout == "powersave: on (active)\n" and open(conf).read() == "COUNTRY=DE\nPOWER_SAVE=yes\n", r
        assert not os.path.exists(iwlog)
        os.mkdir(os.path.join(net, "wlan0"))             # WiFi on, started without the bit
        assert run("powersave").stdout == "powersave: on (restart needed)\n"
        assert run("powersave", "on").stdout == "powersave: on (restart needed)\n" and not os.path.exists(iwlog)
        open(q, "w").write("%d\n" % (262379 | 1 << 20))  # ... started with it: at once
        assert run("powersave", "on").stdout == "powersave: on (active)\n"
        assert open(iwlog).read() == "dev wlan0 set power_save on\n"
        r = run("powersave", "off")
        assert r.stdout == "powersave: off\n" and open(conf).read() == "COUNTRY=DE\nPOWER_SAVE=no\n", r
        assert open(iwlog).read().splitlines()[-1] == "dev wlan0 set power_save off"
        for bad in ("yes", "1", "on;id"):
            r = run("powersave", bad)
            assert r.returncode == 2 and open(conf).read() == "COUNTRY=DE\nPOWER_SAVE=no\n", (bad, r)
        assert open(q).read() == "%d\n" % (262379 | 1 << 20)   # the command never writes the parameter
        # ps_quirk (before a WiFi start): only bit 20 follows the config
        fn = "\n".join(re.search(r"^%s\(\) \{.*?(?:\}$|^\})" % n, src, re.M | re.S).group(0)
                       for n in ("conf_get", "ps_conf", "ps_session", "ps_quirk"))
        sh = 'CONFFILE=%s; QUIRKS=%s; PS_BIT=1048576; log() { echo "$*"; }\n%s\nps_quirk\n' % (conf, q, fn)
        for setting, before, after in (("no", 262379 | 1 << 20, 262379), ("no", 262379, 262379),
                                       ("yes", 262379, 262379 | 1 << 20), ("yes", 3 | 1 << 20, 3 | 1 << 20),
                                       (None, 262379, 262379 | 1 << 20)):      # no line: on
            open(conf, "w").write("POWER_SAVE=%s\n" % setting if setting else "COUNTRY=DE\n")
            open(q, "w").write("%d\n" % before)
            r = subprocess.run(["sh", "-c", sh], capture_output=True, text=True)
            assert r.returncode == 0 and int(open(q).read()) == after, (setting, before, r)


def test_wpa3(src):
    """b6-wifi wpa3 / the upgrade at "up": saved WPA2 passphrase networks also get SAE + optional PMF; hex keys,
    open, enterprise, WPA1-only and SAE entries stay; nothing while wpa_supplicant runs; passphrases never printed."""
    NEW = "\tkey_mgmt=SAE WPA-PSK WPA-PSK-SHA256\n"
    with tempfile.TemporaryDirectory() as t:
        conf, wconf, sock = os.path.join(t, "b6-wifi.conf"), os.path.join(t, "wpa.conf"), os.path.join(t, "ctrl")
        env = {**os.environ, "B6_WIFI_CONF": conf, "B6_WPA_CONF": wconf, "B6_WPA_CTRL": sock, "B6_RUN": t,
               "B6_CONSYS": "/nonexistent", "B6_ANDROID": "/nonexistent", "PATH": t + ":" + os.environ["PATH"]}

        def run(*a):
            return subprocess.run(["sh", B6WIFI, *a], capture_output=True, text=True, env=env)
        r = run("wpa3")
        assert r.returncode == 0 and "no saved networks" in r.stdout, r
        open(wconf, "w").write(WPA_SAMPLE)
        os.chmod(wconf, 0o600)
        # wpa_supplicant runs (control socket + process): counted, not changed
        import socket
        sk = socket.socket(socket.AF_UNIX)
        sk.bind(sock)
        open(os.path.join(t, "pidof"), "w").write("#!/bin/sh\necho 123\n")
        os.chmod(os.path.join(t, "pidof"), 0o755)
        r = run("wpa3")
        assert "1 network(s) with WPA3, 3 to upgrade at the next WiFi start, 1 without the passphrase" in r.stdout, r
        assert open(wconf).read() == WPA_SAMPLE
        # switched off in the config
        os.remove(os.path.join(t, "pidof"))
        open(os.path.join(t, "pidof"), "w").write("#!/bin/sh\nexit 1\n")
        os.chmod(os.path.join(t, "pidof"), 0o755)
        open(conf, "w").write("COUNTRY=DE\nWPA3_UPGRADE=no\n")
        r = run("wpa3")
        assert "upgrade switched off" in r.stdout and open(wconf).read() == WPA_SAMPLE, r
        open(conf, "w").write("COUNTRY=DE\n")
        # the upgrade
        r = run("wpa3")
        assert "WPA3: 3 saved network(s)" in r.stdout, r
        assert "4 network(s) with WPA3, 0 to upgrade at the next WiFi start, 1 without the passphrase (WPA2 only), 3 other" in r.stdout, r
        for secret in ("secret pass", "x12345678", "0123456789abcdef", "pmf required"):
            assert secret not in r.stdout + r.stderr
        new = open(wconf).read()
        blocks = dict((b.split('ssid="')[1][0], b) for b in new.split("network={")[1:])
        assert blocks["A"] == '\n\tssid="A"\n\tpsk="secret pass}"\n' + NEW + "\tieee80211w=1\n}\n\n", blocks["A"]
        assert blocks["D"] == '\n\tssid="D"\n\tpsk="x12345678"\n' + NEW + "\tieee80211w=1\n\tdisabled=1\n}\n"
        assert blocks["H"] == '\n\tssid="H"\n\tpsk="pmf required"\n\tieee80211w=2\n' + NEW + "}\n"   # PMF kept
        old = dict((b.split('ssid="')[1][0], b) for b in WPA_SAMPLE.split("network={")[1:])
        for k in "BCEFG":
            assert blocks[k] == old[k], k
        assert new.startswith("ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n\nnetwork={")
        assert os.stat(wconf).st_mode & 0o777 == 0o600 and not os.path.exists(wconf + ".b6new")
        # again: nothing left to do, file unchanged
        r = run("wpa3")
        assert "WPA3:" not in r.stdout and open(wconf).read() == new, r
        # a block without its closing brace: left alone
        broken = 'network={\n\tssid="X"\n\tpsk="no end of block"\n'
        open(wconf, "w").write(broken)
        r = run("wpa3")
        assert open(wconf).read() == broken and "no end of block" not in r.stdout + r.stderr, r
        sk.close()
    up = src[src.index("\nup() {"):]
    assert up.index("wpa3_upgrade") < up.index("if mainline; then up_mainline; return; fi")
    assert "wpa_running && return 0" in src


if __name__ == "__main__":
    main()
