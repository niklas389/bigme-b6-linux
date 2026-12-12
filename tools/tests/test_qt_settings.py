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
  language go to timedatectl/localectl/systemctl as polkit-checked calls; the update check shows the count; German
  strings under de_DE."""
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
                "chevronLeft": "chevron_left", "lock": "lock", "check": "check", "systemUpdate": "system_update"}
        for k, n in want.items():
            assert cps[k] == table[n], (k, cps[k], table[n])
        bars = re.findall(r'\\u([0-9a-f]{4})', icons.split("wifiBars:")[1].split("]")[0])
        assert bars == [table[n] for n in ("signal_wifi_0_bar", "network_wifi_1_bar", "network_wifi_2_bar",
                                          "network_wifi_3_bar", "signal_wifi_4_bar")], bars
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
            return "wpa_state=COMPLETED\nid=0\nssid=HomeNet\nip_address=192.168.1.5\n"
        if cmd == "LIST_NETWORKS":
            return "network id / ssid / bssid / flags\n0\tHomeNet\tany\t[CURRENT]\n"
        if cmd == "SCAN_RESULTS":
            return ("bssid / frequency / signal level / flags / ssid\n"
                    "02:00:00:00:00:01\t2412\t-50\t[WPA2-PSK-CCMP][ESS]\tHomeNet\n"
                    "02:00:00:00:00:02\t5180\t-70\t[WPA2-PSK+SAE-CCMP][ESS]\tCafe\n"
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
                B6_WIFI_CMD=os.path.join(T, "hostbin", "b6-wifi"), B6_APT=os.path.join(T, "hostbin", "apt-get"))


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
          '#!/bin/sh\necho "args: $*" >> %s/wifi.log\necho "country: DE (automatic)"\n' % T, 0o755)
    write(os.path.join(T, "hostbin", "apt-get"),
          '#!/bin/sh\necho "apt $*" >> %s/apt.log\ncase "$*" in *" -s "*|*"-s upgrade"*) '
          'echo "Inst libfoo1 [1.0] (1.1 Debian:13.3)"; echo "Inst bar [2] (3 Debian:13.3)"; '
          'echo "2 upgraded, 0 newly installed, 0 to remove and 0 not upgraded.";; *) echo "Hit:1 trixie";; esac\n' % T,
          0o755)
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
        f = helper_req(exe, "apt\tcheck", "apt\tinstall\tfoo")
        assert f[-1] == ("ERR", "not allowed") and ("OK", "0") in f and any("2 upgraded" in p for s, p in f if s == "OUT"), f
        assert rd(T, "apt.log").split("\n")[:2] == ["apt -q update", "apt -q -s upgrade"]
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

def run_app(page, script, lang="C.UTF-8", sock=None, timeout=120):
    e = {"QT_QPA_PLATFORM": "offscreen", "LANG": lang, "B6_ICON_FONT": TT + "/icons.ttf", "B6_APPS": TT + "/apps",
         "EINKD_SOCK": sock or TT + "/none.sock", "B6_SETTINGS_SOCK": TT + "/helper.sock", "B6_SYS": TT + "/sys",
         "B6_SYSTEMCTL": TT + "/bin/systemctl", "B6_TIMEDATECTL": TT + "/bin/timedatectl",
         "B6_LOCALECTL": TT + "/bin/localectl", "B6_POWER_CONF": TT + "/etc/b6-power.conf",
         "B6_TIME_CONF": TT + "/etc/b6-time.conf", "B6_BATTLOG_FILE": TT + "/battery.log",
         "B6_TIMESYNC_CLOCK": TT + "/battery.log", "B6_LIGHT": "/bin/true", "B6LIGHT_STATE": TT + "/light",
         "SETTINGS_PAGE": page, "SETTINGS_SCRIPT": ";".join(script)}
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
        assert t[0] == "Settings" and "HomeNet" in t and "Info and updates" in t and "English" in t, t

        # WiFi: list, then a new WPA2/WPA3 network with a passphrase
        run_app("Top", ["obj:top-wifi", "wait1500", "shot:%s/wifi.png" % TT, "texts:%s/wifi.txt" % TT,
                        "obj:net-Cafe", "obj:password", "type:se cret!9", "obj:connect", "wait500",
                        "texts:%s/net.txt" % TT], sock=sock)
        t = texts("wifi")
        assert "Connected: HomeNet, 192.168.1.5" in t and t.index("HomeNet") < t.index("Cafe") < t.index("Open"), t
        assert "connected" in t and "open" in t and not any("\\x00" in x for x in t), t
        assert "Country: DE (auto)" in t, t
        got = [g for g in wpa.got if g not in ("STATUS", "LIST_NETWORKS", "SCAN_RESULTS", "SCAN")]
        assert got == ["ADD_NETWORK", "SET_NETWORK 1 ssid 43616665", 'SET_NETWORK 1 psk "se cret!9"',
                       "SET_NETWORK 1 key_mgmt SAE WPA-PSK WPA-PSK-SHA256", "SET_NETWORK 1 ieee80211w 1",
                       "SELECT_NETWORK 1"], got
        assert "cret" not in out and "Connecting …" in texts("net"), texts("net")
        print("  WiFi: list (current first, hidden left out), new WPA2/WPA3 network: exact requests ok")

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
        # Display: default mode Comic
        run_app("Display", ["shot:%s/display.png" % TT, "obj:pill-comic"], sock=sock)
        r = subprocess.run([os.path.join(T, "einkctl"), "profile"], env=ein.env, capture_output=True, text=True)
        assert "comic" in r.stdout, r.stdout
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

        # Info and updates
        run_app("Info", ["obj:check", "wait1500", "texts:%s/info.txt" % TT, "shot:%s/info.png" % TT], sock=sock)
        t = texts("info")
        assert "7.3.8-b6" in t and "13.3" in t and "Install 2 update(s)" in t and "libfoo1, bar" in t, t
        print("  info and update check ok")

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
