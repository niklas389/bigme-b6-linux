#!/usr/bin/env python3
"""Self-test of the Qt Settings app (qt/settings: b6-settings, b6-settings-helper; docs/system-app.md "Settings").

Static: no animations, Settings icons exist in the Material Symbols font (when fetched), the helper never offers
  GET_NETWORK psk.
Helper (host build, requests on stdin): allowed conf keys/values written atomically, others refused; wpa requests
  reach a fake wpa_supplicant only when allowlisted (passphrase quoted 8..63 printable ASCII, ssid hex, fixed
  key_mgmt); country and apt run their commands with the output streamed.
App (SDK amd64, offscreen; the real helper behind a socket, fake wpa_supplicant, fake systemctl/timedatectl/
  localectl, host einkd for keys/display mode/auto sleep): every page loads without QML warnings; WiFi lists and
  connects a new WPA2/WPA3 network (exact wpa requests, no passphrase in the app's output); auto sleep and a wake
  switch land in b6-power.conf and einkd; a soft key choice lands in einkd's keys file; time zone, network time and
  language go to timedatectl/localectl/systemctl as polkit-checked calls; the Network page shows the details of the
  connected network and of one in range; System updates: check (package list with versions and sizes, no apt
  output), install with progress from apt's status lines, Details, a failed check, an upgrade still running for
  a closed app; the helper finishes an upgrade when its client goes away; German strings under de_DE."""
import importlib.util
import os
import re
import shutil
import signal
import socket
import subprocess
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("test_einkd", os.path.join(HERE, "test_einkd.py"))
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)
Q = os.path.join(REPO, "qt", "settings")
COMMON = os.path.join(REPO, "qt", "common")
MAT = os.path.join(REPO, "work", "src", "fonts", "material")
SDK = os.path.join(REPO, "work", "qt", "sdk-amd64")
T = os.path.join(REPO, "work", "qt", "t4")          # /work/qt/t4 inside the SDK root
TT = "/work/qt/t4"


def rd(*p):
    with open(os.path.join(*p), encoding="utf-8") as f:
        return f.read()


def write(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


def static():
    for f in os.listdir(os.path.join(Q, "qml")):
        s = rd(Q, "qml", f)
        assert not re.search(r"\b(Behavior|NumberAnimation|PropertyAnimation|Transition)\b", s), f
    icons = rd(COMMON, "Icons.qml")
    cpf = os.path.join(MAT, "MaterialSymbolsRounded.codepoints")
    if os.path.exists(cpf):
        table = {}
        for line in open(cpf):
            n, c = line.split()
            table.setdefault(n, c)
        cps = dict(re.findall(r'readonly property string (\w+): "\\u([0-9a-f]{4})"', icons))
        want = {"keyboard": "keyboard", "schedule": "schedule", "language": "language", "info": "info",
                "chevronLeft": "chevron_left", "lock": "lock", "check": "check", "systemUpdate": "system_update",
                "storage": "storage", "reset": "settings_backup_restore"}
        for k, n in want.items():
            assert cps[k] == table[n], (k, cps[k], table[n])
        bars = re.findall(r'\\u([0-9a-f]{4})', icons.split("wifiBars:")[1].split("]")[0])
        assert bars == [table[n] for n in ("signal_wifi_0_bar", "network_wifi_1_bar", "network_wifi_2_bar",
                                          "network_wifi_3_bar", "signal_wifi_4_bar")], bars
    # header actions: a constant list and fixed positions (a rebuilt row once put both buttons on one spot on the
    # reader: the tap on the scan icon opened the advanced settings)
    mq = rd(Q, "qml", "Main.qml")
    acts = mq[mq.index("id: acts"):mq.index("Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: Style.border")]
    assert "x: index * Style.header" in acts and "Row {" not in acts and "page.item.actionEnabled(modelData.name)" in acts
    wp = rd(Q, "qml", "WifiPage.qml")
    al = re.search(r"readonly property var actions: (\[.*?\])\n", wp).group(1)
    assert "Wifi." not in al and "function" not in al, al
    # b6-consys fault (the chip does not power on): warning on the WiFi page, from the driver's sysfs attribute
    assert 'objectName: "wifi-fault"' in wp and "visible: Wifi.fault" in wp and "Icons.wifiFault" in wp
    wc = rd(Q, "wifi.cpp")
    assert '/sys/bus/platform/devices/18002000.wifi-consys/fault' in wc and 'trimmed() == "1"' in wc
    assert "Der WLAN-Chip antwortet nicht" in rd(Q, "i18n", "b6-settings_de.ts")
    h = rd(Q, "helper", "b6-settings-helper.c")
    unit = rd(REPO, "debian", "overlay", "etc", "systemd", "system", "b6-settings-helper@.service")
    assert "B6_HELPER_ANY_PEER" not in unit and "Environment" not in unit
    assert '"ssid", "key_mgmt", "ieee80211w", NULL' in h and "getf[] = { \"psk\"" not in h
    assert "SO_PEERCRED" in h


# ---------------------------------------------------------------- fake wpa_supplicant

class FakeWpa:
    """unix datagram server answering wpa_supplicant control requests; records every request"""

    def __init__(self, path):
        self.path, self.got, self.state = path, [], {"next": 1, "selected": None}
        if os.path.exists(path):
            os.unlink(path)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.s.bind(path)
        self.t = threading.Thread(target=self.loop, daemon=True)
        self.t.start()

    def answer(self, cmd):
        if cmd == "STATUS":
            return ("bssid=02:00:00:00:00:01\nfreq=5300\nwpa_state=COMPLETED\nid=0\nssid=HomeNet\n"
                    "pairwise_cipher=CCMP\nkey_mgmt=WPA2-PSK\nwifi_generation=5\nip_address=192.168.1.5\n"
                    "address=02:00:00:00:00:aa\n")
        if cmd == "SIGNAL_POLL":
            return "RSSI=-65\nLINKSPEED=433\nNOISE=9999\nFREQUENCY=5300\nWIDTH=80 MHz\n"
        if cmd == "LIST_NETWORKS":
            return "network id / ssid / bssid / flags\n0\tHomeNet\tany\t[CURRENT]\n"
        if cmd == "SCAN_RESULTS":
            return ("bssid / frequency / signal level / flags / ssid\n"
                    "02:00:00:00:00:01\t2412\t-50\t[WPA2-PSK-CCMP][ESS]\tHomeNet\n"
                    "02:00:00:00:00:02\t5180\t-70\t[WPA2-PSK+SAE-CCMP][ESS]\tCafe\n"
                    "02:00:00:00:00:05\t2462\t-75\t[WPA2-PSK+SAE-CCMP][ESS]\tCafe\n"
                    "02:00:00:00:00:03\t2437\t-80\t[ESS]\tOpen\n"
                    "02:00:00:00:00:04\t2437\t-60\t[WPA2-PSK-CCMP][ESS]\t\\x00\\x00\n")
        if cmd == "ADD_NETWORK":
            n = self.state["next"]
            self.state["next"] += 1
            return "%d\n" % n
        if cmd.startswith("GET_NETWORK"):
            return '"x"'
        return "OK\n"

    def loop(self):
        while True:
            try:
                data, addr = self.s.recvfrom(4096)
            except OSError:
                return
            cmd = data.decode()
            self.got.append(cmd)
            self.s.sendto(self.answer(cmd).encode(), addr)

    def close(self):
        self.s.close()
        os.unlink(self.path)


# ---------------------------------------------------------------- helper

def helper_bin():
    exe = os.path.join(T, "b6-settings-helper")
    r = subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", "-O2", "-o", exe,
                        os.path.join(Q, "helper", "b6-settings-helper.c")], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    return exe


def frames(data):
    out = []
    while data:
        head, rest = data.split(b"\n", 1)
        st, n = head.split(b"\t")
        n = int(n)
        out.append((st.decode(), rest[:n].decode()))
        data = rest[n:]
    return out


def helper_env():
    return dict(os.environ, B6_POWER_CONF=os.path.join(T, "etc", "b6-power.conf"),
                B6_TIME_CONF=os.path.join(T, "etc", "b6-time.conf"), B6_WPA_CTRL=os.path.join(T, "wpa"),
                B6_WIFI_CMD=os.path.join(T, "hostbin", "b6-wifi"), B6_FACTORY_CMD=os.path.join(T, "hostbin", "b6-factory-reset"),
                B6_USB_CMD=os.path.join(T, "hostbin", "b6-usb"),
                B6_RESCUE_CMD=os.path.join(T, "hostbin", "b6-rescue"), B6_APT=os.path.join(T, "hostbin", "apt-get"),
                B6_APT_STAMP=os.path.join(T, "sys", "var", "lib", "b6", "apt-checked"),
                B6_UPDATE_STATUS=os.path.join(T, "sys", "run", "b6-update.status"),
                B6_APT_EMPTY=os.path.join(T, "apt-empty"))


def helper_req(exe, *lines):
    r = subprocess.run([exe], input=("".join(l + "\n" for l in lines)).encode(), capture_output=True,
                       env=helper_env(), timeout=20)
    return frames(r.stdout)


def setup():
    if os.path.exists(T):
        shutil.rmtree(T)
    os.makedirs(T)
    write(os.path.join(T, "etc", "b6-power.conf"), "# power\nAUTO_SLEEP=10\nUSB_WAKE=yes\n")
    write(os.path.join(T, "hostbin", "b6-wifi"),
          '#!/bin/sh\necho "args: $*" >> %s/wifi.log\n'
          'if [ "$1" = powersave ]; then\n\t[ -z "$2" ] || echo "$2" > %s/ps\n'
          '\tif [ "$(cat %s/ps 2>/dev/null)" = on ]; then echo "powersave: on (restart needed)"; else echo "powersave: off"; fi\n'
          '\texit 0\nfi\necho "country: DE (automatic)"\n' % (T, T, T), 0o755)
    write(os.path.join(T, "hostbin", "b6-usb"),
          '#!/bin/sh\necho "$*" >> %s/usb.log\n[ -z "$2" ] || echo "$2" > %s/usbnet\n'
          'echo "network: $(cat %s/usbnet 2>/dev/null || echo off)"\n' % (T, T, T), 0o755)
    write(os.path.join(T, "hostbin", "b6-factory-reset"),
          '#!/bin/sh\necho "$1" >> %s/factory.log\n[ ! -e %s/factory.low ] || { echo "battery below 30 %%" >&2; exit 1; }\n'
          'if [ "$1" = check ]; then echo "ok 2026-12-26 v9 debian"; else echo restarting; fi\n' % (T, T), 0o755)
    write(os.path.join(T, "hostbin", "b6-rescue"),
          '#!/bin/sh\necho "$1" >> %s/rescue.log\ncase $1 in status) cat %s/rescue.state ;; start) echo restarting ;; '
          'update) echo "rescue: no network"; exit 1 ;; esac\n' % (T, T), 0o755)
    # fake apt-get: update and upgrade write status lines to fd 3 (APT::Status-Fd=3); --print-uris lists two
    # upgrades and a new package (one with an epoch); $T/apt.fail makes update fail; the upgrade takes
    # $T/apt.slow seconds per step and logs when it has finished ("apt done": also after the client has gone)
    write(os.path.join(T, "hostbin", "apt-get"), """#!/bin/sh
T=%s
echo "apt $*" >> $T/apt.log
case " $* " in
*" update "*)
	[ -e $T/apt.fail ] && { echo "E: Failed to fetch http://deb.example/dists/trixie/InRelease  no network"; exit 100; }
	echo "dlstatus:1:50.0000:Retrieving file 1 of 2" >&3
	echo "Hit:1 http://deb.example trixie InRelease"
	echo "dlstatus:2:100.0000:Retrieving file 2 of 2" >&3 ;;
*" --print-uris "*)
	echo "'http://deb.example/pool/libfoo1_1.1_arm64.deb' libfoo1_1.1_arm64.deb 2500000 SHA256:00"
	echo "'http://deb.example/pool/libnew2_0.5_arm64.deb' libnew2_0.5_arm64.deb 1000 SHA256:00"
	echo "'http://deb.example/pool/bar_1%%3a3%%7erc1_all.deb' bar_1%%3a3~rc1_all.deb 40000 " ;;
*" upgrade "*)
	d=$(cat $T/apt.slow 2>/dev/null || echo 0)
	[ -e /proc/self/fd/0 ] && [ "$(readlink /proc/self/fd/0)" = /dev/null ] || echo "apt: stdin is not /dev/null" >> $T/apt.log
	echo "Get:1 http://deb.example libfoo1 1.1 [2500 kB]"
	echo "dlstatus:1:60.0000:Retrieving file 1 of 3" >&3
	sleep $d
	echo "pmstatus:libfoo1:20.0000:Unpacking libfoo1 (arm64)" >&3
	echo "Unpacking libfoo1 (1.1) over (1.0) ..."
	sleep $d
	echo "pmstatus:bar:80.0000:Configuring bar (all)" >&3
	echo "Setting up bar (3) ..."
	sleep $d
	[ -e $T/apt.fail ] && { echo "E: Sub-process /usr/bin/dpkg returned an error code (1)"; exit 100; }
	echo "apt done env $DEBIAN_FRONTEND" >> $T/apt.log ;;
esac
exit 0
""" % T, 0o755)
    # in the SDK root (/work/qt/t4): fake system tools, sys tree, apps
    calls = TT + "/calls"
    write(os.path.join(T, "bin", "systemctl"), '#!/bin/sh\necho "systemctl $*" >> %s\n' % calls, 0o755)
    write(os.path.join(T, "bin", "localectl"), '#!/bin/sh\necho "localectl $*" >> %s\n' % calls, 0o755)
    write(os.path.join(T, "bin", "timedatectl"),
          '#!/bin/sh\necho "timedatectl $*" >> %s\n[ "$1" = show ] && printf "Timezone=Europe/Berlin\\nNTP=yes\\n'
          'NTPSynchronized=yes\\n"\nexit 0\n' % calls, 0o755)
    sysd = os.path.join(T, "sys")
    write(os.path.join(sysd, "sys/class/power_supply/battery/capacity"), "57\n")
    write(os.path.join(sysd, "sys/class/power_supply/battery/status"), "Discharging\n")
    write(os.path.join(sysd, "run/openrc/started/b6-wifi"), "")
    write(os.path.join(sysd, "proc/sys/kernel/osrelease"), "7.3.8-b6\n")
    write(os.path.join(sysd, "proc/uptime"), "7260.5 100.0\n")
    write(os.path.join(sysd, "etc/debian_version"), "13.3\n")
    write(os.path.join(sysd, "etc/b6-release"), "2026-12-12 test debian\n")
    write(os.path.join(sysd, "etc/default/locale"), "LANG=en_US.UTF-8\n")
    write(os.path.join(sysd, "proc/net/route"),
          "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"
          "wlan0\t00000000\t0101A8C0\t0003\t0\t0\t100\t00000000\t0\t0\t0\n"
          "wlan0\t0001A8C0\t00000000\t0001\t0\t0\t100\t00FFFFFF\t0\t0\t0\n"
          "usbnet0\t00000000\t022A10AC\t0003\t0\t0\t500\t00000000\t0\t0\t0\n")
    write(os.path.join(sysd, "run/systemd/resolve/resolv.conf"), "# resolved\nnameserver 192.168.1.1\nnameserver 9.9.9.9\n")
    os.makedirs(os.path.join(sysd, "var/lib/b6"), exist_ok=True)
    write(os.path.join(sysd, "var/lib/dpkg/status"),
          "Package: libfoo1\nStatus: install ok installed\nVersion: 1.0\n\n"
          "Package: bar\nStatus: install ok installed\nArchitecture: all\nVersion: 1:2\n\n"
          "Package: libnew2\nStatus: deinstall ok config-files\nVersion: 0.1\n\n"
          "Package: b6-base\nStatus: install ok installed\nVersion: 1.2.0\n\n"
          "Package: b6-release\nStatus: install ok installed\nVersion: 1.2.1\n\n"
          "Package: other\nStatus: install ok installed\nVersion: 9\n")
    now = int(time.time())
    log = "".join("%d %d Discharging %s\n" % (now - 86000 + i * 600, 90 - i // 4, "asleep" if i % 10 == 9 else "awake")
                  for i in range(140))
    write(os.path.join(T, "battery.log"), log)
    for i, (name, sym) in enumerate((("KOReader", "e666"), ("Terminal", "eb8e"), ("Settings", "e8b8"))):
        write(os.path.join(T, "apps", "%d0-%s.app" % (i + 1, name.lower())),
              "name=%s\nsymbol=%s\nexec=true\n" % (name, sym))
    shutil.copy(os.path.join(MAT, "MaterialSymbolsRounded.ttf"), os.path.join(T, "icons.ttf"))


def helper_unit(exe):
    wpa = FakeWpa(os.path.join(T, "wpa"))
    try:
        f = helper_req(exe, "ping", "conf\tAUTO_SLEEP\t5", "conf\tAUTO_SLEEP\t7", "conf\tUSB_WAKE\tno",
                       "conf\tSYSTEM_SLEEP\tno", "conf\tCLOCK_FORMAT\t12", "conf\tUSB_WAKE\tyes;reboot", "bogus")
        assert [s for s, _ in f] == ["OK", "OK", "ERR", "OK", "ERR", "OK", "ERR", "ERR"], f
        conf = rd(T, "etc", "b6-power.conf")
        assert conf == "# power\nAUTO_SLEEP=5\nUSB_WAKE=no\n", conf
        assert rd(T, "etc", "b6-time.conf") == "CLOCK_FORMAT=12\n"
        ok = ["STATUS", "SCAN", "SCAN_RESULTS", "LIST_NETWORKS", "ADD_NETWORK", "SAVE_CONFIG", "ENABLE_NETWORK all",
              "SELECT_NETWORK 3", "REMOVE_NETWORK 3", "GET_NETWORK 0 key_mgmt", "SET_NETWORK 1 ssid 43616665",
              'SET_NETWORK 1 psk "pass word!"', "SET_NETWORK 1 key_mgmt SAE WPA-PSK WPA-PSK-SHA256",
              "SET_NETWORK 1 ieee80211w 2", "SET_NETWORK 1 key_mgmt NONE"]
        bad = ["GET_NETWORK 0 psk", 'SET_NETWORK 1 psk "short"', "SET_NETWORK 1 ssid zz", "SET_NETWORK 1 ssid 616",
               "SET_NETWORK 1 key_mgmt WPA-EAP", "SET_NETWORK 1 priority 5", "BSS 0", "TERMINATE",
               "SELECT_NETWORK 1 2", "ENABLE_NETWORK -1", 'SET_NETWORK 1 psk "%s"' % ("x" * 64),
               'SET_NETWORK 1 psk "p\x01ssword"', "SET_NETWORK 1 ieee80211w 3", "DRIVER foo"]
        f = helper_req(exe, *("wpa\t" + c for c in ok + bad))
        assert [s for s, _ in f] == ["OK"] * len(ok) + ["ERR"] * len(bad), list(zip(ok + bad, f))
        time.sleep(0.2)
        assert wpa.got == ok, wpa.got
        assert f[3][1].startswith("network id"), f[3]
        f = helper_req(exe, "country\tFR", "country", "country\tde", "country\tauto", "country\tXX;id")
        assert [s for s, _ in f] == ["OUT", "OK", "OUT", "OK", "ERR", "OUT", "OK", "ERR"], f
        assert rd(T, "wifi.log").split("\n")[:3] == ["args: country FR", "args: country", "args: country auto"]
        f = helper_req(exe, "powersave\ton", "powersave", "powersave\toff", "powersave\tyes", "powersave\ton;id")
        assert [s for s, _ in f] == ["OUT", "OK", "OUT", "OK", "OUT", "OK", "ERR", "ERR"], f
        assert f[0][1] == "powersave: on (restart needed)\n" and f[4][1] == "powersave: off\n", f
        assert rd(T, "wifi.log").split("\n")[3:6] == ["args: powersave on", "args: powersave", "args: powersave off"]
        f = helper_req(exe, "usbnet\ton", "usbnet", "usbnet\toff", "usbnet\tcheck")
        assert [s for s, _ in f] == ["OUT", "OK", "OUT", "OK", "OUT", "OK", "ERR"] and f[2][1] == "network: on\n", f
        assert rd(T, "usb.log") == "network on\nnetwork\nnetwork off\n", rd(T, "usb.log")
        # apt check: two commands, one final frame; phases and apt's status lines as STA; the stamp is touched
        f = helper_req(exe, "apt\tcheck", "apt\tinstall\tfoo")
        assert f[-1] == ("ERR", "not allowed") and [x for x in f if x[0] == "OK"] == [("OK", "0")], f
        sta = [p for s, p in f if s == "STA"]
        assert sta == ["b6:phase:update", "dlstatus:1:50.0000:Retrieving file 1 of 2",
                       "dlstatus:2:100.0000:Retrieving file 2 of 2", "b6:phase:list"], sta
        out = "".join(p for s, p in f if s == "OUT")
        assert "libnew2_0.5_arm64.deb 1000" in out, out
        log = rd(T, "apt.log").split("\n")
        empty = os.path.join(T, "apt-empty")
        assert log[:2] == ["apt -q -o APT::Status-Fd=3 -o APT::Update::Error-Mode=any update",
                           "apt -qq --print-uris --with-new-pkgs -o Dir::Cache::archives=%s upgrade" % empty], log
        assert os.path.isdir(empty) and not os.listdir(empty)
        stamp = os.path.join(T, "sys", "var", "lib", "b6", "apt-checked")
        assert os.path.exists(stamp)
        # a failing update: its exit code, no further command, the stamp untouched
        os.unlink(stamp)
        open(os.path.join(T, "apt.fail"), "w").close()
        f = helper_req(exe, "apt\tcheck")
        assert f[-1] == ("OK", "100") and not os.path.exists(stamp) and \
            not any("phase:list" in p for s, p in f if s == "STA"), f
        os.unlink(os.path.join(T, "apt.fail"))
        # apt upgrade: never interactive (frontend, kept conffiles, stdin /dev/null), status lines, status file
        # removed at the end
        os.unlink(os.path.join(T, "apt.log"))
        f = helper_req(exe, "apt\tupgrade")
        log = rd(T, "apt.log").split("\n")
        assert log[0] == ("apt -q -y --with-new-pkgs -o APT::Status-Fd=3 -o DPkg::Lock::Timeout=60 "
                          "-o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold upgrade"), log
        assert log[1] == "apt done env noninteractive", log
        assert f[-1] == ("OK", "0") and [p for s, p in f if s == "STA"] == [
            "b6:phase:upgrade", "dlstatus:1:60.0000:Retrieving file 1 of 3",
            "pmstatus:libfoo1:20.0000:Unpacking libfoo1 (arm64)", "pmstatus:bar:80.0000:Configuring bar (all)",
            "b6:phase:rescue"], f                          # then the rescue system; its failure is not the upgrade's
        assert rd(T, "rescue.log") == "update\n" and ("OUT", "rescue: no network\n") in f, f
        status = os.path.join(T, "sys", "run", "b6-update.status")
        assert not os.path.exists(status)
        # the client goes away in the middle of an upgrade: it is finished all the same (a dpkg run is never cut
        # off), and its status file is there meanwhile
        os.unlink(os.path.join(T, "apt.log"))
        write(os.path.join(T, "apt.slow"), "0.4\n")
        a, b = socket.socketpair()
        hp = subprocess.Popen([exe], stdin=b.fileno(), stdout=b.fileno(),
                              env=dict(helper_env(), B6_HELPER_ANY_PEER="1"))
        b.close()
        a.sendall(b"apt\tupgrade\n")
        got = b""
        while b"dlstatus" not in got:
            d = a.recv(4096)
            assert d, got
            got += d
        a.close()
        time.sleep(0.5)
        assert rd(status).startswith("pmstatus:libfoo1:20"), rd(status)
        assert hp.wait(10) == 0
        assert rd(T, "apt.log").split("\n")[1] == "apt done env noninteractive", rd(T, "apt.log")
        assert not os.path.exists(status)
        os.unlink(os.path.join(T, "apt.slow"))
    finally:
        wpa.close()
    print("  helper: conf allowlist, wpa allowlist (no psk read, passphrase rules), country, apt ok")


class HelperServer:
    """systemd's Accept=yes socket for the helper: one helper process per connection"""

    def __init__(self, exe, path):
        self.exe, self.procs = exe, []
        if os.path.exists(path):
            os.unlink(path)
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.bind(path)
        self.s.listen(8)
        threading.Thread(target=self.loop, daemon=True).start()

    def loop(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            self.procs.append(subprocess.Popen([self.exe], stdin=c.fileno(), stdout=c.fileno(),
                                               env=dict(helper_env(), B6_HELPER_ANY_PEER="1")))
            c.close()

    def close(self):
        self.s.close()
        for p in self.procs:
            p.kill()


# ---------------------------------------------------------------- app

def run_app(page, script, lang="C.UTF-8", sock=None, timeout=120, size="1072x1384"):
    e = {"QT_QPA_PLATFORM": "offscreen", "LANG": lang, "B6_ICON_FONT": TT + "/icons.ttf", "B6_APPS": TT + "/apps",
         "EINKD_SOCK": sock or TT + "/none.sock", "B6_SETTINGS_SOCK": TT + "/helper.sock", "B6_SYS": TT + "/sys",
         "B6_SYSTEMCTL": TT + "/bin/systemctl", "B6_TIMEDATECTL": TT + "/bin/timedatectl",
         "B6_LOCALECTL": TT + "/bin/localectl", "B6_POWER_CONF": TT + "/etc/b6-power.conf",
         "B6_TIME_CONF": TT + "/etc/b6-time.conf", "B6_BATTLOG_FILE": TT + "/battery.log",
         "B6_HOME": TT + "/home", "B6_SD": TT + "/card", "B6_TIMESYNC_CLOCK": TT + "/battery.log", "B6_LIGHT": "/bin/true", "B6LIGHT_STATE": TT + "/light",
         "SETTINGS_SIZE": size, "SETTINGS_PAGE": page, "SETTINGS_SCRIPT": ";".join(script)}
    cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", SDK, "env",
           *["%s=%s" % kv for kv in e.items()], "/work/qt/build-amd64/settings/b6-settings"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    try:
        out = p.communicate(timeout=timeout)[0]
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        raise
    bad = [l for l in out.splitlines() if re.search(r"qrc:|TypeError|ReferenceError|script: no visible|Cannot", l)]
    assert p.returncode == 0 and not bad, (page, out)
    return out


def texts(name):
    return rd(T, name + ".txt").splitlines()


def calls():
    p = os.path.join(T, "calls")
    c = rd(p).splitlines() if os.path.exists(p) else []
    if os.path.exists(p):
        os.unlink(p)
    return c


def app(exe):
    write(os.path.join(T, "etc", "b6-power.conf"), "# power\nAUTO_SLEEP=10\nUSB_WAKE=yes\n")   # as before helper_unit
    srv = HelperServer(exe, os.path.join(T, "helper.sock"))
    wpa = FakeWpa(os.path.join(T, "wpa"))
    ein = E.Server(os.path.join(T, "einkd"), T)
    sock = TT + "/display.sock"
    try:
        out = run_app("Top", ["shot:%s/top.png" % TT, "texts:%s/top.txt" % TT], sock=sock)
        t = texts("top")
        assert t[0] == "Settings" and "HomeNet" in t and "System updates" in t and "Info" in t and "English" in t, t

        # WiFi: list, then a new WPA2/WPA3 network with a passphrase
        run_app("Top", ["obj:top-wifi", "wait1500", "shot:%s/wifi.png" % TT, "texts:%s/wifi.txt" % TT,
                        "obj:net-Cafe", "obj:password", "type:se cret!9", "obj:connect", "wait500",
                        "texts:%s/net.txt" % TT], sock=sock)
        t = texts("wifi")
        assert "Connected: HomeNet, 192.168.1.5" in t and t.index("HomeNet") < t.index("Cafe") < t.index("Open"), t
        assert "connected" in t and "open" in t and not any("\\x00" in x for x in t), t
        assert "Networks" in t and not any(x.startswith("Country") for x in t), t
        got = [g for g in wpa.got if g not in ("STATUS", "LIST_NETWORKS", "SCAN_RESULTS", "SCAN")]
        assert got == ["ADD_NETWORK", "SET_NETWORK 1 ssid 43616665", 'SET_NETWORK 1 psk "se cret!9"',
                       "SET_NETWORK 1 key_mgmt SAE WPA-PSK WPA-PSK-SHA256", "SET_NETWORK 1 ieee80211w 1",
                       "SELECT_NETWORK 1"], got
        assert "cret" not in out and "Connecting …" in texts("net"), texts("net")
        print("  WiFi: list (current first, hidden left out), new WPA2/WPA3 network: exact requests ok")

        def fact(t, label):
            return t[t.index(label) + 1]

        # header actions: scan (refresh icon), three dots -> Advanced settings: country, power save (stored through
        # the helper; the running WiFi session was started without it: restart)
        calls()
        n = len(wpa.got)
        run_app("Top", ["obj:top-wifi", "wait1500", "obj:action-scan", "wait300", "texts:%s/scan.txt" % TT, "obj:action-more", "wait500",
                        "texts:%s/adv.txt" % TT, "obj:power-save", "wait500", "obj:usb-net", "wait500", "texts:%s/adv2.txt" % TT,
                        "shot:%s/adv.png" % TT, "obj:country", "wait500", "texts:%s/country.txt" % TT], sock=sock)
        t = texts("adv")
        assert t[1] == "Advanced settings" and fact(t, "Country") == "DE (auto)", t
        assert "Network over USB" in t and rd(T, "usb.log").endswith("network\nnetwork on\nnetwork\n"), rd(T, "usb.log")
        assert "Power save" in t and "Experimental" not in t and "Networks" not in t, t
        assert "SCAN" in wpa.got[n:], wpa.got[n:]
        assert "Networks" in texts("scan") and "Scanning …" in texts("scan"), texts("scan")   # the scan tap stays on the page
        assert rd(T, "wifi.log").split("\n")[-4:-1] == ["args: country", "args: powersave", "args: powersave on"], rd(T, "wifi.log")
        c = calls()
        assert rd(T, "ps").strip() == "on" and [x for x in c if x.startswith("systemctl")] == ["systemctl restart b6-wifi.service"], c
        assert texts("country")[1] == "WiFi country" and "Automatic (time zone)" in texts("country"), texts("country")
        os.unlink(os.path.join(T, "ps"))
        rules = rd(REPO, "debian", "overlay", "etc", "polkit-1", "rules.d", "50-b6.rules")
        assert 'unit === "b6-wifi.service" && (verb === "start" || verb === "stop" || verb === "restart")' in rules
        print("  WiFi header actions, Advanced settings: country, power save (helper, WiFi restart) ok")

        # Network page: details of the connected network and of one in range
        run_app("Top", ["obj:top-wifi", "wait1500", "obj:net-HomeNet", "wait800", "texts:%s/net-cur.txt" % TT,
                        "shot:%s/net-cur.png" % TT, "back", "obj:net-Cafe", "wait800", "texts:%s/net-cafe.txt" % TT,
                        "shot:%s/net-cafe.png" % TT], sock=sock)
        t = texts("net-cur")

        assert t[2].startswith("Connected · secured"), t
        assert fact(t, "Signal") == "-65 dBm (70 %)" and fact(t, "Link speed") == "433 Mbit/s", t
        assert fact(t, "Channel") == "5 GHz · channel 60 · 5300 MHz · 80 MHz wide", t
        assert fact(t, "Standard") == "Wi-Fi 5" and fact(t, "Security") == "WPA2-PSK · CCMP", t
        assert fact(t, "IP address") == "192.168.1.5" and fact(t, "Gateway") == "192.168.1.1", t
        assert fact(t, "DNS") == "192.168.1.1, 9.9.9.9" and fact(t, "Access point") == "02:00:00:00:00:01", t
        assert fact(t, "This device") == "02:00:00:00:00:AA" and fact(t, "Country") == "DE", t
        t = texts("net-cafe")
        assert fact(t, "Signal") == "-70 dBm (60 %)" and fact(t, "Channel") == "5 GHz · channel 36 · 5180 MHz", t
        assert fact(t, "Security") == "WPA2 / WPA3" and fact(t, "Access points") == "2", t
        assert "Gateway" not in t and "Password" in t, t
        assert "SIGNAL_POLL" in wpa.got
        print("  Network page: details of the connected network (link, addresses, gateway, DNS) and of one in range ok")

        # Sleep and power: auto sleep 5 min, USB wake off
        run_app("Power", ["texts:%s/power.txt" % TT, "shot:%s/power.png" % TT, "obj:pill-5", "obj:switch-USB_WAKE",
                          "wait300"], sock=sock)
        t = texts("power")
        assert "Battery: 57 % (Discharging)" in t and any(x.startswith("Awake: ") and "per hour" in x for x in t[1:2] + t), t
        conf = rd(T, "etc", "b6-power.conf")
        assert "AUTO_SLEEP=5\n" in conf and "USB_WAKE=no\n" in conf, conf
        r = subprocess.run([os.path.join(T, "einkctl"), "idle"], env=ein.env, capture_output=True, text=True)
        assert r.stdout.strip().endswith("5"), r.stdout
        print("  Sleep and power: battery, use per hour, auto sleep (file + einkd), wake switch ok")

        # Soft keys: key 2 -> KOReader contents
        run_app("Keys", ["obj:key-2", "shot:%s/keychoice.png" % TT, "obj:action-ko:toc", "texts:%s/keys.txt" % TT],
                sock=sock)
        assert "2=ko:toc" in rd(T, "b6-keys.conf"), rd(T, "b6-keys.conf")
        assert "Contents" in texts("keys"), texts("keys")
        # Display: default mode Comic; the sleep screen has its own page
        run_app("Display", ["obj:pill-comic", "wait300", "shot:%s/display.png" % TT, "obj:nav-sleep-screen",
                            "texts:%s/display.txt" % TT], sock=sock)
        r = subprocess.run([os.path.join(T, "einkctl"), "profile"], env=ein.env, capture_output=True, text=True)
        assert "comic" in r.stdout, r.stdout
        t = texts("display")
        assert "Sleep screen" in t and "16 greys" in t and "As the app" in t and "After waking" in t, t
        # Sleep screen: quality "As the app"; own sleep screen on (the test server starts with "keep": the blur
        # choice appears with it), blur Strong, last page at once (einkd stores them)
        run_app("SleepScreen", ["obj:pill-app", "obj:switch-sleep-dim", "wait300", "obj:pill-4",
                                "obj:switch-wake-page", "wait300", "obj:part-next", "obj:pill-always", "wait300", "obj:switch-clock-dots", "wait300", "shot:%s/clockdots.png" % TT, "obj:part-prev", "obj:switch-cover-frost", "wait300",
                                "shot:%s/sleepscreen.png" % TT,
                                "texts:%s/sleepscreen.txt" % TT], sock=sock)
        r = subprocess.run([os.path.join(T, "einkctl"), "sleep-mode"], env=ein.env, capture_output=True, text=True)
        assert r.stdout.strip() == "app", r.stdout
        r = subprocess.run([os.path.join(T, "einkctl"), "sleep-screen"], env=ein.env, capture_output=True, text=True)
        assert r.stdout.strip() == "screen=dim blur=4 wake=page clock=always cover=frost digits=dots", r.stdout
        t = texts("sleepscreen")
        assert "Blur and fade the screen" in t and "Show the last page at once" in t and "Strong" in t, t
        assert "Clock on the sleep screen" in t and "While charging" in t and any("considerably more battery" in x for x in t), t
        # higher than the window: shown in parts, every entry whole on one of them; the later options work there
        run_app("SleepScreen", ["wait300", "shot:%s/part1.png" % TT, "obj:part-next", "shot:%s/part2.png" % TT,
                                "obj:pill-off", "wait300", "obj:part-prev", "obj:pill-gc16", "wait300"], sock=sock)
        r = subprocess.run([os.path.join(T, "einkctl"), "sleep-screen"], env=ein.env, capture_output=True, text=True)
        assert "clock=off" in r.stdout, r.stdout
        r = subprocess.run([os.path.join(T, "einkctl"), "sleep-mode"], env=ein.env, capture_output=True, text=True)
        assert r.stdout.strip() == "gc16", r.stdout
        # rotated reader, German
        run_app("SleepScreen", ["wait300", "shot:%s/land1.png" % TT, "obj:part-next", "shot:%s/land2.png" % TT,
                                "obj:part-next", "shot:%s/land3.png" % TT], sock=sock, size="1448x1008", lang="de_DE.UTF-8")
        for p in ("Top", "Display", "Power"):
            run_app(p, ["wait300", "shot:%s/land-%s.png" % (TT, p)], sock=sock, size="1448x1008")
        print("  soft keys and display mode through einkd ok")

        # Date and time: zone Europe/Paris, network time off; language German
        calls()
        run_app("Time", ["texts:%s/time.txt" % TT, "shot:%s/time.png" % TT, "obj:zone", "obj:zone-Europe",
                         "shot:%s/zones.png" % TT, "obj:zone-Amsterdam", "wait500", "obj:ntp", "wait500"], sock=sock)
        assert "Europe/Berlin" in texts("time") and any(x.startswith("Synchronized") for x in texts("time")), texts("time")
        c = calls()
        assert "timedatectl set-timezone Europe/Amsterdam" in c and "timedatectl set-ntp false" in c, c
        run_app("Language", ["obj:lang-de", "wait800"], sock=sock)
        c = calls()
        assert c == ["localectl set-locale LANG=de_DE.UTF-8",
                     "systemctl restart b6-system.service b6-launcher.service",
                     "systemctl restart --no-block b6-settings.service"], c
        print("  time zone, network time, language: timedatectl/localectl/systemctl calls ok")

        # Info
        run_app("Info", ["texts:%s/info.txt" % TT, "shot:%s/info.png" % TT], sock=sock)
        t = texts("info")
        assert "7.3.8-b6" in t and "13.3" in t and "Check for updates" not in t, t
        assert fact(t, "System version") == "1.2.1" and not any("2026-12-12" in x for x in t), t   # not the image's
        # Storage: books, KOReader, the rest, system; a link in the books folder is not followed; then with an SD card
        for f, n in (("Books/a.epub", 30), ("Books/b.pdf", 12), (".config/koreader/x", 5), (".cache/y", 3)):
            write(os.path.join(T, "home", f), "")
            with open(os.path.join(T, "home", f), "wb") as h:
                h.write(os.urandom(n * 1000000))
        os.makedirs(os.path.join(T, "card"), exist_ok=True)
        os.symlink("/usr", os.path.join(T, "home", "Books", "SD card"))
        write(os.path.join(T, "sys", "proc", "mounts"), "/dev/root / ext4 rw 0 0\n")
        run_app("Storage", ["wait800", "texts:%s/sto.txt" % TT], sock=sock)
        t = texts("sto")
        assert t[t.index("Books") + 1] == "42 MB" and t[t.index("KOReader: settings and add-ons") + 1] == "5.0 MB", t
        assert t[t.index("Other files and app data") + 1] == "3.0 MB" and "No card in the reader." in t, t
        write(os.path.join(T, "sys", "proc", "mounts"), "/dev/mmcblk1p1 %s/card vfat rw 0 0\n" % TT)
        run_app("Storage", ["wait800", "texts:%s/sto.txt" % TT, "shot:%s/storage.png" % TT], sock=sock)
        t = texts("sto")
        assert "No card in the reader." not in t and sum(" free of " in x for x in t) == 2, t
        # Factory reset: asks twice; leaving or Cancel resets nothing; a low battery is told and nothing can be tapped
        flog = os.path.join(T, "factory.log")
        run_app("Top", ["obj:top-factory", "wait500", "shot:%s/factory1.png" % TT, "obj:factory-ask", "wait300",
                        "shot:%s/factory2.png" % TT, "obj:factory-cancel", "obj:factory-ask", "back", "obj:top-factory", "wait500",
                        "texts:%s/fac.txt" % TT], sock=sock)
        t = texts("fac")
        assert rd(flog).split() == ["check", "check"] and "Reset the reader …" in t and "Erase everything" not in t, t
        assert any("2026-12-26 v9 debian" in x for x in t), t
        run_app("Factory", ["wait500", "obj:factory-ask", "obj:factory-erase", "wait500", "texts:%s/fac.txt" % TT], sock=sock)
        assert rd(flog).split()[2:] == ["check", "request"] and any(x.startswith("Preparing the reset") for x in texts("fac"))
        write(os.path.join(T, "factory.low"), "")
        run_app("Factory", ["wait500", "obj:factory-ask", "wait300", "texts:%s/fac.txt" % TT], sock=sock)
        t = texts("fac")
        assert any("battery is too low" in x for x in t) and "Erase everything" not in t and rd(flog).split()[4:] == ["check"], t
        os.unlink(os.path.join(T, "factory.low"))
        run_app("Factory", ["wait500", "obj:factory-ask", "wait300", "shot:%s/factory-de.png" % TT], sock=sock, lang="de_DE.UTF-8")
        run_app("Storage", ["wait800", "shot:%s/storage-de.png" % TT], sock=sock, lang="de_DE.UTF-8")
        run_app("Top", ["wait300", "shot:%s/top.png" % TT, "texts:%s/topall.txt" % TT], sock=sock)
        print("  Storage; Factory reset: two steps, cancel, low battery ok")
        # Rescue system: Settings is its home screen there; Start normal system only with a main system that can start
        mark, rlog = os.path.join(T, "sys", "etc", "b6-rescue"), os.path.join(T, "rescue.log")
        for f in (rlog,):
            if os.path.exists(f): os.unlink(f)
        write(mark, "minimal\n")
        write(os.path.join(T, "rescue.state"), "main ok\nwhy failed\n")
        calls()
        run_app("", ["wait500", "texts:%s/res.txt" % TT, "shot:%s/rescue.png" % TT, "obj:rescue-wifi", "wait800",
                     "texts:%s/res2.txt" % TT, "back", "obj:rescue-off", "obj:rescue-start", "wait500", "texts:%s/res3.txt" % TT], sock=sock)
        t = texts("res")
        assert t[0] == "Rescue system" and any("did not start twice" in x for x in t) and "Start normal system" in t, t
        assert "System updates" not in t and "HomeNet" in t and "Networks" in texts("res2") and "Restarting …" in texts("res3"), t
        assert rd(rlog).split()[0] == "status" and rd(rlog).split()[-1] == "start", rd(rlog)
        assert "systemctl start --no-block b6-power@shutdown.service" in calls()
        # up before the helper answers: "Checking", never "Not possible"; the answer comes with a later try
        write(os.path.join(T, "rescue.state"), "")
        th = threading.Timer(6, lambda: write(os.path.join(T, "rescue.state"), "main ok\nwhy requested\n"))
        th.start()
        run_app("", ["wait500", "texts:%s/res.txt" % TT, "wait9000", "texts:%s/res2.txt" % TT], sock=sock)
        th.join()
        t, t2 = texts("res"), texts("res2")
        assert "Checking the normal system …" in t and "Not possible" not in t and not any("erases" in x for x in t), t
        assert any("on request" in x for x in t2) and any("still there" in x for x in t2), t2
        write(os.path.join(T, "rescue.state"), "main broken\nwhy broken\n")
        os.unlink(rlog)
        run_app("", ["wait500", "obj:rescue-start", "wait300", "texts:%s/res.txt" % TT, "shot:%s/rescue-de.png" % TT,
                     "obj:rescue-factory", "wait500", "texts:%s/res2.txt" % TT], sock=sock, lang="de_DE.UTF-8")
        assert "start" not in rd(rlog).split() and "Nicht möglich" in texts("res") and texts("res")[0] == "Rettungssystem", texts("res")
        assert "Reader zurücksetzen …" in texts("res2"), texts("res2")
        os.unlink(mark)
        print("  rescue system: home screen, start, switch off, damaged main system, German ok")
        # System updates: not checked; check → 3 packages with versions and sizes, no apt output on the page;
        # install (slow fake) → progress bar and stage, then "Updates installed"; Details shows apt's output
        write(os.path.join(T, "apt.slow"), "1.2\n")
        if os.path.exists(os.path.join(T, "apt.log")):
            os.unlink(os.path.join(T, "apt.log"))
        run_app("Top", ["obj:top-update", "texts:%s/upd0.txt" % TT, "obj:check", "wait1500", "texts:%s/upd1.txt" % TT,
                        "shot:%s/upd1.png" % TT, "obj:install", "wait1800", "texts:%s/upd2.txt" % TT,
                        "shot:%s/upd2.png" % TT, "wait2900", "texts:%s/upd3.txt" % TT, "shot:%s/upd3.png" % TT,
                        "obj:details", "texts:%s/upd4.txt" % TT, "shot:%s/upd4.png" % TT, "back",
                        "texts:%s/upd5.txt" % TT], sock=sock)
        t = texts("upd0")
        assert "Not checked yet" in t and "Check for updates" in t and "Install" not in t and "Details" not in t, t
        t = texts("upd1")
        assert "3 updates available" in t and "Install" in t, t
        # the clock format of Date and time: 12 h here (set by the helper test above)
        assert rd(T, "etc", "b6-time.conf") == "CLOCK_FORMAT=12\n"
        assert any(re.fullmatch(r"Download: 2\.5 MB · Last check: today, \d?\d:\d\d [AP]M", x) for x in t), t
        assert t[t.index("libfoo1") + 1:t.index("libfoo1") + 3] == ["1.0 → 1.1", "2.5 MB"], t
        assert t[t.index("bar") + 1:t.index("bar") + 3] == ["1:2 → 1:3~rc1", "40 kB"], t
        assert t.index("bar") < t.index("libfoo1") < t.index("libnew2"), t                    # by name
        assert t[t.index("libnew2") + 1:t.index("libnew2") + 3] == ["new: 0.5", "1 kB"], t
        assert not any("Hit:" in x or "deb.example" in x for x in t), t                      # no terminal output
        t = texts("upd2")
        assert "Installing updates …" in t and "Keep the reader switched on." in t, t
        assert "Installing libfoo1 …" in t and "44 %" in t and "Install" not in t, t
        t = texts("upd3")
        assert "Updates installed" in t and "libfoo1" in t and not any("Setting up" in x for x in t), t
        t = texts("upd4")
        assert any("Setting up bar (3) ..." in x for x in t) and "Packages" in t and "libfoo1" not in t, t
        assert "System updates" in texts("upd5")
        log = rd(T, "apt.log").split("\n")
        assert log[2].endswith("--force-confold upgrade") and log[3] == "apt done env noninteractive", log
        # a failed check: the error line and apt's output are shown
        open(os.path.join(T, "apt.fail"), "w").close()
        run_app("Update", ["obj:check", "wait1500", "texts:%s/upd6.txt" % TT, "shot:%s/upd6.png" % TT], sock=sock)
        os.unlink(os.path.join(T, "apt.fail"))
        t = texts("upd6")
        assert "The check failed" in t and any(x.startswith("E: Failed to fetch") for x in t), t
        assert "Packages" in t, t
        assert any(x.startswith("Last successful check: today") for x in t), t
        # a new start of the app: the time of the last check is the headline
        run_app("Update", ["texts:%s/upd8.txt" % TT, "shot:%s/upd8.png" % TT], sock=sock)
        t = texts("upd8")
        assert any(x.startswith("Last check: today") for x in t) and "Not checked yet" not in t, t
        # no WiFi: said at once, apt is not started; the USB network's route counts only while its interface has a carrier
        route = os.path.join(T, "sys", "proc", "net", "route")
        carrier = os.path.join(T, "sys", "sys", "class", "net", "usbnet0", "carrier")
        routes = rd(route)
        n = len(rd(T, "apt.log"))
        write(route, "".join(l + "\n" for l in routes.splitlines() if not l.startswith("wlan0")))
        write(carrier, "0\n")
        run_app("Update", ["obj:check", "texts:%s/upd9.txt" % TT, "shot:%s/upd9.png" % TT, "obj:wifi",
                           "texts:%s/upd10.txt" % TT], sock=sock)
        t = texts("upd9")
        assert "No network connection" in t and "Connect to WiFi, then check again." in t and "WiFi" in t, t
        assert "Networks" in texts("upd10") and len(rd(T, "apt.log")) == n, texts("upd10")
        write(carrier, "1\n")
        run_app("Update", ["obj:check", "wait1500", "texts:%s/upd11.txt" % TT], sock=sock)
        assert "3 updates available" in texts("upd11"), texts("upd11")
        write(route, routes)
        # an upgrade still running for an app that is gone (the helper's status file): shown when the page opens
        write(os.path.join(T, "sys", "run", "b6-update.status"), "pmstatus:libfoo1:50.0000:Unpacking libfoo1 (arm64)\n")
        run_app("Update", ["texts:%s/upd7.txt" % TT], sock=sock)
        os.unlink(os.path.join(T, "sys", "run", "b6-update.status"))
        t = texts("upd7")
        assert "Installing updates …" in t and "Installing libfoo1 …" in t and "50 %" in t, t
        os.unlink(os.path.join(T, "apt.slow"))
        print("  Info; System updates: check (packages, versions, sizes), install with progress, details, failure, "
              "running upgrade ok")

        # German
        run_app("Top", ["texts:%s/top-de.txt" % TT, "shot:%s/top-de.png" % TT], lang="de_DE.UTF-8", sock=sock)
        t = texts("top-de")
        assert t[0] == "Einstellungen" and "Ruhezustand und Energie" in t, t
        print("  German ok")
    finally:
        srv.close()
        wpa.close()
        ein.stop()


static()
if os.path.exists(os.path.join(SDK, "usr", "bin", "cmake")) and \
        os.path.exists(os.path.join(MAT, "MaterialSymbolsRounded.ttf")):
    r = subprocess.run([os.path.join(REPO, "qt", "build.sh"), "amd64"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout[-3000:] + r.stderr[-2000:]
    setup()
    E.cc(os.path.join(T, "einkd"), "einkd.c")
    E.cc(os.path.join(T, "einkctl"), "einkctl.c")
    exe = helper_bin()
    helper_unit(exe)
    app(exe)
else:
    print("  (SDK or icon font missing: static checks only)")
print("qt settings self-test OK")
