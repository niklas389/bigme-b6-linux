#!/usr/bin/env python3
"""Self-test for the einkd Qt platform plugin (qt/qpa, docs/system-app.md Q1).

Host einkd (fake panel, touch FIFO, screen dump; helpers from test_einkd.py) with the Q1 test app
(qt/einktest) built in the amd64 SDK (qt/sdk.sh amd64) and run in it with QT_QPA_PLATFORM=einkd. Surfaces live
in /dev/shm, which the host and the SDK chroot share. Checks: surface below the bar, first frame -> focus GC16
with the QML content (border, gray steps in order), tap -> partial update in the window's class (not GC16), tap
on "Full" -> b6RefreshNext -> GC16, soft key -> Qt key, sleep handshake (b6Sleeping, sleep screen drawn before
einkctl sleep returns), Back -> the app quits. Static checks without the SDK."""
import importlib.util
import os
import shutil
import signal
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("test_einkd", os.path.join(HERE, "test_einkd.py"))
E = importlib.util.module_from_spec(spec)
spec.loader.exec_module(E)
W, BAR = E.W, E.BAR


def rd(*p):
    with open(os.path.join(REPO, *p)) as f:
        return f.read()


def static():
    c, h = rd("qt", "qpa", "qeinkd.cpp"), rd("qt", "qpa", "qeinkd.h")
    assert "QDpi logicalBaseDpi() const override { return QDpi(300, 300); }" in h   # dpr 1: pixel tokens
    assert "return QImage::Format_ARGB32_Premultiplied;" in h                   # rounded corners not black
    assert "SOCK_SEQPACKET | SOCK_CLOEXEC" in c and "EINKD_PROTO_VERSION" in c
    assert "w->setProperty(\"b6RefreshNext\", QString())" in c                    # one-shot class
    assert "if (m_sleepPending) sendSleepReady();" in c                           # answer after the sleep frame
    assert "qBound(100u, m->sleep.deadline_ms / 2, 1500u)" in c                   # and in time without one
    assert "role != EINKD_ROLE_STATUSBAR" in c                                    # the bar never takes keys
    assert "_Static_assert static_assert" in rd("einkd", "einkd_proto.h")
    assert "Behavior" not in rd("qt", "einktest", "Main.qml")


class App:
    def __init__(self, sdk, sock):
        cmd = ["python3", os.path.join(REPO, "tools", "debian_toolroot.py"), "run", sdk, "env",
               "QT_QPA_PLATFORM=einkd", "QT_PLUGIN_PATH=/work/qt/build-amd64/plugins", "EINKD_SOCK=" + sock,
               "LANG=C.UTF-8", "QT_LOGGING_RULES=qt.qpa.*=false",
               "/work/qt/build-amd64/einktest/b6-qt-einktest"]
        self.p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                  start_new_session=True)
        self.lines, self.cv = [], threading.Condition()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            with self.cv:
                self.lines.append(line.strip())
                self.cv.notify_all()

    def wait(self, text, timeout=10):
        end = time.time() + timeout
        with self.cv:
            while not any(text in l for l in self.lines):
                if not self.cv.wait(end - time.time()) and time.time() >= end:
                    raise AssertionError("app did not print %r; output: %s" % (text, self.lines))
        return True


def live(sdk):
    tmp = os.path.join(REPO, "work", "qt", "t")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    exe, ctl = os.path.join(tmp, "einkd"), os.path.join(tmp, "einkctl")
    E.cc(exe, "einkd.c")
    E.cc(ctl, "einkctl.c")
    app = App(sdk, "/work/qt/t/display.sock")                      # before einkd, as at boot: the plugin waits
    time.sleep(1.5)
    assert app.p.poll() is None, app.lines
    kbd = os.path.join(tmp, "kbd7")
    os.mkfifo(kbd)
    srv = E.Server(exe, tmp, shm_dir="/dev/shm", env={"EINKD_KBD": os.path.join(tmp, "kbd?")})
    try:
        u = srv.gc16(timeout=20)                                   # first frame: focus GC16
        scr = srv.screen()
        px = lambda x, y: scr[(BAR + y) * W + x]                   # app coordinates (surface below the bar)
        assert px(96 + 2, 96 + 150) == 0, "left box border not black"
        assert px(300, 96 + 40) == 255, "left box not white"
        assert scr[(BAR // 2) * W + 500] == 255, "status bar area drawn by the app"
        # gray steps: 8 squares of 110 px from x 96; find their row and check the order
        row = next(y for y in range(500, 1000) if px(96 + 55, y) == 0 and 60 < px(96 + 55 + 3 * 110, y) < 200)
        g = [px(96 + 55 + i * 110, row + 20) for i in range(8)]
        assert g == sorted(g) and len(set(g)) == 8, g
        srv.tap(300, BAR + 300)                                    # "Tap": default class
        app.wait("tap 1")
        u = srv.update()
        assert "mode=0x4 " not in u, "plain tap became a GC16: " + u
        srv.drain()
        scr = srv.screen()
        assert px(300, 96 + 40) == 0, "left box not black after the tap"
        srv.tap(776, BAR + 300)                                    # "Full": b6RefreshNext = full
        app.wait("full 1")
        u = srv.update()
        assert "mode=0x4 " in u, "requested full refresh was not a GC16: " + u
        srv.drain()
        srv.key(E.KEY_MENU)
        app.wait("key Menu")
        kw = os.open(kbd, os.O_WRONLY)                             # external keyboard (EINKD_KEY)
        def key(code, v):
            os.write(kw, struct.pack("<qqHHi", 0, 0, 1, code, v))
        key(30, 1); key(30, 0)
        app.wait("key text a")
        key(42, 1); key(3, 1); key(3, 0); key(42, 0)               # Shift+2: @
        app.wait("key text @")
        key(29, 1); key(46, 1)                                     # Ctrl+C: a shortcut, no text
        app.wait("mods %d key %d" % (0x04000000, ord("C")))
        assert not any("text c" in l for l in app.lines), app.lines
        key(46, 0); key(29, 0)
        os.close(kw)
        srv.drain()
        r = subprocess.run([ctl, "sleep"], env=srv.env, capture_output=True, text=True, timeout=10)
        assert r.returncode == 0, r.stderr
        app.wait("sleeping true")
        scr = srv.screen()
        assert px(300, 96 + 40) == 255 and px(96 + 2, 96 + 150) == 255, "sleep screen not on the panel"
        subprocess.run([ctl, "resume"], env=srv.env, check=True, capture_output=True, timeout=10)
        app.wait("sleeping false")
        srv.drain(0.5)
        srv.key(E.KEY_BACK)
        assert app.p.wait(timeout=15) == 0, app.lines
    finally:
        if app and app.p.poll() is None:
            os.killpg(app.p.pid, signal.SIGKILL)   # the app runs inside unshare's namespaces
        err = srv.stop()
    assert "qeinkd:" not in " ".join(app.lines), app.lines
    print("  plugin on host einkd (started after the app) ok (%d app lines)" % len(app.lines))


static()
sdk = os.path.join(REPO, "work", "qt", "sdk-amd64")
if os.path.exists(os.path.join(sdk, "usr", "bin", "cmake")):
    r = subprocess.run([os.path.join(REPO, "qt", "build.sh"), "amd64"], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout[-3000:] + r.stderr[-2000:]
    live(sdk)
else:
    print("  (no work/qt/sdk-amd64: live test skipped)")
print("qt qpa self-test OK")
