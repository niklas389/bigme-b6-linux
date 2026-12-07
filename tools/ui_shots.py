#!/usr/bin/env python3
"""Screenshots of the system apps as the panel shows them (docs/ui-design.md), without the device.

Runs host einkd on a fake panel with the fake system of tools/tests/test_ui.py (battery 73 %, WiFi
"Home"), the real app list (rootfs/overlay/usr/share/b6/apps, nothing started), a sample last book
(title, author, 42 %, a drawn cover) and the host builds of the LVGL apps (bash ui/build.sh host), and writes one gray
PNG of the whole panel (1072x1448) per screen:
  home      status bar + launcher
  quick     the overlay's quick panel (einkctl overlay open)
  power     the power menu (einkctl overlay power)
  settings-N  Settings, top page (settings) and its entries 0..5 (WiFi, Display and light, Sleep and
            power, Date and time, Soft keys, Info; B6_SETTINGS_OPEN)
  off       the Shutdown screen with text (b6-screen)

Usage: tools/ui_shots.py OUTDIR [NAME...]   (default: all)
Fonts: work/src/fonts (as the UI test). Self-test: tools/tests/test_ui_shots.py.
"""
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "tests"))
import test_einkd as T  # noqa: E402
import test_ui as U  # noqa: E402

NAMES = ["home", "quick", "power", "settings"] + ["settings-%d" % i for i in range(6)] + ["off"]


def shots(outdir, names=None):
    names = names or NAMES
    for n in names:
        if n not in NAMES:
            raise SystemExit("unknown screen: " + n)
    os.makedirs(outdir, exist_ok=True)
    written = []
    with tempfile.TemporaryDirectory() as t:
        _, ctl, _, _, _, _, _, wifi_mark, srv, env, _, _, _ = U.setup(t)
        apps = os.path.join(t, "shot-apps")
        os.makedirs(apps)
        src = os.path.join(HERE, "..", "rootfs", "overlay", "usr", "share", "b6", "apps")
        for f in sorted(os.listdir(src)):
            lines = [l if not l.startswith("exec=") else "exec=true" for l in open(os.path.join(src, f)).read().splitlines()]
            U.write(os.path.join(apps, f), "\n".join(lines) + "\n")
        book = os.path.join(t, "lastbook")
        U.write(book, "path=/root/Books/The Hobbit.epub\ntitle=The Hobbit, or There and Back Again\n"
                      "author=J. R. R. Tolkien\npercent=42\n")
        U.png(book + ".png", 300, 450, lambda x, y: 0 if 8 <= x < 292 and 8 <= y < 442 and (y < 150 or y > 400 or
                                                                                         (x // 30 + y // 30) % 2) else 230)
        env = dict(env, B6_APPS=apps, B6_LASTBOOK=book, B6_OPEN_REQUEST=os.path.join(t, "open"))
        procs = []

        def einkctl(*a):
            return subprocess.run([ctl, *a], env=srv.env, capture_output=True, text=True, timeout=10).stdout

        def start(prog, *args, extra=None):
            e = dict(env, **(extra or {}))
            p = subprocess.Popen([os.path.join(U.BIN, prog), *args], env=e, stderr=subprocess.DEVNULL)
            procs.append(p)
            return p

        def settle():
            time.sleep(1.0)
            srv.drain(0.5)

        def save(name):
            scr = srv.screen()
            path = os.path.join(outdir, name + ".png")
            U.png(path, T.W, T.H, lambda x, y: scr[y * T.W + x])
            written.append(path)

        try:
            start("b6-statusbar")
            start("b6-launcher")
            start("b6-overlay")
            U.wait_for(lambda: " overlay " in einkctl("list") and " launcher " in einkctl("list"), what="apps")
            settle()
            if "home" in names:
                save("home")
            for name, arg in (("quick", "open"), ("power", "power")):
                if name in names:
                    einkctl("overlay", arg)
                    settle()
                    save(name)
                    einkctl("overlay", "close")
                    settle()
            for name in names:
                if not name.startswith("settings"):
                    continue
                extra = {"B6_SETTINGS_OPEN": name.split("-")[1]} if "-" in name else {}
                if name == "settings-0":                   # WiFi on: the fake networks of test_ui
                    os.makedirs(os.path.dirname(wifi_mark), exist_ok=True)
                    U.write(wifi_mark, "")
                p = start("b6-settings", extra=extra)
                U.wait_for(lambda: " settings " in einkctl("list"), what="settings")
                if name == "settings-0":
                    time.sleep(3)                          # status and scan results (2 s poll)
                settle()
                save(name)
                p.terminate()
                p.wait()
                settle()
            if "off" in names:
                p = start("b6-screen", "-i", "eb0d", "Switched off", "Hold the power key to start")
                U.wait_for(lambda: " screen " in einkctl("list"), what="b6-screen")
                settle()
                save("off")
                p.terminate()
                p.wait()
        finally:
            for p in procs:
                if p.poll() is None:
                    p.terminate()
                    p.wait()
            srv.stop()
    return written


def main():
    if len(sys.argv) < 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    for p in shots(sys.argv[1], sys.argv[2:]):
        print(p)
    return 0


if __name__ == "__main__":
    sys.exit(main())
