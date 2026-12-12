#!/usr/bin/env python3
"""Self-test for b6-system (qt/system, docs/system-app.md Q2: status bar).

Static: icon code points in Icons.qml exist in the Material Symbols codepoints file (when fetched), the battery
icon mapping, no animations, the bar's einkd properties. Live (amd64 SDK + qt/fetch-icons.sh): host einkd (fake
panel) + b6-system in the SDK on a fake /sys (B6_SYS) and app list: bar drawn (2 px line, clock, battery icon),
WiFi up -> icon appears, charging -> a different glyph (icons render as glyphs, not one placeholder box), focus of
the client "koreader" -> title from the app list, CLOCK_FORMAT=12 -> longer clock, and only the bar redraws."""
import importlib.util
import os
import re
import shutil
import signal
import subprocess
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("test_einkd", os.path.join(HERE, "test_einkd.py"))
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)
W, BAR = E.W, E.BAR
SYS = os.path.join(REPO, "qt", "system")
MAT = os.path.join(REPO, "work", "src", "fonts", "material")


def rd(*p):
    with open(os.path.join(*p)) as f:
        return f.read()


def battery_icon(cap, charging):          # same rule as Icons.battery()
    if charging: return "bolt"
    if cap < 0: return ""
    if cap < 5: return "alert"
    if cap >= 95: return "full"
    return "bar%d" % (min(5, cap * 6 // 95) + 1)


def static():
    icons = rd(SYS, "Icons.qml")
    cps = dict(re.findall(r'readonly property string (\w+): "\\u([0-9a-f]{4})"', icons))
    bars = re.findall(r'\\u([0-9a-f]{4})', icons.split("batteryBars:")[1].split("]")[0])
    assert len(cps) >= 5 and len(bars) == 6
    cpf = os.path.join(MAT, "MaterialSymbolsRounded.codepoints")
    if os.path.exists(cpf):
        table = {}
        for line in open(cpf):
            n, c = line.split()
            table.setdefault(n, c)
        want = {"wifi": "wifi", "usb": "usb", "batteryFull": "battery_android_frame_full",
                "batteryBolt": "battery_android_frame_bolt", "batteryAlert": "battery_android_frame_alert"}
        for k, n in want.items():
            assert cps[k] == table[n], (k, cps[k], table[n])
        assert bars == [table["battery_android_frame_%d" % i] for i in range(1, 7)], bars
    assert [battery_icon(c, False) for c in (-1, 0, 4, 5, 15, 16, 47, 48, 94, 95, 100)] == \
        ["", "alert", "alert", "bar1", "bar1", "bar2", "bar3", "bar4", "bar6", "full", "full"]
    for f in os.listdir(SYS):
        if f.endswith(".qml"):
            assert not re.search(r"\b(Behavior|NumberAnimation|PropertyAnimation|Transition)\b", rd(SYS, f)), f
    bar = rd(SYS, "StatusBar.qml")
    assert 'b6Role: "statusbar"' in bar and "property string b6FocusName" in bar
    st = rd(SYS, "systemstate.cpp")
    assert "TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET" in st and "NETLINK_KOBJECT_UEVENT" in st
    assert "QSocketNotifier::Exception" in st                  # udc state via sysfs_notify
    sh = rd(REPO, "qt", "fetch-icons.sh")
    assert re.search(r"COMMIT=[0-9a-f]{40}", sh) and sh.count("sha256sum -c") >= 2


def write(root, path, text):
    p = os.path.join(root, path.lstrip("/"))
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p + ".tmp", "w") as f:
        f.write(text + "\n")
    os.replace(p + ".tmp", p)


def live(sdk):
    tmp = os.path.join(REPO, "work", "qt", "t2")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    fs = os.path.join(tmp, "sys")
    write(fs, "/sys/class/power_supply/battery/capacity", "50")
    write(fs, "/sys/class/power_supply/battery/status", "Discharging")
    write(fs, "/sys/class/net/wlan0/operstate", "down")
    write(fs, "/sys/class/udc/musb-hdrc.3.auto/state", "not attached")
    write(tmp, "/apps/10-koreader.app", "name=KOReader\nclient=koreader")
    write(tmp, "/b6-time.conf", "CLOCK_FORMAT=24")
    shutil.copy(os.path.join(MAT, "MaterialSymbolsRounded.ttf"), os.path.join(tmp, "icons.ttf"))
    exe = os.path.join(tmp, "einkd")
    E.cc(exe, "einkd.c")
    srv = E.Server(exe, tmp, shm_dir="/dev/shm")
    t = "/work/qt/t2"
    cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", sdk, "env", "QT_QPA_PLATFORM=einkd",
           "QT_PLUGIN_PATH=/work/qt/build-amd64/plugins", "EINKD_SOCK=%s/display.sock" % t, "LANG=C.UTF-8",
           "B6_SYS=%s/sys" % t, "B6_APPS=%s/apps" % t, "B6_TIME_CONF=%s/b6-time.conf" % t, "B6_POLL_MS=300",
           "B6_ICON_FONT=%s/icons.ttf" % t, "/work/qt/build-amd64/system/b6-system"]
    app = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)

    def bar():
        return srv.screen()[:BAR * W]

    def dark(img, x0, x1, y0=0, y1=BAR - 4):
        return sum(1 for y in range(y0, y1) for x in range(x0, x1) if img[y * W + x] < 128)

    def settle():
        srv.drain(0.8)
        return bar()

    try:
        srv.update(timeout=20)
        b0 = settle()
        assert all(b0[(BAR - 1) * W + x] == 0 and b0[(BAR - 2) * W + x] == 0 for x in range(0, W, 37)), "line"
        assert dark(b0, 30, 200) > 200, "no clock"
        right0 = dark(b0, 700, W)
        assert right0 > 200, "no battery icon / percent"
        assert dark(b0, 300, 770) == 0, "title without a focused app"
        write(fs, "/sys/class/net/wlan0/operstate", "up")
        b1 = settle()
        assert dark(b1, 700, W) > right0 + 100, "WiFi icon missing"
        write(fs, "/sys/class/power_supply/battery/status", "Charging")
        b2 = settle()
        assert b2[:BAR * W] != b1[:BAR * W], "charging glyph equals the plain battery glyph"
        cl = E.Client(srv.sock, E.APP, name="koreader")
        b3 = settle()
        assert dark(b3, 330, 740) > 100, "no title for koreader"
        c24 = dark(b3, 0, 330)
        write(tmp, "/b6-time.conf", "CLOCK_FORMAT=12")
        b4 = settle()
        assert dark(b4, 0, 330) > c24 + 50, "12 h clock not longer"
        assert dark(b4, 330, 740) == dark(b3, 330, 740), ("title changed", dark(b3, 330, 740), dark(b4, 330, 740))
        cl.s.close()
        with open(os.path.join(tmp, "bar.pgm"), "wb") as f:
            f.write(b"P5 %d %d 255\n" % (W, BAR) + b4)
    finally:
        os.killpg(app.pid, signal.SIGKILL)         # the app runs inside unshare's namespaces
        out = app.communicate(timeout=10)[0]
        srv.stop()
    assert "icon font missing" not in out and "qeinkd:" not in out, out
    print("  status bar on host einkd ok")


static()
sdk = os.path.join(REPO, "work", "qt", "sdk-amd64")
if os.path.exists(os.path.join(sdk, "usr", "bin", "cmake")) and \
        os.path.exists(os.path.join(MAT, "MaterialSymbolsRounded.ttf")):
    r = subprocess.run([os.path.join(REPO, "qt", "build.sh"), "amd64"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout[-3000:] + r.stderr[-2000:]
    live(sdk)
else:
    print("  (no amd64 SDK or icon font: live test skipped)")
print("qt system self-test OK")
