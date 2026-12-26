#!/usr/bin/env python3
"""Self-test for b6-system (qt/system, docs/system-app.md Q2: status bar).

Static: icon code points in Icons.qml exist in the Material Symbols codepoints file (when fetched), the battery
icon mapping, no animations, the bar's einkd properties. Live (amd64 SDK + qt/fetch-icons.sh): host einkd (fake
panel) + b6-system in the SDK on a fake /sys (B6_SYS) and app list: bar drawn (2 px line, clock, battery icon),
WiFi up -> icon appears, charging -> a different glyph (icons render as glyphs, not one placeholder box), focus of
the client "koreader" -> title from the app list, CLOCK_FORMAT=12 -> longer clock, and only the bar redraws.
Overlay (Q3, fake systemctl and b6light logging their calls): quick menu drawn when einkd opens it, WiFi toggle
-> start b6-wifi, USB -> flag + restart b6-usb, light icon and preset -> b6light, Advanced refresh -> waveform HD
in einkd's policy with the overlay still open, Back, refresh mode Magazine -> policy + overlay closed, power page
-> Fastboot needs a second tap -> b6-power@fastboot, Cancel closes."""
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
COMMON = os.path.join(REPO, "qt", "common")   # shared QML module B6Ui (Style, Icons, components)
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
    icons = rd(COMMON, "Icons.qml")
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
                "batteryBolt": "battery_android_frame_bolt", "batteryAlert": "battery_android_frame_alert",
                "wifiFault": "signal_wifi_bad"}
        for k, n in want.items():
            assert cps[k] == table[n], (k, cps[k], table[n])
        assert bars == [table["battery_android_frame_%d" % i] for i in range(1, 7)], bars
    # a notice opens the overlay only after its page has been drawn (else einkd shows the quick menu first)
    ovq = rd(REPO, "qt", "system", "Overlay.qml")
    assert ovq.count("Act.openOverlay()") == 1 and "onFrameSwapped: openNow()" in ovq
    assert ovq.count("else openDrawn()") == 2
    assert [battery_icon(c, False) for c in (-1, 0, 4, 5, 15, 16, 47, 48, 94, 95, 100)] == \
        ["", "alert", "alert", "bar1", "bar1", "bar2", "bar3", "bar4", "bar6", "full", "full"]
    for d in (SYS, COMMON):
        for f in os.listdir(d):
            if f.endswith(".qml"):
                assert not re.search(r"\b(Behavior|NumberAnimation|PropertyAnimation|Transition)\b", rd(d, f)), f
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


IIO = "/sys/bus/iio/devices/iio:device0"


def accel(fs, x, y, z):
    """raw sensor values (the mount matrix flips x and z: device x = -raw x)"""
    for a, v in zip("xyz", (x, y, z)):
        write(fs, IIO + "/in_accel_%s_raw" % a, str(v))


def live(sdk):
    tmp = os.path.join(REPO, "work", "qt", "t2")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    fs = os.path.join(tmp, "sys")
    write(fs, "/sys/class/power_supply/battery/capacity", "50")
    write(fs, "/sys/class/power_supply/battery/status", "Discharging")
    write(fs, "/sys/class/net/wlan0/operstate", "down")
    write(fs, "/sys/class/udc/musb-hdrc.3.auto/state", "not attached")
    accel(fs, 0, 1000, 0)                                       # Q7: fake SC7A20, upright
    write(fs, IIO + "/mount_matrix", "-1, 0, 0; 0, 1, 0; 0, 0, -1")   # x and z flipped (DT mount-matrix)
    write(tmp, "/apps/10-koreader.app", "name=KOReader\nclient=koreader")
    write(tmp, "/b6-time.conf", "CLOCK_FORMAT=24")
    calls = os.path.join(tmp, "calls")
    for name in ("systemctl", "b6light"):                       # fakes: log their arguments
        write(tmp, "/bin/" + name, '#!/bin/sh\necho "%s $*" >> /work/qt/t2/calls\n' % name)
        os.chmod(os.path.join(tmp, "bin", name), 0o755)
    write(tmp, "/light", "0 0")
    write(tmp, "/light.on", "40 40")
    write(tmp, "/light.presets", "active day")
    os.makedirs(os.path.join(tmp, "state"))
    shutil.copy(os.path.join(MAT, "MaterialSymbolsRounded.ttf"), os.path.join(tmp, "icons.ttf"))
    exe, ctl = os.path.join(tmp, "einkd"), os.path.join(tmp, "einkctl")
    E.cc(exe, "einkd.c")
    E.cc(ctl, "einkctl.c")
    srv = E.Server(exe, tmp, shm_dir="/dev/shm")
    t = "/work/qt/t2"
    cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", sdk, "env", "QT_QPA_PLATFORM=einkd",
           "QT_PLUGIN_PATH=/work/qt/build-amd64/plugins", "EINKD_SOCK=%s/display.sock" % t, "LANG=de_DE.UTF-8",
           "B6_SYS=%s/sys" % t, "B6_APPS=%s/apps" % t, "B6_TIME_CONF=%s/b6-time.conf" % t, "B6_POLL_MS=300",
           "B6_ROTATE_POLL_MS=100",
           "B6_ICON_FONT=%s/icons.ttf" % t,
           "B6_SYSTEMCTL=%s/bin/systemctl" % t, "B6_LIGHT=%s/bin/b6light" % t, "B6LIGHT_STATE=%s/light" % t,
           "B6_STATE_DIR=%s/state" % t, "/work/qt/build-amd64/system/b6-system"]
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
        os.makedirs(os.path.join(fs, "sys/class/bluetooth/hci0"))
        bt1 = settle()
        assert dark(bt1, 600, W) > dark(b1, 600, W) + 50, "Bluetooth icon missing"
        os.makedirs(os.path.join(fs, "sys/class/bluetooth/hci0:16"))
        assert settle() != bt1, "no other icon with a connected device"
        shutil.rmtree(os.path.join(fs, "sys/class/bluetooth"))
        b2 = settle()
        diff = [(i % W, i // W) for i in range(len(b1)) if i % W >= 600 and b1[i] != b2[i]]   # not the clock
        assert not diff, "Bluetooth icon stays: %d pixels, x %d-%d, y %d-%d" % (
            len(diff), min(d[0] for d in diff), max(d[0] for d in diff), min(d[1] for d in diff), max(d[1] for d in diff))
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
        with open(os.path.join(tmp, "bar.pgm"), "wb") as f:
            f.write(b"P5 %d %d 255\n" % (W, BAR) + b4)
        overlay(srv, ctl, tmp, calls)
        cl.s.close()
    finally:
        os.killpg(app.pid, signal.SIGKILL)         # the app runs inside unshare's namespaces
        out = app.communicate(timeout=10)[0]
        srv.stop()
    assert "icon font missing" not in out and "qeinkd:" not in out, out
    print("  status bar on host einkd ok")
    # the rescue system: a black mark in the middle of the bar, without and with an app
    write(fs, "/etc/b6-rescue", "minimal")
    srv = E.Server(exe, tmp, shm_dir="/dev/shm")
    app = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    try:
        srv.update(timeout=20)
        r0 = settle()
        assert dark(r0, 400, 680) > 5000 and dark(r0, 440, 640) < 200 * (BAR - 4), ("no rescue mark", dark(r0, 400, 680))
        cl = E.Client(srv.sock, E.APP, name="koreader")
        r1 = settle()
        assert all(r0[y * W + x] == r1[y * W + x] for y in range(BAR - 4) for x in range(330, 700)), "mark changes with an app"
        with open(os.path.join(tmp, "bar-rescue.pgm"), "wb") as f:
            f.write(b"P5 %d %d 255\n" % (W, BAR) + r0)
        cl.s.close()
    finally:
        os.killpg(app.pid, signal.SIGKILL)
        app.communicate(timeout=10)
        srv.stop()
    print("  rescue mark in the status bar ok")


def overlay(srv, ctl, tmp, calls):
    def einkctl(*a):
        r = subprocess.run([ctl, *a], env=srv.env, capture_output=True, text=True, timeout=10)
        assert r.returncode == 0, (a, r.stderr)
        return r.stdout

    def tap(x, y):                                              # overlay surface coordinates
        srv.tap(x, BAR + y)
        time.sleep(0.4)

    def log():
        time.sleep(0.4)
        return open(calls).read().splitlines() if os.path.exists(calls) else []

    def shot(name):                                             # screen dumps for a look (work/qt/t2)
        with open(os.path.join(tmp, name), "wb") as f:
            f.write(b"P5 %d %d 255\n" % (W, E.H) + srv.screen())

    def ovl_open():
        return any(l.split()[1] == "overlay" and "visible" in l for l in einkctl("list").splitlines())

    assert "overlay" in einkctl("list"), "b6-system has no overlay client"
    before = srv.screen()
    einkctl("overlay", "open")
    srv.drain(0.8)
    scr = srv.screen()
    changed = sum(1 for i in range(BAR * W, (BAR + 880) * W, 97) if scr[i] != before[i])
    assert changed > 100 and ovl_open(), "quick menu not drawn"
    shot("quick.pgm")
    # German (LANG=de_DE): "Vollbild-Refresh" under the fourth toggle is wider than "Full refresh" (x 872..1028)
    assert sum(1 for y in range(BAR + 170, BAR + 206) for x in range(846, 866) if scr[y * W + x] < 128) > 20, \
        "no German translation"
    # rounded shapes: the corner outside the WiFi ring (disc 128 px at x 58..186, y 32..160) stays white
    assert scr[(BAR + 36) * W + 62] == 255 and scr[(BAR + 156) * W + 182] == 255, "black corners"
    tap(122, 96)
    assert "systemctl start b6-wifi.service" in log(), log()
    tap(329, 96)
    assert "systemctl restart b6-bluetooth.service" in log(), log()
    os.makedirs(os.path.join(tmp, "sys", "sys", "class", "bluetooth", "hci0"))
    time.sleep(0.8)
    tap(329, 96)                                                # on now: the next tap switches it off
    assert "systemctl stop b6-bluetooth.service" in log(), log()
    os.rmdir(os.path.join(tmp, "sys", "sys", "class", "bluetooth", "hci0"))
    # Auto-rotate (Q7, sensor present): the toggle switches it on (state file); turning the device to the
    # right edge down (device x < 0 = raw x > 0) rotates to keys-left landscape after 3 reads; the overlay closes,
    # the Qt surfaces get the new size
    fs = os.path.join(tmp, "sys")
    tap(536, 96)
    assert os.path.exists(os.path.join(tmp, "state", "auto-rotate")), "auto-rotate state"
    time.sleep(0.5)
    assert einkctl("rotate").strip() == "0", "rotated while upright"
    accel(fs, 1000, 100, 50)
    time.sleep(0.15)
    accel(fs, 0, 0, 1000)                                       # flat after one read: no decision
    time.sleep(0.8)
    assert einkctl("rotate").strip() == "0", "rotated after one read"
    accel(fs, 1000, 100, 50)
    time.sleep(1.0)
    assert einkctl("rotate").strip() == "1" and not ovl_open()
    srv.drain(1.0)
    lst = einkctl("list")
    assert any(" statusbar " in l and "1448x%d+0+0" % BAR in l for l in lst.splitlines()), lst
    einkctl("overlay", "open")
    srv.drain(0.8)
    assert ovl_open()
    scr = srv.screen()                                          # landscape (lx, ly) = portrait (ly, H-1-lx)
    with open(os.path.join(tmp, "landscape.pgm"), "wb") as f:   # the screen as seen in landscape
        f.write(b"P5 %d %d 255\n" % (E.H, W) + bytes(scr[(E.H - 1 - lx) * W + ly] for ly in range(W)
                                                      for lx in range(E.H)))
    srv.tap(BAR + 96, E.H - 1 - 1288)                           # landscape Full refresh toggle (x 1288)
    time.sleep(0.4)
    assert not ovl_open(), "landscape touch did not reach the overlay"
    accel(fs, -1000, 0, 0)                                      # the other landscape (keys right)
    time.sleep(1.0)
    assert einkctl("rotate").strip() == "3"
    accel(fs, 0, -1000, 0)                                      # upside down: kept
    time.sleep(0.8)
    assert einkctl("rotate").strip() == "3", "upside down"
    accel(fs, 0, 1000, 0)
    time.sleep(1.0)
    assert einkctl("rotate").strip() == "0"
    srv.drain(1.0)
    assert any(" statusbar " in l and "%dx%d+0+0" % (W, BAR) in l for l in einkctl("list").splitlines())
    einkctl("overlay", "open")
    srv.drain(0.8)
    tap(536, 96)                                                # auto-rotate off: the orientation stays
    assert not os.path.exists(os.path.join(tmp, "state", "auto-rotate"))
    accel(fs, 1000, 0, 0)
    time.sleep(0.8)
    assert einkctl("rotate").strip() == "0", "rotated with auto-rotate off"
    tap(743, 96)
    assert os.path.exists(os.path.join(tmp, "state", "usb-off")), "USB off flag"
    assert "systemctl restart b6-usb.service" in log(), log()
    tap(98, 310)                                                # light icon: off -> on at the kept level
    assert "b6light toggle" in log(), log()
    tap(622, 528)
    assert "b6light preset night" in log(), log()
    srv.drain(0.5)
    # slider released: the new value is shown while b6light still fades (here 1.2 s), and stays
    light = os.path.join(tmp, "bin", "b6light")
    with open(light) as f:
        logging = f.read()
    write(tmp, "/bin/b6light", logging + '[ "$1" = set ] && { sleep 1.2; echo "$2 $3" > /work/qt/t2/light; }\n')
    os.chmod(light, 0o755)

    def slider():
        img = srv.screen()
        return b"".join(bytes(img[y * W + 150:y * W + W]) for y in range(BAR + 262, BAR + 358))
    before = slider()
    tap(800, 310)
    srv.drain(0.7)
    assert open(os.path.join(tmp, "light")).read().split() == ["0", "0"], "b6light already done"
    moved = slider()
    assert moved != before, "the slider went back to the old value"
    srv.drain(1.4)
    assert open(os.path.join(tmp, "light")).read().split() != ["0", "0"] and slider() == moved, "the slider moved again"
    # three more in quick succession: one b6light at a time, waiting ones may be skipped, the last one wins
    n = log().count("b6light set")
    for x in (400, 500, 700):
        tap(x, 310)
        time.sleep(0.1)
    first = open(light[:-len("bin/b6light")] + "light").read()
    for _ in range(80):                                         # both runs end (1.2 s each)
        time.sleep(0.1)
        now = open(os.path.join(tmp, "light")).read()
        if log().count("b6light set") > n + 1 and now != first and \
                now.split() == [l for l in log() if l.startswith("b6light set")][-1].split()[2:]:
            break
    sets = [l for l in log() if l.startswith("b6light set")]
    assert n + 2 <= len(sets) <= n + 3 and now.split() == sets[-1].split()[2:], (sets, now)
    srv.drain(0.5)
    write(tmp, "/bin/b6light", logging)
    os.chmod(light, 0o755)
    tap(200, 822)                                               # Advanced refresh
    srv.drain(0.5)
    shot("advanced.pgm")
    tap(310 + 85 + 2 * 181, 160)                                # Waveform: HD
    pol = einkctl("app-policy")
    assert "mode=hd" in pol and "preset=custom" in pol and ovl_open(), pol
    tap(56, 56)                                                 # back to the quick menu
    srv.drain(0.5)
    tap(324, 690)                                               # refresh mode: Magazine (closes)
    pol = einkctl("app-policy")
    assert "preset=magazine" in pol and not ovl_open(), pol
    einkctl("overlay", "power")
    srv.drain(0.8)
    assert ovl_open()
    shot("power.pgm")
    tap(876, 214)
    assert not any("b6-power" in l for l in log()), "fastboot without confirmation"
    tap(876, 214)
    assert "systemctl start --no-block b6-power@fastboot.service" in log(), log()
    einkctl("overlay", "power")                                 # PAGE again: fresh power page
    srv.drain(0.5)
    tap(536, 498)                                               # Cancel
    assert not ovl_open()
    print("  overlay: quick menu, advanced refresh, power menu ok")
    wifi_fault(srv, einkctl, tmp, tap, log, shot, ovl_open)
    battery(srv, tmp, tap, log, shot, ovl_open)


def wifi_fault(srv, einkctl, tmp, tap, log, shot, ovl_open):
    """b6-consys fault (the WiFi chip does not power on): warning icon in the bar, one notice (overlay page 4)
    with Restart / Later; Later keeps the icon and does not ask again; a new fault asks again; Restart reboots."""
    fs = os.path.join(tmp, "sys")
    fault = "/sys/bus/platform/devices/18002000.wifi-consys/fault"

    def bar_right():
        scr = srv.screen()
        return sum(1 for y in range(BAR) for x in range(740, W) if scr[y * W + x] < 128)
    write(fs, fault, "0")
    srv.drain(0.8)
    assert not ovl_open()
    b0 = bar_right()
    write(fs, fault, "1")
    srv.drain(1.2)
    assert ovl_open(), "no notice for the WiFi fault"
    shot("wififault.pgm")
    tap(706, 400)                                               # Later
    assert not ovl_open()
    srv.drain(0.8)
    assert bar_right() > b0 + 30, ("no warning icon in the bar", b0, bar_right())
    assert not ovl_open(), "asked again while the fault stands"
    assert not any("b6-power@reboot" in l for l in log())
    write(fs, fault, "0")
    srv.drain(0.8)
    assert bar_right() == b0, "warning icon stays after the fault"
    write(fs, fault, "1")
    srv.drain(1.2)
    assert ovl_open(), "no notice for a second fault"
    tap(366, 400)                                               # Restart
    assert "systemctl start --no-block b6-power@reboot.service" in log(), log()
    write(fs, fault, "0")
    einkctl("overlay", "close")
    srv.drain(0.8)
    assert not ovl_open()
    print("  WiFi fault: bar icon, notice with Restart / Later ok")


def battery(srv, tmp, tap, log, shot, ovl_open):
    """Q5: notices at 15 % and 5 % while discharging (overlay page 3, OK closes, once per level), power off
    (b6-power@empty) at 2 % or after two reads below 3.45 V; the charger re-arms everything."""
    fs = os.path.join(tmp, "sys")
    cap = "/sys/class/power_supply/battery/capacity"
    write(fs, "/sys/class/power_supply/battery/voltage_now", "3800000")
    write(fs, cap, "16")
    write(fs, "/sys/class/power_supply/battery/status", "Discharging")
    srv.drain(0.8)
    assert not ovl_open(), "notice above 15 %"
    write(fs, cap, "15")
    srv.drain(1.0)
    assert ovl_open(), "no notice at 15 %"
    shot("notice.pgm")
    tap(536, 400)                                               # OK
    assert not ovl_open()
    write(fs, cap, "12")
    srv.drain(0.8)
    assert not ovl_open(), "second notice for 15 %"
    write(fs, cap, "5")
    srv.drain(1.0)
    assert ovl_open(), "no notice at 5 %"
    tap(536, 400)
    assert not any("b6-power@empty" in l for l in log())
    write(fs, "/sys/class/power_supply/battery/voltage_now", "3440000")   # one read below the floor: not yet
    time.sleep(0.2)
    write(fs, "/sys/class/power_supply/battery/voltage_now", "3460000")
    srv.drain(0.8)
    assert not any("b6-power@empty" in l for l in log()), "power off after a single low read"
    write(fs, "/sys/class/power_supply/battery/voltage_now", "3440000")
    srv.drain(1.0)
    assert log().count("systemctl start --no-block b6-power@empty.service") == 1, log()
    write(fs, "/sys/class/power_supply/battery/voltage_now", "3800000")
    write(fs, "/sys/class/power_supply/battery/status", "Charging")      # charger: re-armed
    srv.drain(0.8)
    write(fs, "/sys/class/power_supply/battery/status", "Discharging")
    write(fs, cap, "2")
    srv.drain(1.0)
    assert log().count("systemctl start --no-block b6-power@empty.service") == 2, log()
    print("  battery: notices 15 / 5 %, power off at 2 % and below the voltage floor ok")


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
