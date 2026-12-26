#!/usr/bin/env python3
"""Self-test for Settings -> Bluetooth (qt/settings/bluetooth.*, docs/bluetooth.md) against a stand-in for BlueZ
(fake_bluez.py) on a private D-Bus: list, search, pairing without a code (the failed first connection is repeated),
with a code to type and cancel, with a code to compare (No), remove, off. Static checks always; the rest needs the
amd64 SDK, the icon font, dbus-daemon and Python's dbus/gi modules. B6_NO_BUILD=1: use the existing build."""
import os
import re
import shutil
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_einkd as E  # noqa: E402
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SDK = os.path.join(REPO, "work", "qt", "sdk-amd64")
FONT = os.path.join(REPO, "work", "src", "fonts", "material", "MaterialSymbolsRounded.ttf")
T, TT = os.path.join(REPO, "work", "qt", "t-bt"), "/work/qt/t-bt"


def rd(*p):
    with open(os.path.join(*p)) as f:
        return f.read()


def static():
    c = rd(REPO, "qt", "settings", "bluetooth.cpp")
    assert "setAutoStartService(false)" in c and '"DisplayYesNo"' in c
    assert re.search(r'"Pairable", true', c) and len(re.findall(r'"Pairable", false', c)) == 2
    assert "Discoverable" not in c                                  # the reader never offers itself
    rules = rd(REPO, "debian", "overlay", "etc", "polkit-1", "rules.d", "50-b6.rules")
    assert 'unit === "b6-bluetooth.service" && (verb === "start" || verb === "stop" || verb === "restart")' in rules
    icons = rd(REPO, "qt", "common", "Icons.qml")
    cpf = FONT.replace(".ttf", ".codepoints")
    if os.path.exists(cpf):
        table = dict(reversed([l.split() for l in open(cpf)]))
        cps = dict(re.findall(r'readonly property string (\w+): "\\u([0-9a-f]{4})"', icons))
        for k, n in {"bluetooth": "bluetooth", "bluetoothConnected": "bluetooth_connected",
                     "bluetoothOff": "bluetooth_disabled", "headphones": "headphones", "mouse": "mouse",
                     "gamepad": "gamepad", "smartphone": "smartphone", "computer": "computer"}.items():
            assert cps[k] == table[n], (k, cps[k], table[n])
    for app in ("settings", "system"):                              # no untranslated text
        ts = rd(REPO, "qt", app, "i18n", "b6-%s_de.ts" % app)
        assert "unfinished" not in ts and "<source>Bluetooth</source>" in ts, app
    de = rd(REPO, "qt", "settings", "i18n", "b6-settings_de.ts")
    for f in ("qml/BluetoothPage.qml", "qml/BluetoothDevicePage.qml", "bluetooth.cpp"):
        for s in re.findall(r'\btr\("([^"]+)"\)|qsTr\("([^"]+)"\)', rd(REPO, "qt", "settings", f)):
            assert "<source>%s</source>" % (s[0] or s[1]) in de, (f, s)


PROCS = []                                       # everything started here; stopped at the end in any case


def start(cmd, **kw):
    PROCS.append(subprocess.Popen(cmd, start_new_session=True, **kw))
    return PROCS[-1]


def stop_all():
    for p in reversed(PROCS):
        if p.poll() is None: os.killpg(p.pid, signal.SIGKILL)
        p.wait()


class Case:
    """own directory, bus and fake BlueZ per case: the cases run side by side"""
    def __init__(self, name, page, script, lang="C.UTF-8", args=(), sock=None):
        self.d, self.t = os.path.join(T, name), TT + "/" + name
        os.makedirs(self.d + "/sys/sys/class/bluetooth/hci0")
        with open(self.d + "/systemctl", "w") as f:
            f.write('#!/bin/sh\necho "$*" >> %s/calls\n[ "$1" = stop ] && rm -rf %s/sys/sys/class/bluetooth/hci0\n'
                    'exit 0\n' % (self.t, self.t))
        os.chmod(self.d + "/systemctl", 0o755)
        # the app runs in a user namespace (other uid): no EXTERNAL login there
        with open(self.d + "/bus.conf", "w") as f:
            f.write('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN" '
                    '"http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd"><busconfig><type>session</type>'
                    '<listen>unix:path=%s/bus</listen><auth>ANONYMOUS</auth><allow_anonymous/><policy context="default">'
                    '<allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>'
                    % self.d)
        start(["dbus-daemon", "--nofork", "--config-file=" + self.d + "/bus.conf"])
        wait(lambda: os.path.exists(self.d + "/bus"), "bus")
        start([sys.executable, os.path.join(HERE, "fake_bluez.py"), "unix:path=" + self.d + "/bus",
               self.d + "/log", *args])
        wait(lambda: os.path.exists(self.d + "/log") and "ready" in rd(self.d, "log"), "fake BlueZ")
        env = {"QT_QPA_PLATFORM": "offscreen", "LANG": lang, "B6_ICON_FONT": TT + "/icons.ttf",
               "EINKD_SOCK": sock or self.t + "/none", "B6_SETTINGS_SOCK": self.t + "/none", "B6_SYS": self.t + "/sys",
               "B6_SYSTEMCTL": self.t + "/systemctl", "B6_BT_BUS": "unix:path=" + self.t + "/bus",
               "SETTINGS_PAGE": page, "SETTINGS_SCRIPT": ";".join(script).replace("@", self.t + "/")}
        self.app = start(["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", SDK, "env",
                                     *["%s=%s" % kv for kv in env.items()], "/work/qt/build-amd64/settings/b6-settings"],
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

    def finish(self):
        out = self.app.communicate(timeout=60)[0]
        bad = [l for l in out.splitlines() if re.search(r"qrc:|TypeError|ReferenceError|script: no visible|Cannot|QDBus|agent:", l)]
        assert self.app.returncode == 0 and not bad, out
        self.log = rd(self.d, "log").splitlines()

    def texts(self, n): return rd(self.d, n).splitlines()


def wait(cond, what):
    for _ in range(200):
        if cond(): return
        time.sleep(0.05)
    raise AssertionError("no " + what)


def order(log, *want):
    i = 0
    for w in want:
        assert w in log[i:], (w, log)
        i = log.index(w, i) + 1


def live():
    if not os.environ.get("B6_NO_BUILD"):
        r = subprocess.run([os.path.join(REPO, "qt", "build.sh"), "amd64"], capture_output=True, text=True)
        assert r.returncode == 0, r.stdout[-3000:] + r.stderr[-2000:]
    shutil.rmtree(T, ignore_errors=True)
    os.makedirs(T)
    shutil.copy(FONT, T + "/icons.ttf")
    w = "wait1800"
    os.makedirs(T + "/e")
    E.cc(T + "/e/einkd", "einkd.c")
    ein = E.Server(T + "/e/einkd", T + "/e")                        # for the key layout
    a = Case("plain", "Bluetooth", [w, "texts:@list", "shot:@list.png", "obj:action-search", w, "texts:@found", "shot:@found.png",
                                    "obj:bt-Air Keys", "wait800", "texts:@dev", "obj:bt-pair", w, "texts:@paired", "shot:@dev.png",
                                    "obj:bt-connect", w, "texts:@off", "obj:bt-remove", w, "texts:@after",
                                    "obj:bt-switch", "wait2200", "texts:@swoff"])
    b = Case("type", "Bluetooth", [w, "obj:action-search", w, "obj:bt-Code Keys", "wait800", "obj:bt-pair", w,
                                   "texts:@code", "shot:@code.png", "obj:bt-cancel", w, "texts:@cancel"])
    c = Case("compare", "Bluetooth", ["wait2600", "texts:@first", "obj:bt-Phone X", "wait800", "obj:bt-pair", w, "texts:@code",
                                      "shot:@code.png", "obj:bt-no", w, "texts:@no", "obj:bt-pair", w, "obj:bt-yes", w,
                                      "texts:@yes"], args=("nodev",))
    d = Case("german", "Top", ["obj:top-bluetooth", w, "texts:@de", "shot:@de.png", "obj:bt-Old Keys", w, "texts:@dev",
                               "obj:pill-de", "wait800", "shot:@dev.png"], lang="de_DE.UTF-8", sock=TT + "/e/display.sock")
    errors = []
    for x in (a, b, c, d):
        try:
            x.finish()
        except Exception as e:                                      # all processes end before the test fails
            errors.append(e)
    ein.stop()
    if errors: raise errors[0]

    t = a.texts("list")
    assert "Old Keys" in t and "connected · 80 %" in t and "Searching …" not in t, t
    t = a.texts("found")
    assert t.index("Old Keys") < t.index("Air Keys") < t.index("Code Keys") < t.index("Phone X"), t
    assert "Searching …" in t and not any("02:00" in x for x in t), t         # the nameless one is left out
    assert "Not paired" in a.texts("dev") and "Pair" in a.texts("dev"), a.texts("dev")
    assert "Connected" in a.texts("paired") and "Disconnect" in a.texts("paired"), a.texts("paired")
    order(a.log, "agent DisplayYesNo", "search", "search end", "set Pairable True", "pair Air Keys",
          "other device: org.bluez.Error.Rejected", "set Trusted True", "set Pairable False", "connect Air Keys",
          "connect Air Keys", "disconnect", "remove 10")
    assert "Paired, not connected" in a.texts("off"), a.texts("off")
    assert "Air Keys" not in a.texts("after") and "Old Keys" in a.texts("after"), a.texts("after")   # page closed
    assert "stop b6-bluetooth.service" in rd(a.d, "calls") and "Bluetooth is off." in a.texts("swoff"), a.texts("swoff")
    assert "Old Keys" not in a.texts("swoff")
    t = b.texts("code")
    assert "004711" in t and "Cancel" in t and "Type this code on the device, then press Enter:" in t, t
    order(b.log, "pair Code Keys", "cancel", "set Pairable False")
    assert "Pairing cancelled." in b.texts("cancel") and "004711" not in b.texts("cancel"), b.texts("cancel")
    t = c.texts("first")
    assert "Phone X" in t and "search" in c.log, t                            # nothing paired: searches at once
    assert "123456" in c.texts("code") and "Yes" in c.texts("code") and "No" in c.texts("code"), c.texts("code")
    assert "Pairing cancelled." in c.texts("no") and "Connected" in c.texts("yes"), (c.texts("no"), c.texts("yes"))
    order(c.log, "agent said org.bluez.Error.Rejected", "pair Phone X", "connect Phone X")
    assert not any("BAD" in l for x in (a, b, c) for l in x.log)
    assert "Tastenbelegung" in d.texts("dev") and "US (QWERTY)" in d.texts("dev"), d.texts("dev")
    assert "!keyboard\tde" in rd(T, "e", "policies"), rd(T, "e", "policies")
    t = d.texts("de")
    assert "Geräte" in t and any("verbunden" in x for x in t), t
    print("  Settings page against a stand-in BlueZ: list, search, pairing (no code, typed, compared), remove, off ok")


static()
try:
    import dbus                                                     # noqa: F401
    import gi                                                       # noqa: F401
    mods = shutil.which("dbus-daemon") is not None
except ImportError:
    mods = False
if mods and os.path.exists(os.path.join(SDK, "usr", "bin", "cmake")) and os.path.exists(FONT):
    try:
        live()
    finally:
        stop_all()
else:
    print("  (SDK, icon font, dbus-daemon or Python's dbus/gi missing: static checks only)")
print("qt bluetooth self-test OK")
