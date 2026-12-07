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
  preset and closes it; it reopens on the main page. Keys page: a key's action chosen and stored;
  a soft key set to app:NAME starts or focuses that app through the launcher.
- settings: starts on its top page; "Info" opens the Info page (Back key returns); "Check for updates"
  runs `apk update` and `apk upgrade --simulate` (fake apk), shows "Install 2 updates", which runs
  `apk upgrade`; no wake-ups while idle.
Fonts: work/src/fonts/x/usr/share/fonts if present (Alpine font-dejavu, font-awesome-free), else LVGL's
built-in font. Skipped without a host cc or when the LVGL download fails.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, HERE)
import test_einkd as T  # noqa: E402

BIN = os.path.join(REPO, "work", "ui", "host")
FONTS = os.path.join(REPO, "work", "src", "fonts", "x", "usr", "share", "fonts")
BAR = 64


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


def run(t):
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
    srv = T.Server(exe, t)
    env = dict(srv.env, B6_SYS=sysd, B6_APPS=apps, B6_LAUNCH_LOG=os.path.join(t, "apps.log"))
    if os.path.isdir(FONTS):
        env["B6_FONT_DIR"] = FONTS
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
        srv.tap(40 + 238, BAR + 40 + 170)
        wait_for(lambda: "einkctl show" in focused(), what="app started by the launcher")
        time.sleep(0.5)
        srv.drain()
        assert open(mark).read() == "x\n"
        wait_for(lambda: bar_px(300, 772) != title_home, 5, "status bar title change")

        # Home: launcher back; second tap: focus the running app, no second start
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher after Home")
        srv.drain()
        srv.tap(40 + 238, BAR + 40 + 170)
        wait_for(lambda: "einkctl show" in focused(), what="running app focused")
        assert open(mark).read() == "x\n", "app started twice"
        assert einkctl("list").count("einkctl show") == 1

        # battery: sysfs change shows within the 5 s poll
        write(sysd + "/sys/class/power_supply/battery/capacity", "12\n")
        srv.key(T.KEY_HOME)
        wait_for(lambda: bar_px(900, T.W) != batt, 8, "battery change in the status bar")

        # overlay: tap on the bar opens it below the bar; "Magazine" (right column, first row) sets
        # the profile of the app in front and closes the overlay
        srv.tap(40 + 238, BAR + 40 + 170)                  # the "Show" app to the front again
        wait_for(lambda: "einkctl show" in focused(), what="app in front")
        srv.tap(500, 30)
        wait_for(lambda: "overlay 1072x" in einkctl("list") and
                 next(l for l in einkctl("list").splitlines() if " overlay " in l).endswith(" visible"), what="overlay open")
        ovl = lambda: next(l for l in einkctl("list").splitlines() if " overlay " in l)
        # layout of ui/overlay.c (overlay coordinates): main page presets y 72..143, buttons y 158..237;
        # advanced page rows from y 72 (86 px apart), Back/Close at y 932..1011
        wait_for(lambda: " overlay 1072x262+" in ovl(), what="main page height")
        srv.drain()
        srv.tap(190, BAR + 198)                            # Advanced...
        wait_for(lambda: " overlay 1072x1036+" in ovl(), what="advanced page height")
        time.sleep(0.5)
        ups = srv.drain(0.5)                               # the new page as GC16 (DU left the old one)
        assert any("mode=0x4 " in u for u in ups), ups
        srv.tap(556, BAR + 108)                            # Waveform: A2
        wait_for(lambda: focused().endswith("profile=custom"), what="custom from the waveform row")
        assert "mode=extreme" in einkctl("app-policy")
        assert ovl().endswith(" visible"), "overlay closed"
        srv.tap(300, BAR + 970)                            # Back
        wait_for(lambda: " overlay 1072x262+" in ovl(), what="back to the main page")
        time.sleep(0.5)
        srv.tap(330, BAR + 108)                            # preset Magazine
        wait_for(lambda: focused().endswith("profile=magazine"), what="profile set from the overlay")
        wait_for(lambda: ovl().endswith("+0+64"), what="overlay closed")
        srv.tap(500, 30)                                   # reopen: advanced, close, reopen = main
        wait_for(lambda: ovl().endswith(" visible"), what="overlay open again")
        srv.tap(190, BAR + 198)
        wait_for(lambda: " overlay 1072x1036+" in ovl(), what="advanced page again")
        time.sleep(0.5)
        srv.tap(800, BAR + 970)                            # Close on the advanced page
        wait_for(lambda: ovl().endswith("+0+64") and " overlay 1072x262+" in ovl(), what="closed on main")

        # Keys page: key 5's row opens the choice page; "Next page" stores 5=next, back on the keys page
        srv.tap(500, 30)
        wait_for(lambda: ovl().endswith(" visible"), what="overlay open for keys")
        srv.tap(400, BAR + 198)                            # Keys...
        wait_for(lambda: " overlay 1072x606+" in ovl(), what="keys page height")
        time.sleep(0.5)
        srv.tap(700, BAR + 450)                            # Key 5 (right)
        wait_for(lambda: " overlay 1072x606+" not in ovl(), what="choice page")
        time.sleep(0.5)
        srv.tap(536, BAR + 296)                            # System, 3rd row, middle: Next page
        wait_for(lambda: "5=next" in einkctl("keys"), what="key 5 = next")
        wait_for(lambda: " overlay 1072x606+" in ovl(), what="back on the keys page")
        srv.tap(800, BAR + 540)                            # Close
        wait_for(lambda: ovl().endswith("+0+64"), what="closed from the keys page")

        # a soft key set to app:NAME: the launcher starts or focuses that app
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher before app key")
        assert "4=app:Show" in einkctl("keys", "4=app:Show")
        srv.key(T.KEY_VOLDOWN)
        wait_for(lambda: "einkctl show" in focused(), what="app from a soft key")
        assert open(mark).read() == "x\n", "running app started again"
        srv.key(T.KEY_HOME)
        wait_for(lambda: "launcher" in focused(), what="launcher")

        # Settings app (fake apk: logs its arguments, two upgrades available)
        apklog = os.path.join(t, "apk.log")
        fake = os.path.join(t, "fake-apk")
        write(fake, "#!/bin/sh\necho \"$*\" >> %s\n"
              "case \"$*\" in *simulate*) echo '(1/2) Upgrading a (1-r0 -> 1-r1)'; "
              "echo '(2/2) Upgrading b (2-r0 -> 2-r1)';; *) echo ok;; esac\n" % apklog)
        os.chmod(fake, 0o755)
        senv = dict(env, B6_APK=fake, B6_ROOT_FS=t)
        procs.append(subprocess.Popen([os.path.join(BIN, "b6-settings")], env=senv))
        wait_for(lambda: " settings " in einkctl("list") and "settings" in focused(), what="settings app")
        time.sleep(1.0)
        srv.drain()
        top_px = srv.screen()[(BAR + 160) * T.W + 500]
        srv.tap(500, BAR + 160)                            # Info
        time.sleep(1.0)
        ups = srv.drain(0.5)
        assert any("mode=0x4 " in u for u in ups), ups     # new page: full refresh
        srv.tap(250, BAR + 745)                            # Check for updates
        wait_for(lambda: os.path.exists(apklog) and "upgrade --simulate" in open(apklog).read(), what="apk check")
        time.sleep(1.0)
        assert open(apklog).read() == "update\nupgrade --simulate\n", open(apklog).read()
        srv.tap(800, BAR + 745)                            # Install 2 updates
        wait_for(lambda: open(apklog).read().endswith("upgrade\n") and open(apklog).read().count("\n") == 3,
                 what="apk upgrade")
        time.sleep(0.5)
        spid = procs[-1].pid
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
        err = srv.stop()
        for p in procs:
            p.wait(5)
    assert "unknown message" not in err, err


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
        run(t)
    print("ui self-test OK" + ("" if os.path.isdir(FONTS) else " (without TTF fonts)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
