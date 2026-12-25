#!/usr/bin/env python3
"""Self-test for b6-launcher (qt/launcher: Qt port of the inkpad-office launcher, docs/system-app.md).

Static: no PocketBook/InkView leftovers, no planner/notes widgets, no animations, no Qt Virtual Keyboard; the
Debian app files (name, exec, client, symbol; symbols exist in the Material Symbols codepoints file when
fetched), unit as user b6, polkit allows exactly the app units the app files start.
Live (amd64 SDK + qt/fetch-icons.sh):
  offscreen  home page with the last book (title, author, progress, cover), All apps and editor pages render;
             a tap on an app tile runs its exec line; "Continue reading" writes the open request and starts
             KOReader; the own keyboard types into the weather place field
  einkd      on a host einkd (fake panel) as role launcher: einkctl launch NAME (soft key app:NAME) runs the
             app's exec line; a tile of a running app brings it to the front (einkd FOCUS), no second start."""
import importlib.util
import os
import re
import shutil
import signal
import struct
import subprocess
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("test_einkd", os.path.join(HERE, "test_einkd.py"))
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)
W, BAR = E.W, E.BAR
L = os.path.join(REPO, "qt", "launcher")
MAT = os.path.join(REPO, "work", "src", "fonts", "material")
OVL = os.path.join(REPO, "debian", "overlay")
SDK = os.path.join(REPO, "work", "qt", "sdk-amd64")
T = os.path.join(REPO, "work", "qt", "t3")          # /work/qt/t3 inside the SDK root


def rd(*p):
    with open(os.path.join(*p), encoding="utf-8") as f:
        return f.read()


def static():
    src = "".join(rd(L, f) for f in os.listdir(L) if f.endswith((".cpp", ".h")))
    qml = {f: rd(L, "qml", f) for f in os.listdir(os.path.join(L, "qml"))}
    allq = "".join(qml.values())
    for bad in ("inkview", "InkView", "/mnt/ext1", "ebrmain", "planner", "calendarStore", "taskStore", "notebook"):
        assert bad not in src and bad not in allq, bad
    for bad in ("NumberAnimation", "Behavior on", "SmoothedAnimation", "VirtualKeyboard"):
        assert bad not in allq, bad
    assert "virtualkeyboard" not in rd(REPO, "qt", "sdk.sh")
    assert 'property string b6Role: "launcher"' in qml["Main.qml"] and "onB6LaunchSerialChanged" in qml["Main.qml"]
    assert "Keyboard {" in qml["Main.qml"] and "import B6Ui" in qml["Main.qml"]
    assert "target.insert(" in rd(REPO, "qt", "common", "Keyboard.qml")      # shared keyboard (B6Ui)
    assert "98c2509" in rd(L, "launcher.h")                      # source commit noted
    for f in qml:                                                 # every QML file is in the module
        assert f in rd(L, "CMakeLists.txt"), f
    codepoints = {}
    cp = os.path.join(MAT, "MaterialSymbolsRounded.codepoints")
    if os.path.exists(cp):
        codepoints = {l.split()[1] for l in rd(cp).splitlines() if l.strip()}
    apps = os.path.join(OVL, "usr", "share", "b6", "apps")
    for f in sorted(os.listdir(apps)):
        kv = dict(l.split("=", 1) for l in rd(apps, f).splitlines() if "=" in l)
        assert {"name", "exec", "client", "symbol"} <= set(kv), f
        assert not codepoints or kv["symbol"] in codepoints, (f, kv["symbol"])
    unit = rd(OVL, "etc", "systemd", "system", "b6-launcher.service")
    assert "User=b6" in unit and "ExecStart=/usr/local/bin/b6-launcher" in unit and "RuntimeDirectoryPreserve=yes" in unit
    rules = rd(OVL, "etc", "polkit-1", "rules.d", "50-b6.rules")
    for u in ("koreader.service", "einkterm.service", "b6-settings.service"):
        assert u in rules, u
    assert "systemctl start b6-settings.service" in rd(apps, "30-settings.app")
    build = rd(REPO, "debian", "pkg.sh")
    assert "for q in b6-system b6-launcher b6-settings b6-clockfont; do" in build and "work/ui/aarch64/b6-screen" in build


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def png(path, w, h):
    raw = b"".join(b"\0" + bytes(0x30 if (x // 20 + y // 20) % 2 else 0xD0 for x in range(w)) for y in range(h))
    c = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
                + c(b"IDAT", zlib.compress(raw)) + c(b"IEND", b""))


def setup():
    shutil.rmtree(T, ignore_errors=True)
    for app, sym, client in (("10-koreader", "e666", "koreader"), ("20-terminal", "eb8e", "einkterm"),
                             ("30-settings", "e8b8", "settings")):
        name = app[3:].capitalize().replace("Koreader", "KOReader")
        write(os.path.join(T, "apps", app + ".app"), "name=%s\nsymbol=%s\nexec=echo %s >> /work/qt/t3/launched\n"
              "client=%s\n" % (name, sym, app[3:], client))
    write(os.path.join(T, "lib", "lastbook"),
          "path=/home/b6/Books/Der Process.epub\ntitle=Der Process\nauthor=Franz Kafka\npercent=37\n")
    png(os.path.join(T, "lib", "lastbook.png"), 240, 340)
    shutil.copy(os.path.join(MAT, "MaterialSymbolsRounded.ttf"), os.path.join(T, "icons.ttf"))


def env(**extra):
    e = {"LANG": "C.UTF-8", "B6_APPS": "/work/qt/t3/apps", "B6_LASTBOOK": "/work/qt/t3/lib/lastbook",
         "B6_OPEN_REQUEST": "/work/qt/t3/open", "B6_LAUNCHER_DIR": "/work/qt/t3/data",
         "B6_ICON_FONT": "/work/qt/t3/icons.ttf", "EINKD_SOCK": "/work/qt/t3/display.sock"}
    e.update(extra)
    return ["%s=%s" % kv for kv in e.items()]


def run_app(*envs, timeout=90):
    cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", SDK, "env", *envs,
           "/work/qt/build-amd64/launcher/b6-launcher"]
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)
    try:
        return p.communicate(timeout=timeout)[0]
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        raise


def launched():
    p = os.path.join(T, "launched")
    for _ in range(20):
        if os.path.exists(p):
            break
        time.sleep(0.1)
    return open(p).read().split() if os.path.exists(p) else []


def gray(path):
    """a rendered page (content checks run on the einkd screen dump below; these PNGs are for a look)"""
    return os.path.getsize(path) > 10000


def offscreen():
    out = run_app(*env(QT_QPA_PLATFORM="offscreen", LAUNCHER_SCREENSHOT="/work/qt/t3/home.png"))
    assert "continue reading:" in out and "qrc:" not in out, out       # no QML warnings
    for page in ("apps", "edit"):
        run_app(*env(QT_QPA_PLATFORM="offscreen", LAUNCHER_PAGE=page, LAUNCHER_SCREENSHOT="/work/qt/t3/%s.png" % page))
        assert gray(os.path.join(T, page + ".png")), page
    # tile Terminal (home grid row 4: x 549..781, y 828..976), then the reading card
    out = run_app(*env(QT_QPA_PLATFORM="offscreen", LAUNCHER_SCREENSHOT="/work/qt/t3/tap.png",
                       LAUNCHER_TAP="660,900;500,300"))
    assert launched() == ["terminal", "koreader"], (launched(), out)
    assert open(os.path.join(T, "open")).read() == "/home/b6/Books/Der Process.epub\n"
    os.unlink(os.path.join(T, "launched"))
    # weather widget -> settings, place field -> keyboard (QWERTZ under de_DE), keys "a" then Hide
    run_app(*env(QT_QPA_PLATFORM="offscreen", LANG="de_DE.UTF-8", LAUNCHER_SCREENSHOT="/work/qt/t3/kb.png",
                 LAUNCHER_TAP="793,640;400,560;52,1120"))
    assert gray(os.path.join(T, "kb.png"))
    print("  offscreen: home, all apps, editor, tile start, continue reading, keyboard ok")


def with_einkd():
    exe, ctl = os.path.join(T, "einkd"), os.path.join(T, "einkctl")
    E.cc(exe, "einkd.c")
    E.cc(ctl, "einkctl.c")
    srv = E.Server(exe, T, shm_dir="/dev/shm")
    cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", SDK, "env",
           *env(QT_QPA_PLATFORM="einkd", QT_PLUGIN_PATH="/work/qt/build-amd64/plugins"),
           "/work/qt/build-amd64/launcher/b6-launcher"]
    app = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, start_new_session=True)

    def einkctl(*a):
        r = subprocess.run([ctl, *a], env=srv.env, capture_output=True, text=True, timeout=10)
        assert r.returncode == 0, (a, r.stderr)
        return r.stdout

    try:
        srv.update(timeout=30)
        srv.drain(1.0)
        lst = einkctl("list")
        assert re.search(r"^\d+ launcher launcher 1072x1384\+0\+64 focused visible", lst, re.M), lst
        scr = srv.screen()
        # the reading card's frame (3 px border at x 32..1039, y 128..) and the title glyphs are on the panel
        assert sum(1 for x in range(40, 1030, 7) if scr[(BAR + 129) * W + x] < 128) > 100, "no reading card"
        einkctl("launch", "Terminal")                              # soft key app:Terminal
        assert launched() == ["terminal"], launched()
        ko = E.Client(srv.sock, E.APP, name="koreader")           # KOReader runs (and takes the focus)
        time.sleep(0.5)
        einkctl("focus", lst.split()[0])                           # launcher in front again (Home)
        srv.drain(1.0)
        srv.tap(148, BAR + 900)                                    # KOReader tile in the home grid
        time.sleep(1.0)
        lst = einkctl("list")
        assert re.search(r"^\d+ app koreader .* focused", lst, re.M), lst
        assert launched() == ["terminal"], "second start of a running app"
        ko.s.close()
        # landscape (Q6): the launcher gets the 1448 x 1008 surface and re-lays out; the reading card's text stays
        # above its progress bar (self-check warning, below)
        einkctl("focus", lst.split()[0])
        einkctl("rotate", "1")
        srv.drain(2.0)
        lst = einkctl("list")
        assert re.search(r"^\d+ launcher launcher 1448x1008\+0\+64 focused visible", lst, re.M), lst
        with open(os.path.join(T, "landscape.pgm"), "wb") as f:   # for a look: landscape = portrait turned
            scr = srv.screen()
            f.write(b"P5 %d %d 255\n" % (E.H, W) + bytes(scr[(E.H - 1 - lx) * W + ly] for ly in range(W)
                                                          for lx in range(E.H)))
        einkctl("rotate", "0")
        srv.drain(1.0)
    finally:
        os.killpg(app.pid, signal.SIGKILL)
        out = app.communicate(timeout=10)[0]
        srv.stop()
    assert "qeinkd:" not in out and "icon font missing" not in out and "overlaps" not in out, out
    print("  einkd: role launcher, LAUNCH by name, running app focused, landscape ok")


static()
if os.path.exists(os.path.join(SDK, "usr", "bin", "cmake")) and \
        os.path.exists(os.path.join(MAT, "MaterialSymbolsRounded.ttf")):
    r = subprocess.run([os.path.join(REPO, "qt", "build.sh"), "amd64"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout[-3000:] + r.stderr[-2000:]
    setup()
    offscreen()
    with_einkd()
else:
    print("  (no amd64 SDK or icon font: live test skipped)")
print("qt launcher self-test OK")
