#!/usr/bin/env python3
"""Self-test for the LVGL apps (ui/: b6-statusbar, b6-launcher) against a host einkd with a fake panel
(tools/tests/test_einkd.py). Builds them with `ui/build.sh host` (fetches the pinned LVGL once).

- status bar: drawn into the top 64 px (bottom border black); its title area changes when the focus
  changes (einkd FOCUS); the battery text changes when the fake sysfs capacity changes;
- launcher: a tap on a tile starts the app's exec line (once); Home brings the launcher back; another
  tap focuses the running app instead of starting it again;
- the launcher does not wake up while idle (no periodic LVGL refresh timer);
- overlay: a tap on the status bar opens it on the main page (einkd shows 262 px); "Advanced..."
  shows the settings page (1036 px); "A2" (waveform row) switches the app to Custom with mode extreme
  and keeps the overlay open; "Back" returns to the main page; "Magazine" (preset row) selects the
  preset and closes it; it reopens on the main page. A soft key set to app:NAME starts or focuses
  that app through the launcher.
- overlay quick panel (fake b6light and WiFi service command): "-" while off does nothing, "+" turns
  the light on at 10 %, "Light" turns it off and keeps the level; WiFi starts and stops the service;
  "Settings..." starts the Settings app through the launcher (einkd CTL_LAUNCH).
- statusbar USB icon: shown only with the UDC "configured" and the charger online.
- overlay power page (einkctl overlay power): Reboot to Android runs b6-power only on a second tap in a
  row, Shutdown on one tap; Close/Back; opened plainly afterwards it is on the main page.
- b6-screen: full screen, focused, one full GC16 with its text; the previous app returns when it exits;
  -I PNG: the image scaled to the screen instead of the text (a missing file: the text).
- settings: starts on its top page; Date and time: Sync now runs b6-clock sync, time zone via region and
  city (paging), /etc/localtime link + /etc/timezone, the status bar clock follows the zone and the 12 h
  setting, set by hand (day +1) runs b6-clock set with the right epoch; Sleep and power: battery graph drawn from a fake history,
  "Sleep after 5" stored in the power config and sent to einkd (CTL_IDLE), USB stay awake stored
  (other lines kept); WiFi (fake wpa_supplicant control socket): On starts the
  service and scans, a new network with a password typed on the on-screen keyboard is added,
  selected and stored once connected, a saved network is forgotten; Display and light: On restores the kept level, the brightness
  slider sets ~50 %, Off; "Comic" becomes einkd's default profile; Soft keys: key
  5's row opens the choice page, "Next page" is stored as 5=next and the page goes back; "Info" opens
  the Info page (Back key returns); "Check for updates"
  runs `apk update` and `apk upgrade --simulate` (fake apk), shows "Install 2 updates", which runs
  `apk upgrade`; no wake-ups while idle.
Fonts: work/src/fonts/x/usr/share/fonts if present (Alpine font-dejavu, font-awesome-free), else LVGL's
built-in font. Skipped without a host cc or when the LVGL download fails.
"""
import calendar
import datetime
import os
import re
import threading
import socket
import shutil
import subprocess
import sys
import tempfile
import time
from zoneinfo import ZoneInfo

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import test_einkd as T  # noqa: E402

BIN = os.path.join(REPO, "work", "ui", "host")
FONTS = os.path.join(REPO, "work", "src", "fonts", "x", "usr", "share", "fonts")
BAR = 64
ZONEINFO = "/usr/share/zoneinfo"                           # the host's tzdata (read only)


def zones(region):
    """cities of a region as ui/tz.h lists them: TZif files, one subdirectory deep"""
    out, base = [], os.path.join(ZONEINFO, region)
    for e in os.listdir(base):
        p = os.path.join(base, e)
        subs = [(e + "/" + f, os.path.join(p, f)) for f in os.listdir(p)] if os.path.isdir(p) else [(e, p)]
        for rel, f in subs:
            if os.path.isfile(f) and open(f, "rb").read(4) == b"TZif":
                out.append(rel)
    return out


def png(path, w, h, px):
    """Gray 8-bit PNG (stdlib only); px(x, y) -> 0..255."""
    import struct
    import zlib
    raw = b"".join(b"\0" + bytes(px(x, y) for x in range(w)) for y in range(h))
    chunk = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def ctxsw(pid):
    with open("/proc/%d/status" % pid) as f:
        return sum(int(l.split()[1]) for l in f if "ctxt_switches" in l)


def wait_for(cond, timeout=10.0, what="condition"):
    end = time.time() + timeout
    while time.time() < end:
        v = cond()
        if v:
            return v
        time.sleep(0.1)
    raise AssertionError("timeout waiting for " + what)


class FakeWpa(threading.Thread):
    """wpa_supplicant's control socket: a saved network "Home" (connected), four in range."""
    def __init__(self, path):
        super().__init__(daemon=True)
        self.path, self.log = path, []
        self.nets = {0: "Home"}
        self.cur, self.next_id = 0, 1
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.sock.bind(path)

    def reply(self, cmd):
        self.log.append(cmd)
        if cmd == "STATUS":
            if self.cur is None:
                return "wpa_state=SCANNING\n"
            return "wpa_state=COMPLETED\nid=%d\nssid=%s\nip_address=192.168.1.5\n" % (self.cur, self.nets[self.cur])
        if cmd == "LIST_NETWORKS":
            return "network id / ssid / bssid / flags\n" + "".join(
                "%d\t%s\tany\t%s\n" % (i, n, "[CURRENT]" if i == self.cur else "") for i, n in self.nets.items())
        if cmd == "SCAN_RESULTS":
            return ("bssid / frequency / signal level / flags / ssid\n"
                    "aa:00:00:00:00:01\t2412\t-55\t[WPA2-PSK-CCMP][ESS]\tHome\n"
                    "aa:00:00:00:00:02\t2437\t-70\t[WPA2-PSK-CCMP][ESS]\tCafe\n"
                    "aa:00:00:00:00:03\t5180\t-80\t[ESS]\tOpen Net\n"
                    "aa:00:00:00:00:04\t5200\t-60\t[WPA2-PSK-CCMP][ESS]\tQ\\\"uote\n"
                    "aa:00:00:00:00:05\t5200\t-40\t[WPA2-PSK-CCMP][ESS]\t\\x00\\x00\n")
        if cmd == "ADD_NETWORK":
            self.next_id += 1
            return "%d\n" % (self.next_id - 1)
        w = cmd.split(" ", 3)
        if w[0] == "SET_NETWORK" and w[2] == "ssid":
            self.nets[int(w[1])] = bytes.fromhex(w[3]).decode()
        if w[0] == "SELECT_NETWORK":
            self.cur = int(w[1])
        if w[0] == "REMOVE_NETWORK":
            self.nets.pop(int(w[1]), None)
            if self.cur == int(w[1]):
                self.cur = None
        return "OK\n"

    def run(self):
        while True:
            try:
                data, addr = self.sock.recvfrom(4096)
                self.sock.sendto(self.reply(data.decode()).encode(), addr)
            except OSError:
                return


# layout (ui/launcher.c, ui/overlay.c, ui/settings.c, ui/style.h; docs/ui-design.md), screen coordinates
TILE1 = (48 + 325 // 2, BAR + 460 + 88)                 # launcher: first app (circle centre)
OVL_X = (1012, BAR + 60)                                # overlay header: X (close)
OVL_BACK = (60, BAR + 60)                               # overlay / settings header: back arrow
OVL_TOGGLE = lambda i: (48 + int(i * 269.33) + 84, BAR + 150 + 64)   # overlay toggles 0..3
SW = lambda y: (960, BAR + y)                           # settings switch at surface y (centre)


def setup(t):
    """einkd on a fake panel plus the fake system the apps read (battery, WiFi, apps, light, clock,
    power); shared with tools/ui_shots.py"""
    exe, ctl = os.path.join(t, "einkd"), os.path.join(t, "einkctl")
    T.cc(exe, "einkd.c")
    T.cc(ctl, "einkctl.c")
    sysd = os.path.join(t, "sysroot")
    write(sysd + "/sys/class/power_supply/battery/capacity", "73\n")
    write(sysd + "/sys/class/power_supply/battery/status", "Discharging\n")
    write(sysd + "/sys/class/net/wlan0/operstate", "up\n")
    write(sysd + "/sys/class/udc/musb-hdrc/state", "not attached\n")
    apps = os.path.join(t, "apps")
    mark = os.path.join(t, "started")
    write(apps + "/10-show.app", "name=Show\nicon=f02d\nclient=einkctl show\n"
          "exec=echo x >> %s; exec %s show -t 60 128\n" % (mark, ctl))
    write(apps + "/20-other.app", "name=Other\nexec=true\n")
    write(apps + "/30-settings.app", "name=Settings\nclient=settings\nexec=exec %s\n" % os.path.join(BIN, "b6-settings"))
    # fakes: apk (logs its arguments, two upgrades available), b6light (state files as the real one),
    # WiFi service command (the OpenRC "started" mark under B6_SYS)
    apklog = os.path.join(t, "apk.log")
    fake = os.path.join(t, "fake-apk")
    write(fake, "#!/bin/sh\necho \"$*\" >> %s\n"
          "case \"$*\" in *simulate*) echo '(1/2) Upgrading a (1-r0 -> 1-r1)'; "
          "echo '(2/2) Upgrading b (2-r0 -> 2-r1)';; *) echo ok;; esac\n" % apklog)
    light = os.path.join(t, "light")
    fake_light = os.path.join(t, "fake-b6light")
    # the real b6light as a dry run (no ioctls; state, "on", "last" and presets files under B6LIGHT_STATE)
    real_light = os.path.join(t, "b6light")
    subprocess.run(["cc", "-O1", "-o", real_light, os.path.join(REPO, "initramfs", "b6light.c")], check=True)
    write(fake_light, "#!/bin/sh\nexec %s -n \"$@\" >/dev/null\n" % real_light)
    wifi_mark = sysd + "/run/openrc/started/b6-wifi"
    fake_wifi = os.path.join(t, "fake-wifi")
    write(fake_wifi, "#!/bin/sh\ncase \"$1\" in start) mkdir -p %s; touch %s;; stop) rm -f %s;; esac\n"
          % (os.path.dirname(wifi_mark), wifi_mark, wifi_mark))
    for f in (fake, fake_light, fake_wifi):
        os.chmod(f, 0o755)
    srv = T.Server(exe, t)
    env = dict(srv.env, B6_SYS=sysd, B6_APPS=apps, B6_LAUNCH_LOG=os.path.join(t, "apps.log"), B6_APK=fake,
               B6_ROOT_FS=t, B6_LIGHT=fake_light, B6LIGHT_STATE=light, B6_WIFI_CMD=fake_wifi,
               B6_WPA_CTRL=os.path.join(t, "wpa"), B6_UDHCPC_PID=os.path.join(t, "none.pid"),
               B6_POWER_CONF=os.path.join(t, "b6-power.conf"), B6_BATTLOG_FILE=os.path.join(t, "battery.log"),
               B6_TIME_CONF=os.path.join(t, "b6-time.conf"), B6_CLOCK_CMD=os.path.join(t, "b6-clock"),
               B6_CLOCK_LAST=os.path.join(t, "clock.last"), B6_ZONEINFO=ZONEINFO,
               B6_LOCALTIME=os.path.join(t, "localtime"), B6_TIMEZONE_FILE=os.path.join(t, "timezone"),
               B6_POWER_CMD=os.path.join(t, "b6-power"), B6_LASTBOOK=os.path.join(t, "lastbook"),
               B6_OPEN_REQUEST=os.path.join(t, "koreader-open"))
    powerlog = os.path.join(t, "power.log")
    write(env["B6_POWER_CMD"], '#!/bin/sh\necho "$*" >> %s\n' % powerlog)
    os.chmod(env["B6_POWER_CMD"], 0o755)
    write(env["B6_TIME_CONF"], "CLOCK_FORMAT=24\nNTP_SERVER=pool.ntp.org\n")
    write(env["B6_CLOCK_LAST"], "%d network\n" % (int(time.time()) - 300))
    clocklog = os.path.join(t, "clock.log")
    write(env["B6_CLOCK_CMD"], '#!/bin/sh\necho "$*" >> %s\n[ "$1" = sync ] && echo "$(date +%%s) network" > %s\nexit 0\n'
          % (clocklog, env["B6_CLOCK_LAST"]))
    os.chmod(env["B6_CLOCK_CMD"], 0o755)
    os.symlink(os.path.join(ZONEINFO, "Europe", "Berlin"), env["B6_LOCALTIME"])
    write(env["B6_POWER_CONF"], '# power\nUSB_STAY_AWAKE=yes\nWIFI_SLEEP=off\nAUTO_SLEEP=10\n')
    now = int(time.time())                                 # 24 h at 50 %, then a sleep: a flat line
    write(env["B6_BATTLOG_FILE"], "".join("%d 50 Discharging awake\n" % (now - 86400 + k * 300) for k in range(288)))
    wpa = FakeWpa(env["B6_WPA_CTRL"])
    wpa.start()
    if os.path.isdir(FONTS):
        env["B6_FONT_DIR"] = FONTS
    return exe, ctl, sysd, apps, mark, apklog, light, wifi_mark, srv, env, powerlog, clocklog, wpa


def run(t):
    exe, ctl, sysd, apps, mark, apklog, light, wifi_mark, srv, env, powerlog, clocklog, wpa = setup(t)
    procs = []

    def einkctl(*a):
        return subprocess.run([ctl, *a], env=srv.env, capture_output=True, text=True, timeout=10).stdout

    def focused():
        return next((l for l in einkctl("list").splitlines() if " focused" in l), "")

    def bar_px(x0, x1):
        scr = srv.screen()
        return b"".join(scr[y * T.W + x0:y * T.W + x1] for y in range(4, 58))

    try:
        procs.append(subprocess.Popen([os.path.join(BIN, "b6-statusbar")], env=env))
        procs.append(subprocess.Popen([os.path.join(BIN, "b6-launcher")], env=env))
        procs.append(subprocess.Popen([os.path.join(BIN, "b6-overlay")], env=env))
        wait_for(lambda: "launcher" in focused() and " statusbar " in einkctl("list") and " overlay " in einkctl("list"),
                 what="all clients")
        time.sleep(1.0)
        srv.drain()
        scr = srv.screen()
        assert scr[(BAR - 2) * T.W + 500] == 0, "status bar border"
        assert min(scr[10 * T.W:50 * T.W]) == 0, "status bar text"
        assert min(scr[(BAR + 100) * T.W:(BAR + 300) * T.W]) == 0, "launcher tiles"
        title_home = bar_px(300, 772)
        batt = bar_px(900, T.W)

        # tap the first tile: the app starts (exec once) and takes focus
        srv.tap(*TILE1)
        wait_for(lambda: "einkctl show" in focused(), what="app started by the launcher")
        time.sleep(0.5)
        srv.drain()
        assert open(mark).read() == "x\n"
        wait_for(lambda: bar_px(300, 772) != title_home, 5, "status bar title change")

        # Home: launcher back; second tap: focus the running app, no second start
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher after Home")
        srv.drain()
        srv.tap(*TILE1)
        wait_for(lambda: "einkctl show" in focused(), what="running app focused")
        assert open(mark).read() == "x\n", "app started twice"
        assert einkctl("list").count("einkctl show") == 1

        # battery: sysfs change shows within the 5 s poll
        write(sysd + "/sys/class/power_supply/battery/capacity", "12\n")
        srv.key(T.KEY_HOME)
        wait_for(lambda: bar_px(900, T.W) != batt, 8, "battery change in the status bar")

        # USB icon: only with the gadget configured and cable power (the UDC state stays "configured"
        # after unplugging on the device)
        time.sleep(1.5)
        right = bar_px(600, T.W)
        write(sysd + "/sys/class/udc/musb-hdrc/state", "configured\n")
        time.sleep(7)                                      # > the 5 s poll
        assert bar_px(600, T.W) == right, "USB icon without cable power"
        write(sysd + "/sys/class/power_supply/mt6370_pmu_charger/online", "1\n")
        wait_for(lambda: bar_px(600, T.W) != right, 8, "USB icon")
        write(sysd + "/sys/class/power_supply/mt6370_pmu_charger/online", "0\n")
        wait_for(lambda: bar_px(600, T.W) == right, 8, "USB icon gone after unplugging")

        # overlay: tap on the bar opens it below the bar; "Magazine" (right column, first row) sets
        # the profile of the app in front and closes the overlay
        srv.tap(*TILE1)                  # the "Show" app to the front again
        wait_for(lambda: "einkctl show" in focused(), what="app in front")
        srv.tap(500, 30)
        wait_for(lambda: "overlay 1072x" in einkctl("list") and
                 next(l for l in einkctl("list").splitlines() if " overlay " in l).endswith(" visible"), what="overlay open")
        ovl = lambda: next(l for l in einkctl("list").splitlines() if " overlay " in l)
        # layout of ui/overlay.c (overlay coordinates): header 0..119 (X at the right); main page: toggles
        # y 150..277, light row 368..463 (- 48..143, + 798..893), warmth row 472..567 (same x), light
        # presets 584..659, refresh presets y 744..827, Advanced row 858..977;
        # advanced page rows from y 150 (94 px apart), segments after x 308; power page toggles y 150..277
        wait_for(lambda: " overlay 1072x978+" in ovl(), what="main page height")
        srv.drain()
        srv.tap(300, BAR + 918)                            # Advanced
        wait_for(lambda: " overlay 1072x1100+" in ovl(), what="advanced page height")
        time.sleep(0.5)
        ups = srv.drain(0.5)                               # the new page as GC16 (DU left the old one)
        assert any("mode=0x4 " in u for u in ups), ups
        srv.tap(575, BAR + 188)                            # Waveform: A2
        wait_for(lambda: focused().endswith("profile=custom"), what="custom from the waveform row")
        assert "mode=extreme" in einkctl("app-policy")
        assert ovl().endswith(" visible"), "overlay closed"
        srv.tap(*OVL_BACK)                                 # Back
        wait_for(lambda: " overlay 1072x978+" in ovl(), what="back to the main page")
        time.sleep(0.5)
        srv.tap(338, BAR + 786)                            # preset Magazine
        wait_for(lambda: focused().endswith("profile=magazine"), what="profile set from the overlay")
        wait_for(lambda: ovl().endswith("+0+64"), what="overlay closed")
        srv.tap(500, 30)                                   # reopen: advanced, close, reopen = main
        wait_for(lambda: ovl().endswith(" visible"), what="overlay open again")
        srv.tap(300, BAR + 918)
        wait_for(lambda: " overlay 1072x1100+" in ovl(), what="advanced page again")
        time.sleep(0.5)
        srv.tap(*OVL_X)                                    # Close on the advanced page
        wait_for(lambda: ovl().endswith("+0+64") and " overlay 1072x978+" in ovl(), what="closed on main")

        # power menu (b6keys at 1.5 s: einkctl overlay power): its own page; Reboot to slot A and Fastboot
        # need a second tap (another button in between resets it); Close; reopened plain: main page
        rd = lambda f: open(f).read() if os.path.exists(f) else ""
        assert einkctl("overlay", "power") == ""
        wait_for(lambda: ovl().endswith(" visible") and " overlay 1072x448+" in ovl(), what="power page")
        time.sleep(0.5)
        srv.tap(*OVL_TOGGLE(3))                            # Slot A: first tap
        time.sleep(0.6)
        srv.tap(*OVL_TOGGLE(2))                           # Fastboot: first tap (resets Slot A)
        time.sleep(0.6)
        srv.tap(*OVL_TOGGLE(3))                            # Slot A: first tap again
        time.sleep(0.8)
        assert rd(powerlog) == "", rd(powerlog)
        srv.tap(*OVL_TOGGLE(3))                            # second tap: runs
        wait_for(lambda: rd(powerlog) == "slot-a\n", what="b6-power slot-a")
        srv.tap(*OVL_X)                                    # Close
        wait_for(lambda: ovl().endswith("+0+64"), what="power page closed")
        assert einkctl("overlay", "power") == ""
        wait_for(lambda: ovl().endswith(" visible"), what="power page again")
        time.sleep(0.5)
        srv.tap(*OVL_TOGGLE(0))                            # Shutdown: one tap
        wait_for(lambda: rd(powerlog) == "slot-a\nshutdown\n", what="b6-power shutdown")
        srv.key(T.KEY_BACK)
        wait_for(lambda: ovl().endswith("+0+64"), what="power page closed by Back")
        assert einkctl("overlay", "open") == ""
        wait_for(lambda: ovl().endswith(" visible") and " overlay 1072x978+" in ovl(), what="main page after power")
        srv.key(T.KEY_BACK)
        wait_for(lambda: ovl().endswith("+0+64"), what="closed")

        # b6-screen (b6-power's message): full screen, focused, drawn with one GC16 of the whole panel
        srv.drain()
        before = focused().split()[0]
        sp = subprocess.Popen([os.path.join(BIN, "b6-screen"), "-i", "eb0d", "Switched off", "Hold the power key"],
                              env=env)
        try:
            wait_for(lambda: "screen" in focused() and "fullscreen" in focused(), what="b6-screen focused")
            time.sleep(1.0)
            ups = srv.drain()
            assert [u for u in ups if "mode=0x4 " in u and u.endswith(T.FULL)], ups
            scr = srv.screen()
            assert min(scr[(T.H // 2) * T.W:(T.H // 2 + 200) * T.W]) == 0, "no text on the screen"
            assert min(scr[0:40 * T.W]) == 255, "status bar shown over b6-screen"
        finally:
            sp.terminate()
            sp.wait()
        wait_for(lambda: focused().split()[0] == before, what="previous app after b6-screen")

        # b6-screen -I: the image (100x135, left half black, right half gray 128) scaled to fit; a missing
        # image file: the text as above
        img = os.path.join(t, "off.png")
        png(img, 100, 135, lambda x, y: 0 if x < 50 else 128)
        for path, want in ((img, "image"), (os.path.join(t, "none.png"), "text")):
            srv.drain()
            sp = subprocess.Popen([os.path.join(BIN, "b6-screen"), "-i", "eb0d", "-I", path, "Switched off",
                                   "Hold the power key"], env=env, stderr=subprocess.DEVNULL)
            try:
                wait_for(lambda: "screen" in focused(), what="b6-screen -I focused")
                time.sleep(1.0)
                scr = srv.screen()
                row = scr[(T.H // 2) * T.W:(T.H // 2 + 1) * T.W]
                if want == "image":
                    assert row[100] == 0 and abs(row[T.W - 100] - 128) < 8, (row[100], row[T.W - 100])
                else:
                    assert max(row[:300]) == 255 and min(scr[(T.H // 2) * T.W:(T.H // 2 + 200) * T.W]) == 0
            finally:
                sp.terminate()
                sp.wait()
            wait_for(lambda: focused().split()[0] == before, what="previous app after b6-screen -I")

        # quick panel: light - while off does nothing, + from off (10 %), Light = off; WiFi on, off; Settings... starts the app
        srv.tap(500, 30)
        wait_for(lambda: ovl().endswith(" visible"), what="overlay open for the quick panel")
        time.sleep(0.5)
        srv.tap(96, BAR + 416)                             # - while off: stays off
        time.sleep(0.8)
        assert rd(light) == "", rd(light)
        srv.tap(846, BAR + 416)                            # +
        wait_for(lambda: rd(light) == "36 36\n", what="light on at 10 %")
        srv.tap(*OVL_TOGGLE(0))                            # Light: off
        wait_for(lambda: rd(light) == "0 0\n" and rd(light + ".on") == "36 36\n", what="light off, level kept")
        srv.tap(659, BAR + 622)                            # light preset Night: on at its level
        wait_for(lambda: rd(light) == "132 102\n" and "active night" in rd(light + ".presets"), what="preset night")
        time.sleep(0.5)
        srv.tap(846, BAR + 520)                            # warmth + (flame): warm channel up, cold kept
        wait_for(lambda: rd(light).split()[0] in ("132", "133") and int(rd(light).split()[1]) > 120,
                 what="warmer from the quick panel")
        night = rd(light)
        assert "night " + night in rd(light + ".presets"), "warmth not kept in the preset"
        srv.tap(*OVL_TOGGLE(0))                            # Light: off again (as before)
        wait_for(lambda: rd(light) == "0 0\n", what="light off after the preset")
        srv.tap(*OVL_TOGGLE(1))                            # WiFi on
        wait_for(lambda: os.path.exists(wifi_mark), what="wifi started")
        time.sleep(1.5)                                    # the label follows the service state (1 s poll)
        srv.tap(*OVL_TOGGLE(1))                            # WiFi off
        wait_for(lambda: not os.path.exists(wifi_mark), what="wifi stopped")
        srv.tap(*OVL_TOGGLE(3))                            # Settings
        wait_for(lambda: "settings" in focused() and ovl().endswith("+0+64"), what="settings from the overlay")

        # a soft key set to app:NAME: the launcher starts or focuses that app
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher before app key")
        assert "4=app:Show" in einkctl("keys", "4=app:Show")
        srv.key(T.KEY_VOLDOWN)
        wait_for(lambda: "einkctl show" in focused(), what="app from a soft key")
        assert open(mark).read() == "x\n", "running app started again"
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher")

        # Settings app (started by the overlay's "Settings..."; to the front again by name)
        assert einkctl("launch", "Settings") == ""
        wait_for(lambda: "settings" in focused(), what="settings app")
        time.sleep(1.0)
        srv.drain()
        top_px = srv.screen()[(BAR + 160) * T.W + 500]
        # WiFi (fake control socket): On starts the service and scans; a new network with a password
        # typed on the keyboard is added, selected and stored once connected; a saved one is forgotten
        srv.tap(500, BAR + 180)                            # WiFi
        time.sleep(1.0)
        srv.tap(*SW(136 + 42))                             # switch on
        wait_for(lambda: os.path.exists(wifi_mark) and "SCAN" in wpa.log, what="wifi on and scan")
        time.sleep(2.5)                                    # list: Home (current), Q"uote, Cafe, Open Net
        kx = lambda c: 24 + int(c * 103.4) + 47            # keyboard key centres (ui/settings.c layout)
        ky = lambda r: BAR + 868 + r * 98 + 44
        srv.tap(500, BAR + 476 + 2 * 102 + 45)             # row 3: Cafe
        time.sleep(1.0)
        assert any("mode=0x4 " in u for u in srv.drain(0.5)), "keyboard page not opened with a full refresh"
        srv.drain()
        for r, c in ((2, 1), (1, 2), (3, 3), (1, 3), (1, 2), (1, 4), (0, 0), (0, 1)):   # s e c r e t 1 2
            srv.tap(kx(c), ky(r))
            time.sleep(0.15)
        time.sleep(0.5)
        ups = srv.drain(0.5)
        assert ups and all("mode=0xb3 " in u for u in ups), ups     # keyboard: A2 only
        assert len(ups) <= 3 * 8 + 4, ups                  # per key: highlight on, text, highlight off
        for u in ups:                                      # a key or two neighbours, or the text field
            y0, _, y1, _ = map(int, re.findall(r"-?\d+", u.split("area=")[1])[:4])
            assert y1 - y0 + 1 < 350, (u, ups)             # never key + text field (~1100 px)
        srv.tap(300, BAR + 441)                            # Connect
        wait_for(lambda: "SAVE_CONFIG" in wpa.log, what="new network stored")
        time.sleep(0.5)
        assert any("mode=0x4 " in u for u in srv.drain(0.5)), "no full refresh after the keyboard"
        assert "SET_NETWORK 1 ssid 43616665" in wpa.log and 'SET_NETWORK 1 psk "secret12"' in wpa.log, wpa.log
        assert "SET_NETWORK 1 key_mgmt SAE WPA-PSK WPA-PSK-SHA256" in wpa.log and "SET_NETWORK 1 ieee80211w 1" in wpa.log, wpa.log
        assert wpa.log.index("SELECT_NETWORK 1") < wpa.log.index("ENABLE_NETWORK all") < wpa.log.index("SAVE_CONFIG")
        time.sleep(2.5)                                    # back on the list: Cafe (current), Home, ...
        srv.tap(500, BAR + 476 + 102 + 45)                 # row 2: Home (saved)
        time.sleep(1.0)
        srv.tap(784, BAR + 261)                            # Forget
        wait_for(lambda: "REMOVE_NETWORK 0" in wpa.log and wpa.log.count("SAVE_CONFIG") == 2, what="forget")
        assert wpa.nets == {1: "Cafe"}, wpa.nets
        srv.key(T.KEY_BACK)
        time.sleep(0.8)

        srv.tap(500, BAR + 300)                            # Display and light (off, kept level: Night)
        time.sleep(1.0)
        srv.tap(*SW(136 + 26 + 34))                        # Frontlight switch: on
        wait_for(lambda: rd(light) == night, what="light on from settings (the kept Night level)")
        srv.tap(536, BAR + 516)                            # brightness slider, middle: ~50 % (150 + warm)
        wait_for(lambda: 130 <= int((rd(light).split() or [0])[0]) <= 170, what="brightness ~50 %")
        assert "night " + rd(light).strip() + "\n" in rd(light + ".presets"), "change not kept in the preset"
        srv.tap(*SW(136 + 26 + 34))                        # switch: off
        wait_for(lambda: rd(light) == "0 0\n", what="light off from settings")
        srv.tap(660, BAR + 961)                            # display mode: Comic
        wait_for(lambda: einkctl("profile").strip() == "comic", what="default profile comic")
        srv.key(T.KEY_BACK)
        time.sleep(0.8)
        # Sleep and power: the 24 h graph (flat line at 50 %), "Sleep after" 5 -> config + einkd,
        # USB stay awake Off -> config (other lines kept), wake on USB plug Off, wake on cover Off/On
        srv.tap(500, BAR + 420)                            # Sleep and power
        time.sleep(1.5)
        scr = srv.screen()
        assert any(scr[y * T.W + 600] == 0 for y in range(BAR + 504, BAR + 530)), "no graph line at 50 %"
        srv.tap(395, BAR + 837)                            # Sleep after: 5
        wait_for(lambda: "AUTO_SLEEP=5\n" in open(env["B6_POWER_CONF"]).read(), what="AUTO_SLEEP stored")
        wait_for(lambda: einkctl("idle").strip() == "5", what="einkd idle 5")
        srv.tap(*SW(918 + 10 + 34))                        # Stay awake on USB: switch off
        wait_for(lambda: "USB_STAY_AWAKE=no\n" in open(env["B6_POWER_CONF"]).read(), what="USB_STAY_AWAKE stored")
        assert open(env["B6_POWER_CONF"]).read() == "# power\nUSB_STAY_AWAKE=no\nWIFI_SLEEP=off\nAUTO_SLEEP=5\n"
        srv.tap(*SW(918 + 110 + 10 + 34))                  # Wake on USB plug: switch off (default on)
        wait_for(lambda: "USB_WAKE=no\n" in open(env["B6_POWER_CONF"]).read(), what="USB_WAKE stored")
        srv.tap(*SW(918 + 220 + 10 + 34))                  # Wake on cover: switch off, then on again
        wait_for(lambda: "COVER_WAKE=no\n" in open(env["B6_POWER_CONF"]).read(), what="COVER_WAKE stored")
        time.sleep(0.5)
        srv.tap(*SW(918 + 220 + 10 + 34))
        wait_for(lambda: "COVER_WAKE=yes\n" in open(env["B6_POWER_CONF"]).read(), what="COVER_WAKE on")
        assert open(env["B6_POWER_CONF"]).read() == ("# power\nUSB_STAY_AWAKE=no\nWIFI_SLEEP=off\nAUTO_SLEEP=5\n"
                                                     "USB_WAKE=no\nCOVER_WAKE=yes\n")
        srv.key(T.KEY_BACK)
        time.sleep(0.8)
        # Date and time: Sync now; zone Europe -> Amsterdam; America, page 2, first city (status bar
        # clock follows); 12 h (config + status bar); set by hand: day +1, Set -> b6-clock set EPOCH
        srv.tap(500, BAR + 540)                            # Date and time
        time.sleep(1.0)
        srv.tap(874, BAR + 361)                            # Sync now
        wait_for(lambda: rd(clocklog) == "sync\n", what="b6-clock sync")
        Y = lambda i: BAR + 136 + i * 100 + 45             # zone list rows
        srv.tap(500, BAR + 251)                            # Time zone
        time.sleep(1.0)
        srv.tap(500, Y(6))                                 # Europe (Berlin current: first page)
        time.sleep(1.0)
        srv.tap(500, Y(0))                                 # Amsterdam
        wait_for(lambda: os.readlink(env["B6_LOCALTIME"]).endswith("/Europe/Amsterdam"), what="zone Amsterdam")
        assert rd(env["B6_TIMEZONE_FILE"]) == "Europe/Amsterdam\n"
        time.sleep(1.0)
        clock_px = bar_px(0, 250)
        america = sorted(zones("America"))
        srv.tap(500, BAR + 251)                            # Time zone
        time.sleep(1.0)
        srv.tap(500, Y(1))                                 # America
        time.sleep(1.0)
        srv.tap(874, BAR + 136 + 1010 + 45)                # Next
        time.sleep(1.0)
        srv.tap(500, Y(0))                                 # page 2, row 1
        wait_for(lambda: os.readlink(env["B6_LOCALTIME"]) == os.path.join(ZONEINFO, "America", america[10]),
                 what="zone America/" + america[10])
        wait_for(lambda: bar_px(0, 250) != clock_px, 5, "status bar clock in the new zone")
        clock_px = bar_px(0, 250)
        srv.tap(783, BAR + 547)                            # Clock format: 12 h
        wait_for(lambda: "CLOCK_FORMAT=12\n" in rd(env["B6_TIME_CONF"]), what="CLOCK_FORMAT stored")
        assert rd(env["B6_TIME_CONF"]) == "CLOCK_FORMAT=12\nNTP_SERVER=pool.ntp.org\n"
        wait_for(lambda: bar_px(0, 250) != clock_px, 5, "status bar clock 12 h")
        tz = ZoneInfo("America/" + america[10])
        before = datetime.datetime.now(tz)
        srv.tap(144, BAR + 776)                            # Day +
        time.sleep(0.5)
        srv.tap(198, BAR + 1051)                           # Set
        wait_for(lambda: "set " in rd(clocklog), what="b6-clock set")
        epoch = int(rd(clocklog).split("set ")[1].split()[0])
        got = datetime.datetime.fromtimestamp(epoch, tz)
        dim = calendar.monthrange(before.year, before.month)[1]
        assert got.day == before.day % dim + 1 and got.month == before.month and got.year == before.year, got
        # the fields were filled when the zone was chosen: the minute may differ by one from `before`
        near = [before + datetime.timedelta(minutes=d) for d in (-1, 0, 1)]
        assert (got.hour, got.minute) in [(n.hour, n.minute) for n in near], (got, before)
        srv.key(T.KEY_BACK)
        time.sleep(0.8)
        srv.tap(500, BAR + 660)                            # Soft keys
        time.sleep(1.0)
        srv.tap(700, BAR + 660)                            # Key 5 (right)
        time.sleep(1.0)
        srv.tap(536, BAR + 400)                            # System, 3rd row, middle: Next page
        wait_for(lambda: "5=next" in einkctl("keys"), what="key 5 = next")
        time.sleep(0.8)
        srv.key(T.KEY_BACK)                                # choice -> keys -> top
        time.sleep(0.8)
        srv.drain()
        srv.tap(500, BAR + 780)                            # Info
        time.sleep(1.0)
        srv.tap(250, BAR + 745)                            # Check for updates
        wait_for(lambda: os.path.exists(apklog) and "upgrade --simulate" in open(apklog).read(), what="apk check")
        time.sleep(1.0)
        assert open(apklog).read() == "update\nupgrade --simulate\n", open(apklog).read()
        srv.tap(800, BAR + 745)                            # Install 2 updates
        wait_for(lambda: open(apklog).read().endswith("upgrade\n") and open(apklog).read().count("\n") == 3,
                 what="apk upgrade")
        time.sleep(0.5)
        spid = int(subprocess.run(["pgrep", "-n", "-f", os.path.join(BIN, "b6-settings")],
                                  capture_output=True, text=True).stdout.split()[0])
        c0 = ctxsw(spid)
        time.sleep(3)
        assert ctxsw(spid) - c0 <= 4, "settings wakes up while idle: %d" % (ctxsw(spid) - c0)
        srv.key(T.KEY_BACK)                                # back to the top page
        wait_for(lambda: srv.screen()[(BAR + 160) * T.W + 500] == top_px, what="top page after Back")
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher after settings")

        # launcher idle: no wake-ups (statusbar has its 1 s clock timer)
        lpid = procs[1].pid
        c0 = ctxsw(lpid)
        time.sleep(3)
        assert ctxsw(lpid) - c0 <= 2, "launcher wakes up while idle: %d" % (ctxsw(lpid) - c0)
    finally:
        for p in procs:
            p.terminate()
        subprocess.run(["pkill", "-f", ctl + " show"], check=False)
        subprocess.run(["pkill", "-f", os.path.join(BIN, "b6-settings")], check=False)
        err = srv.stop()
        for p in procs:
            p.wait(5)
    assert "unknown message" not in err, err


def ssid_text(t):
    """ui/wpa.h wpa_ssid_text: wpa_supplicant's escaped SSIDs shown decoded."""
    src = os.path.join(t, "ssid.c")
    write(src, '#include <stdio.h>\n#include <string.h>\n#include "wpa.h"\n'
               'int main(int c, char **v) { char o[140]; wpa_ssid_text(v[1], o, sizeof o); puts(o); return 0; }\n')
    exe = os.path.join(t, "ssid")
    subprocess.run(["cc", "-Wall", "-Werror", "-I", os.path.join(REPO, "ui"), "-o", exe, src], check=True)
    for esc, want in (('Q\\"uote', 'Q"uote'), ("a\\\\b", "a\\b"), ("Caf\\xc3\\xa9", "Café"),
                      ("tab\\there", "tab?here"), ("bad\\xff", "bad\\xff"), ("cut\\xc3", "cut\\xc3"),
                      ("Home", "Home")):
        got = subprocess.run([exe, esc], capture_output=True, text=True).stdout.rstrip("\n")
        assert got == want, (esc, got, want)


def main():
    if not shutil.which("cc"):
        print("ui self-test SKIPPED: no host cc")
        return 0
    r = subprocess.run(["bash", os.path.join(REPO, "ui", "build.sh"), "host"], capture_output=True, text=True)
    if r.returncode != 0:
        if "curl" in r.stderr and not os.path.exists(os.path.join(REPO, "work", "src", "lvgl")):
            print("ui self-test SKIPPED: LVGL download failed")
            return 0
        sys.stderr.write(r.stdout[-2000:] + r.stderr[-4000:])
        return 1
    with tempfile.TemporaryDirectory(dir="/tmp") as t:      # short paths: socket name limit
        ssid_text(t)
        run(t)
    print("ui self-test OK" + ("" if os.path.isdir(FONTS) else " (without TTF fonts)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
