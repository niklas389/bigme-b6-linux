#!/usr/bin/env python3
"""Self-test for einkd/ (display server, protocol v2).

1. Host build of einkd.c with -DEINKD_SELFTEST: rotation, coalescing, mode switch, REGAL fallback, KMS stock
   dither 3 vs tools/eink_frames.py,
   no delayed clean (driver clean_a2 switch per app), hold/noclean (sleep), profiles, double-buffer invariant.
2. Host einkd (fake panel -F, touch from a FIFO, screen dump) with a Python protocol client:
   surfaces and layout, composition, damage -> waveform, focus and visibility, status bar hidden by
   a full-screen app, touch and key routing, Home/launcher, sleep handshake, einkctl commands.
3. einkterm: parser/font/keyboard self-test; host run on einkd: text on the screen, keyboard taps
   and soft keys -> bytes on the pty.
4. Cross build with einkd/build.sh (skipped without aarch64-linux-gnu-gcc).
"""
import mmap
import os
import re
import select
import shutil
import signal
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "einkd")
W, H, PH, BAR = 1072, 1448, 1072, 64
MAGIC = 0x324B4945
HELLO, DAMAGE, SLEEP_READY, CTL = 1, 2, 3, 4
CONFIGURE, VISIBLE, HIDDEN, INPUT, PREPARE_SLEEP, RESUMED, CTL_REPLY, FOCUS, PROFILE, LAUNCH, PAGE, ORIENT = \
    range(0x81, 0x8D)
KBKEY = 0x8D
FL_KEYS = 16
SET_PROFILE = 5
APP, LAUNCHER, STATUSBAR, CONTROL, OVERLAY = 1, 2, 3, 4, 5
FL_FULLSCREEN, FL_SLEEP, FL_PROFILE, FL_ROTATES = 1, 2, 4, 8
P_DEFAULT, P_MAGAZINE, P_COMIC, P_VIDEO, P_BACK, PERSIST = 0, 1, 2, 3, 0xFFFF, 1
RF_AUTO, RF_FULL, RF_PARTIAL, RF_UI, RF_FAST, RF_A2 = range(6)
EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
SLOT, TRACK, PX, PY, BTN_TOUCH = 0x2F, 0x39, 0x35, 0x36, 330
KEY_HOME, KEY_BACK, KEY_MENU, KEY_VOLUP, KEY_VOLDOWN = 102, 158, 139, 115, 114
KEY_PAGEUP, KEY_PAGEDOWN, KEY_MACRO1 = 104, 109, 0x290


def cc(out, src, *extra):
    subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", *extra, "-o", out,
                    os.path.join(SRC, src), "-lm"], check=True)


def panel(x, y, w, h):
    """screen rect -> the area einkd -F prints (landscape driver layer)"""
    x1, y1 = x + w - 1, y + h - 1
    return "(%d,%d)~(%d,%d)" % (y, PH - 1 - x1, y1, PH - 1 - x)


FULL = "area=" + panel(0, 0, W, H)


class Server:
    def __init__(self, exe, tmp, *args, env=None, shm_dir=None):
        """shm_dir: where einkd creates surfaces (default tmp; /dev/shm for clients in a chroot,
        test_qt_qpa.py)"""
        self.sock = os.path.join(tmp, "display.sock")
        self.dump = os.path.join(tmp, "screen")
        self.touch = os.path.join(tmp, "touch")
        if not os.path.exists(self.touch):
            os.mkfifo(self.touch)
        if os.path.exists(self.dump):
            os.unlink(self.dump)
        self.state = os.path.join(tmp, "policies")
        self.af = os.path.join(tmp, "anti_flicker")             # stand in for the driver's debugfs switches
        self.ca = os.path.join(tmp, "clean_a2")
        self.keys = os.path.join(tmp, "b6-keys.conf")           # soft key actions (absent: defaults)
        self.actions = os.path.join(tmp, "actions")             # sleep/light commands append here
        self.env = dict(os.environ, EINKD_SOCK=self.sock, EINKD_SHM_DIR=shm_dir or tmp, EINKD_DUMP=self.dump,
                        EINKD_STATE=self.state, EINKD_ANTI_FLICKER=self.af, EINKD_CLEAN_A2=self.ca,
                        EINKD_KEYS=self.keys, EINKD_SLEEP_CMD="echo sleep >> " + self.actions,
                        EINKD_LIGHT_CMD="echo light >> " + self.actions,
                        EINKD_POWER_CONF=os.path.join(tmp, "b6-power.conf"),   # absent: no auto sleep
                        EINKD_AUTOSLEEP_CMD="echo autosleep >> " + self.actions, EINKD_IDLE_UNIT_MS="400",
                        **{"EINKD_SLEEP_SCREEN": "keep", **(env or {})})   # own sleep screen: test_sleep_screen
        for f in (self.af, self.ca):
            with open(f, "w") as fh:
                fh.write("0\n")
        self._buf = b""
        self.p = subprocess.Popen([exe, "-F", "-n", "-i", self.touch, *args], env=self.env,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if os.path.exists(self.sock):
                break
            time.sleep(0.02)
        self.tw = os.open(self.touch, os.O_WRONLY)

    def _line(self, timeout):
        """next stdout line or None; reads the pipe directly (a buffered reader would hide lines
        that arrived together from select)"""
        end = time.time() + timeout
        while b"\n" not in self._buf:
            left = end - time.time()
            if left <= 0 or not select.select([self.p.stdout], [], [], left)[0]:
                return None
            chunk = os.read(self.p.stdout.fileno(), 65536)
            if not chunk:
                return None
            self._buf += chunk
        line, self._buf = self._buf.split(b"\n", 1)
        return line.decode().strip()

    def update(self, timeout=3.0):
        line = self._line(timeout)
        if line is None:
            raise AssertionError("einkd printed no update within %.1f s" % timeout)
        return line

    def drain(self, quiet=0.3):
        """read updates until none comes for `quiet` s; returns them"""
        lines = []
        while (line := self._line(quiet)) is not None:
            lines.append(line)
        return lines

    follow = False   # profile with gray content (magazine, comic): GC16 is followed by the same rect in HD

    def gc16(self, timeout=3.0):
        """a GC16 update (+ its follow-up in the content mode, see `follow`); returns the GC16 line"""
        u = self.update(timeout)
        assert "mode=0x4 " in u, u
        if self.follow:
            v = self.update()
            assert "mode=0xb1 " in v and v.split("area=")[1] == u.split("area=")[1], (u, v)
        return u

    def no_update(self, wait=0.3):
        line = self._line(wait)
        assert line is None, "unexpected update: " + line

    def screen(self):
        with open(self.dump, "rb") as f:
            return f.read()

    def events(self, *evs):
        os.write(self.tw, b"".join(struct.pack("llHHi", 0, 0, t, c, v) for t, c, v in evs))

    def tap(self, x, y, hold=0.05):
        # like fts_ts_b6: tracking ID repeated in every report while down (docs/hardware.md)
        self.events((EV_ABS, TRACK, 7), (EV_ABS, PX, x), (EV_ABS, PY, y), (EV_KEY, BTN_TOUCH, 1),
                    (EV_SYN, 0, 0))
        for _ in range(3):
            self.events((EV_ABS, TRACK, 7), (EV_SYN, 0, 0))
        time.sleep(hold)
        self.events((EV_ABS, TRACK, -1), (EV_KEY, BTN_TOUCH, 0), (EV_SYN, 0, 0))
        time.sleep(0.05)

    def key(self, code):
        self.events((EV_KEY, code, 1), (EV_KEY, code, 0), (EV_SYN, 0, 0))
        time.sleep(0.05)

    def stop(self):
        os.close(self.tw)
        self.p.terminate()
        return self.p.communicate(timeout=5)[1]


class Client:
    def __init__(self, path, role, flags=0, name="test", version=2, refused=False, first=True):
        """first: an app/launcher sends its first frame (a whole-surface damage) right away, as real
        apps do; einkd's focus GC16 waits for that frame (test_first_frame)"""
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.s.connect(path)
        self.s.send(struct.pack("<IHHHHI32s", MAGIC, HELLO, 48, version, role, flags, name.encode()))
        self.mem = None
        if refused:
            assert self.recv()[0] == 0, "connection not closed"
        elif role != CONTROL:
            self.configure()
            if first and role in (APP, LAUNCHER):
                self.damage(0, 0, 0, 0, RF_AUTO)

    def configure(self, timeout=2.0, skip=False):
        """CONFIGURE (map the surface) + ORIENT (self.rot); again after a rotation. skip: other messages
        before it (status bar: VISIBLE, FOCUS) are dropped"""
        t, body = self.recv(timeout)
        while skip and t not in (CONFIGURE, 0):
            t, body = self.recv(timeout)
        assert t == CONFIGURE, t
        self.id, self.x, self.y, self.w, self.h, self.stride, _, shm = struct.unpack("<I6H48s", body)
        self.shm = shm.rstrip(b"\0").decode()
        if self.mem is not None:
            self.mem.close()
        fd = os.open(self.shm, os.O_RDWR)
        self.mem = mmap.mmap(fd, self.stride * self.h)
        os.close(fd)
        self.rot = struct.unpack("<H", self.expect(ORIENT, timeout)[:2])[0]

    def orient(self, timeout=2.0):
        """only ORIENT (rotation with the same layout: no new surface); other messages before it dropped"""
        t, body = self.recv(timeout)
        while t not in (ORIENT, 0):
            assert t != CONFIGURE, "new surface for a rotation with the same size"
            t, body = self.recv(timeout)
        assert t == ORIENT, t
        self.rot = struct.unpack("<H", body[:2])[0]

    def recv(self, timeout=2.0):
        self.s.settimeout(timeout)
        d = self.s.recv(2048)
        if not d:
            return 0, b""
        magic, t, _ = struct.unpack("<IHH", d[:8])
        assert magic == MAGIC
        return t, d[8:]

    def expect(self, want, timeout=2.0):
        t, body = self.recv(timeout)
        assert t == want, "got message 0x%x, want 0x%x" % (t, want)
        return body

    def quiet(self, wait=0.2):
        try:
            t, _ = self.recv(wait)
        except socket.timeout:
            return
        raise AssertionError("unexpected message 0x%x" % t)

    def input(self, timeout=2.0):
        """all INPUT events until a pause, as (type, code, value)"""
        out = []
        while True:
            try:
                t, body = self.recv(timeout if not out else 0.15)
            except socket.timeout:
                break
            assert t == INPUT, "got 0x%x" % t
            n = struct.unpack("<H", body[:2])[0]
            for i in range(n):
                _, _, typ, code, val = struct.unpack("<IIHHi", body[4 + 16 * i:20 + 16 * i])
                out.append((typ, code, val))
        return out

    def fill(self, x, y, w, h, v):
        for yy in range(y, y + h):
            self.mem[yy * self.stride + x:yy * self.stride + x + w] = bytes([v]) * w

    def damage(self, x=0, y=0, w=0, h=0, refresh=RF_AUTO):
        self.s.send(struct.pack("<IHH6H", MAGIC, DAMAGE, 20, x, y, w, h, refresh, 0))

    def focus(self, timeout=2.0):
        """FOCUS message (status bar, overlay) -> (surface id, role, name); profile in self.last_profile"""
        sid, role, _, prof, _, name = struct.unpack("<IHHHH32s", self.expect(FOCUS, timeout))
        self.last_profile = prof
        return sid, role, name.rstrip(b"\0").decode()

    def set_profile(self, profile, flags=0):
        self.s.send(struct.pack("<IHHHH", MAGIC, SET_PROFILE, 12, profile, flags))

    def sleep_ready(self, serial):
        self.s.send(struct.pack("<IHHII", MAGIC, SLEEP_READY, 16, serial, 0))

    def close(self):
        if self.mem is not None:
            self.mem.close()
        self.s.close()


def test_server(exe, ctl, tmp):
    srv = Server(exe, tmp)
    ctl_env = srv.env

    def einkctl(*args, check=True):
        r = subprocess.run([ctl, *args], env=ctl_env, capture_output=True, text=True, timeout=10)
        if check:
            assert r.returncode == 0, (args, r.stderr)
        return r
    try:
        assert einkctl("list").stdout == "profile default\n"

        # app: below the status bar, mapped surface (mode 0600), focus -> VISIBLE + full GC16
        a = Client(srv.sock, APP, FL_SLEEP, "app-a")
        assert (a.x, a.y, a.w, a.h, a.stride) == (0, BAR, W, H - BAR, W)
        assert stat.S_IMODE(os.stat(a.shm).st_mode) == 0o600
        a.expect(VISIBLE)
        assert srv.update().endswith("mode=0x4 dither=0 " + FULL)

        # damage -> rotated layer rect in the requested waveform, surface offset applied
        a.fill(10, 20, 30, 40, 0)
        a.damage(10, 20, 30, 40, RF_FAST)
        line = srv.update()
        assert line.endswith("mode=0xb2 dither=3 area=" + panel(10, 20 + BAR, 30, 40)), line
        scr = srv.screen()
        assert scr[(20 + BAR) * W + 10] == 0 and scr[(20 + BAR) * W + 9] == 0xFF
        a.damage(0, 0, 8, 8, RF_A2)
        assert "mode=0xb3 dither=3" in srv.update()
        a.damage(0, 0, 8, 8, RF_FULL)
        assert "mode=0x4 dither=0" in srv.update()
        a.damage(0, 0, 4000, 4000, RF_UI)                      # clipped to the surface
        assert srv.update().endswith("mode=0xb2 dither=3 area=" + panel(0, BAR, W, H - BAR))

        # refresh "auto": profile mode, A2 when the app updates often (5th damage within 1 s)
        modes = []
        for i in range(6):
            a.damage(0, 0, 8, 8, RF_AUTO)
            modes.append(srv.update().split()[2])
            time.sleep(0.03)
        assert modes == ["mode=0xb2"] * 4 + ["mode=0xb3"] * 2, modes
        srv.drain(2.5)
        full = "area=" + panel(0, 0, W, H)

        def switched(prof, code):                             # GC16 + new mode, whole screen, at once
            einkctl("profile", prof)
            assert srv.update().endswith("mode=0x4 dither=0 " + full)
            assert srv.update().endswith(code + " " + full)

        switched("video", "mode=0xb3 dither=3")
        time.sleep(1.1)
        a.damage(0, 0, 8, 8, RF_FAST)                         # video: "fast" requests in A2 as well
        assert "mode=0xb3 " in srv.update()
        assert open(srv.ca).read() == "1\n"                  # video: the driver's auto clean on
        srv.no_update(2.5)                                    # no delayed GC16 (Bigme: driver clean_a2)
        switched("magazine", "mode=0xb1 dither=4")
        assert open(srv.ca).read() == "0\n"
        time.sleep(1.1)
        a.damage(0, 0, 8, 8, RF_PARTIAL)
        assert "mode=0xb1 dither=4" in srv.update()
        srv.no_update(2.5)                                    # magazine: no delayed clean (Bigme)
        switched("default", "mode=0xb2 dither=3")
        srv.no_update(2.5)                                    # the switch itself is not cleaned again
        a.damage(0, 0, 8, 8, RF_PARTIAL)
        assert "mode=0xb2" in srv.update() and open(srv.ca).read() == "1\n"
        srv.no_update(2.5)                                    # default: no delayed GC16 either
        switched("comic", "mode=0xb1 dither=4")               # regal without key on the host -> HD
        srv.follow = True

        # status bar: top strip, visible next to a normal app
        b = Client(srv.sock, STATUSBAR, FL_FULLSCREEN, "bar")
        assert (b.x, b.y, b.w, b.h) == (0, 0, W, BAR)
        b.expect(VISIBLE)
        assert b.focus() == (a.id, APP, "app-a")              # the bar learns the focused app
        b.fill(0, 0, W, BAR, 0x80)
        b.damage(refresh=RF_UI)
        assert srv.update().endswith("area=" + panel(0, 0, W, BAR))
        Client(srv.sock, STATUSBAR, refused=True)             # a second status bar is refused

        # full-screen app (einkctl show): hides app and bar, black screen
        show = subprocess.Popen([ctl, "show", "-F", "0"], env=ctl_env, stdout=subprocess.PIPE, text=True)
        sid, geo = show.stdout.readline().split()[1:3]
        assert geo == "1072x1448+0+0", geo
        a.expect(HIDDEN)
        b.expect(HIDDEN)
        assert b.focus() == (int(sid), APP, "einkctl show")
        assert srv.gc16().endswith("mode=0x4 dither=0 " + FULL)
        srv.drain()                                           # the app's own damage may come separately
        assert set(srv.screen()) == {0}
        a.damage(refresh=RF_FAST)                             # hidden: nothing is sent
        b.damage(refresh=RF_FAST)
        srv.no_update()
        lst = einkctl("list").stdout
        assert sid + " app einkctl show 1072x1448+0+0 fullscreen focused visible" in lst, lst
        show.terminate()
        show.wait(5)
        a.expect(VISIBLE)
        b.expect(VISIBLE)
        assert b.focus() == (a.id, APP, "app-a")
        assert srv.gc16().endswith("mode=0x4 dither=0 " + FULL)
        scr = srv.screen()                                    # recomposed from the kept surfaces
        assert scr[10 * W] == 0x80 and scr[(20 + BAR) * W + 10] == 0 and scr[(10 + BAR) * W + 500] == 0xFF

        # touch: to the surface under the first finger, surface coordinates, clean MT stream
        srv.tap(500, 30)
        evs = b.input()
        assert (EV_ABS, TRACK, 7) in evs and (EV_ABS, PY, 30) in evs and (EV_KEY, BTN_TOUCH, 1) in evs, evs
        assert evs.count((EV_ABS, TRACK, 7)) == 1 and evs[-3:] == [(EV_ABS, TRACK, -1), (EV_KEY, BTN_TOUCH, 0),
                                                                    (EV_SYN, 0, 0)], evs
        a.quiet()
        srv.tap(500, 500)
        evs = a.input()
        assert evs[:5] == [(EV_ABS, SLOT, 0), (EV_ABS, TRACK, 7), (EV_ABS, PX, 500), (EV_ABS, PY, 500 - BAR),
                           (EV_KEY, BTN_TOUCH, 1)], evs
        b.quiet()
        # two fingers; the second (in the bar area) stays with the app that got the first
        srv.events((EV_ABS, SLOT, 0), (EV_ABS, TRACK, 8), (EV_ABS, PX, 100), (EV_ABS, PY, 900), (EV_SYN, 0, 0))
        srv.events((EV_ABS, SLOT, 1), (EV_ABS, TRACK, 9), (EV_ABS, PX, 200), (EV_ABS, PY, 10), (EV_SYN, 0, 0))
        srv.events((EV_ABS, SLOT, 0), (EV_ABS, TRACK, -1), (EV_ABS, SLOT, 1), (EV_ABS, TRACK, -1), (EV_SYN, 0, 0))
        evs = a.input()
        assert (EV_ABS, TRACK, 9) in evs and (EV_ABS, PY, 10 - BAR) in evs and evs.count((EV_KEY, BTN_TOUCH, 1)) == 1
        assert evs[-1] == (EV_SYN, 0, 0) and (EV_KEY, BTN_TOUCH, 0) in evs
        b.quiet()

        # keys go to the focused app; Home too while there is no launcher
        srv.key(KEY_BACK)
        assert a.input() == [(EV_KEY, KEY_BACK, 1), (EV_SYN, 0, 0), (EV_KEY, KEY_BACK, 0), (EV_SYN, 0, 0)]
        srv.key(KEY_HOME)
        assert (EV_KEY, KEY_HOME, 1) in a.input()

        # launcher: takes focus when it starts; Home brings it back, focus ID switches to an app
        ln = Client(srv.sock, LAUNCHER, 0, "launcher")
        ln.expect(VISIBLE)
        a.expect(HIDDEN)
        assert b.focus() == (ln.id, LAUNCHER, "launcher")
        srv.gc16()
        Client(srv.sock, LAUNCHER, refused=True)              # only one launcher
        einkctl("focus", str(a.id))
        a.expect(VISIBLE)
        ln.expect(HIDDEN)
        assert b.focus() == (a.id, APP, "app-a")
        srv.gc16()
        srv.key(KEY_HOME)
        ln.expect(VISIBLE)
        a.expect(HIDDEN)
        srv.gc16()
        ln.quiet()                                            # Home itself is not delivered
        assert einkctl("focus", "99", check=False).returncode == 1
        einkctl("focus", str(a.id))
        a.expect(VISIBLE)
        ln.expect(HIDDEN)
        srv.gc16()

        # sleep: PREPARE_SLEEP to the focused app (FL_SLEEP), its sleep screen is flushed, then hold
        res = {}

        def sleep_cmd():
            t0 = time.time()
            res["r"] = einkctl("sleep", check=False)
            res["t"] = time.time() - t0
        th = threading.Thread(target=sleep_cmd)
        th.start()
        serial, deadline = struct.unpack("<II", a.expect(PREPARE_SLEEP))
        assert deadline == 2000
        a.fill(0, 0, W, 100, 0)
        a.damage(0, 0, W, 100, RF_FULL)
        a.sleep_ready(serial)
        assert srv.gc16().endswith("area=" + panel(0, BAR, W, 100))   # + comic's own redraw, then hold
        a.fill(W - 60, 10, 40, 40, 255)                       # after SLEEP_READY: a small redraw is held
        a.damage(W - 60, 10, 40, 40, RF_FAST)                 # (EXTREME there broke the sleep screen)
        th.join(10)
        assert res["r"].returncode == 0 and 0.5 < res["t"] < 3.0, res
        a.damage(0, 0, 8, 8, RF_FAST)                         # asleep: held
        srv.no_update(0.4)
        assert "asleep" in einkctl("list").stdout
        srv.tap(500, 500)                                     # asleep: input is dropped
        srv.key(KEY_BACK)
        srv.key(KEY_HOME)
        a.quiet(0.3)
        ln.quiet(0.1)
        # a finger put down while asleep and lifted after resume reaches nobody
        srv.events((EV_ABS, SLOT, 0), (EV_ABS, TRACK, 11), (EV_ABS, PX, 300), (EV_ABS, PY, 300), (EV_SYN, 0, 0))
        time.sleep(0.05)
        assert einkctl("resume").stdout.strip() == "redraw"   # an app drew the sleep screen: an update follows
        a.expect(RESUMED)
        ups = srv.drain(0.4)                                  # the held redraw and the asleep damage, on resume
        assert ups and all("mode=0xb2" in u for u in ups), ups

        def area(u):
            v = [int(n) for n in u.split("area=(")[1].replace(")~(", ",").rstrip(")").split(",")]
            return v
        h = area("area=" + panel(W - 60, BAR + 10, 40, 40))
        assert any(r[0] <= h[0] and r[1] <= h[1] and r[2] >= h[2] and r[3] >= h[3] for r in map(area, ups)), ups
        srv.events((EV_ABS, TRACK, -1), (EV_SYN, 0, 0))
        a.quiet(0.3)
        srv.tap(500, 500)                                     # awake again: delivered
        assert (EV_ABS, PY, 500 - BAR) in a.input()
        # An app's sleep screen is one update. KOReader draws a white flash, then the cover, and after SLEEP_READY
        # its "extra redraws" (black, the cover again): four full GC16s, 2.2 s (2026-12-20). What comes before
        # SLEEP_READY is held and its final image sent once; the repeats are held too, and nothing is sent for them
        # at resume: the panel shows that image.
        th = threading.Thread(target=sleep_cmd)
        th.start()
        serial, _ = struct.unpack("<II", a.expect(PREPARE_SLEEP))
        a.fill(0, 0, W, 100, 255)
        a.damage(0, 0, W, 100, RF_FULL)
        srv.no_update(0.2)
        a.fill(0, 0, W, 100, 64)
        a.damage(0, 0, W, 100, RF_FULL)
        srv.no_update(0.1)
        a.sleep_ready(serial)
        assert srv.gc16().endswith("area=" + panel(0, BAR, W, 100))
        a.fill(0, 0, W, 100, 0)
        a.damage(0, 0, W, 100, RF_FULL)
        time.sleep(0.1)
        a.fill(0, 0, W, 100, 64)
        a.damage(0, 0, W, 100, RF_FULL)
        th.join(10)
        assert res["r"].returncode == 0 and res["t"] < 3.0, res
        a.damage(0, 0, W, 100, RF_FULL)                       # asleep: the same again
        srv.no_update(0.4)
        assert einkctl("resume").stdout.strip() == "redraw"
        a.expect(RESUMED)
        srv.no_update(0.4)
        # resume while the app still draws its sleep screen (cancelled): what it drew is sent then
        th = threading.Thread(target=sleep_cmd)
        th.start()
        a.expect(PREPARE_SLEEP)
        a.fill(0, 0, W, 100, 200)
        a.damage(0, 0, W, 100, RF_PARTIAL)
        srv.no_update(0.2)
        einkctl("resume")
        a.expect(RESUMED)
        th.join(10)
        assert res["r"].returncode != 0, res
        ups = srv.drain(0.4)
        assert len(ups) == 1 and ups[0].endswith("area=" + panel(0, BAR, W, 100)), ups
        # an app that does not answer: einkd goes on after 2 s
        t0 = time.time()
        th = threading.Thread(target=sleep_cmd)
        th.start()
        a.expect(PREPARE_SLEEP)
        th.join(10)
        assert res["r"].returncode == 0 and 2.0 < time.time() - t0 < 5.0, res
        assert einkctl("resume").stdout.strip() == "redraw"
        a.expect(RESUMED)
        assert einkctl("resume").stdout.strip() == ""         # not asleep: no update announced
        a.expect(RESUMED)

        # disconnect: focus falls back to the launcher, surface file removed
        shm = a.shm
        a.close()
        ln.expect(VISIBLE)
        for _ in range(50):                                   # unlinked right after VISIBLE
            if not os.path.exists(shm):
                break
            time.sleep(0.02)
        assert not os.path.exists(shm)
        lst = einkctl("list").stdout
        assert "launcher launcher" in lst and "focused" in lst and "app-a" not in lst, lst

        # protocol errors: wrong version and messages before HELLO close the connection
        Client(srv.sock, APP, version=1, refused=True)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        s.connect(srv.sock)
        s.send(struct.pack("<IHH6H", MAGIC, DAMAGE, 20, 0, 0, 0, 0, 0, 0))
        s.settimeout(2)
        assert s.recv(100) == b""
        assert einkctl("profile", "nope", check=False).returncode == 2
        assert einkctl("bogus", check=False).returncode == 2
        b.close()
        ln.close()
        # the default profile: query, stored in the policy file, read again at start
        einkctl("profile", "magazine")
        assert einkctl("profile").stdout.strip() == "magazine"
        assert "*\tmagazine\n" in open(srv.state).read()
    finally:
        err = srv.stop()
    assert "profile magazine" in err and "stopped" in err, err
    srv = Server(exe, tmp)
    try:
        r = subprocess.run([ctl, "profile"], env=srv.env, capture_output=True, text=True, timeout=10)
        assert r.stdout.strip() == "magazine", r
        subprocess.run([ctl, "profile", "default"], env=srv.env, check=True, capture_output=True, timeout=10)
    finally:
        srv.stop()


def test_term(exe, term, tmp):
    # 8x16 PSF2, 128 glyphs, no Unicode table: printable non-space glyphs are solid blocks
    font = os.path.join(tmp, "f.psf")
    glyphs = b"".join((b"\xff" if 0x21 <= i < 0x7F else b"\x00") * 16 for i in range(128))
    with open(font, "wb") as f:
        f.write(struct.pack("<8I", 0x864AB572, 0, 32, 0, 128, 16, 16, 8) + glyphs)
    with open(os.path.join(tmp, "b6-keys.conf"), "w") as f:
        f.write("5=next\n")                         # key 5: page down (the terminal: ESC [6~)
    srv = Server(exe, tmp)
    out = os.path.join(tmp, "typed")
    try:
        # the shell prints, then records 6 typed bytes raw (no echo) into a file
        cmd = "printf 'ab c'; stty raw -echo; dd bs=1 count=9 of=%s 2>/dev/null; sleep 5" % out
        p = subprocess.Popen([term, "-f", font, "-s", "1", "-i", os.path.join(tmp, "in"), "sh", "-c", cmd],
                             env=srv.env, stderr=subprocess.PIPE, text=True)
        oy = BAR + 2                                # text area 1384 - 416 - 12 - 8 = 948: 59 rows of 16, 4 px left -> 2 px down

        def px(col, row, dx=3, dy=5):
            return srv.screen()[(oy + row * 16 + dy) * W + col * 8 + dx]
        t0 = time.time()
        while time.time() - t0 < 5:
            srv.update()
            if px(0, 0) == 0 and px(3, 0) == 0:
                break
        assert px(0, 0) == 0 and px(1, 0) == 0 and px(2, 0) == 0xFF and px(3, 0) == 0
        assert px(5, 0) == 0xFF
        top = H - 4 * 104 - 12                      # keyboard: screen y 1020..1435, 12 px above the edge
        assert srv.screen()[top * W + 500] == 0     # separator line
        time.sleep(0.3)
        srv.tap(10, top + 50)                       # q
        srv.tap(10, top + 50)                       # q
        srv.tap(10, top + 2 * 104 + 50)             # Shift
        srv.tap(1071, top + 50)                     # P
        srv.tap(500, 500)                           # text area: nothing
        srv.tap(1071, H - 13)                       # Enter
        srv.key(KEY_MENU)                           # Esc
        srv.key(KEY_VOLUP)                          # key 5 = next: page down
        t0 = time.time()
        while time.time() - t0 < 3 and not (os.path.exists(out) and os.path.getsize(out) >= 9):
            time.sleep(0.05)
        with open(out, "rb") as f:
            got = f.read()
        assert got == b"qqP\r\x1b\x1b[6~", got
    finally:
        p.terminate()
        err = p.communicate(timeout=5)[1]
        srv.stop()
    assert "134 cols x 59 rows" in err and "1072x1384+0+64" in err, err


def test_profiles_overlay(exe, ctl, tmp):
    """per-app refresh profiles (stored per name, FL_PROFILE apps decide), overlay and its gestures"""
    srv = Server(exe, tmp)
    ctl_env = dict(srv.env)

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=ctl_env, capture_output=True, text=True, timeout=10)

    def app_line(name):
        return next(l for l in einkctl("list").stdout.splitlines() if " " + name + " " in l)

    def partial_mode(c):
        time.sleep(1.1)                                       # out of the merge window
        srv.drain()
        c.damage(0, 0, 8, 8, RF_PARTIAL)
        return srv.update().split()[2]

    try:
        b = Client(srv.sock, STATUSBAR, 0, "bar")
        b.expect(VISIBLE)
        assert b.focus()[1] == 0                              # no app yet
        a = Client(srv.sock, APP, 0, "reader")
        a.expect(VISIBLE)
        assert b.focus()[2] == "reader" and b.last_profile == P_DEFAULT
        srv.drain()
        default_mode = partial_mode(a)

        # app profile from the overlay/einkctl: applied at once, stored for the name, reported in FOCUS
        assert einkctl("app-profile", "magazine").returncode == 0
        assert b.focus()[2] == "reader" and b.last_profile == P_MAGAZINE
        assert app_line("reader").endswith("profile=magazine")
        assert "reader\tmagazine\n" in open(srv.state).read()
        mag_mode = partial_mode(a)
        assert mag_mode != default_mode, (mag_mode, default_mode)
        a.close()
        b.focus()
        a = Client(srv.sock, APP, 0, "reader")                # same name again: stored profile
        a.expect(VISIBLE)
        assert b.focus()[2] == "reader" and b.last_profile == P_MAGAZINE

        # an FL_PROFILE app (KOReader): gets PROFILE, decides; temporary vs persistent SET_PROFILE
        k = Client(srv.sock, APP, FL_PROFILE | FL_FULLSCREEN, "ko")
        k.expect(VISIBLE)
        a.expect(HIDDEN)
        b.expect(HIDDEN)
        assert b.focus()[2] == "ko" and b.last_profile == P_DEFAULT
        assert einkctl("app-profile", "comic").returncode == 0
        assert struct.unpack("<HH", k.expect(PROFILE))[0] == P_COMIC
        assert app_line("ko").endswith("profile=comic") and "\nko\t" not in open(srv.state).read()
        b.focus()
        k.set_profile(P_VIDEO)                                # per book: only while it runs
        assert b.focus()[2] == "ko" and b.last_profile == P_VIDEO
        k.set_profile(P_BACK)
        assert b.focus()[2] == "ko" and b.last_profile == P_DEFAULT
        k.set_profile(P_MAGAZINE, PERSIST)                    # app default: stored
        assert b.focus()[2] == "ko" and b.last_profile == P_MAGAZINE
        assert "ko\tmagazine\n" in open(srv.state).read()
        assert einkctl("overlay", "open").returncode != 0     # no overlay client yet

        # overlay: gets HIDDEN + FOCUS when it connects
        ov = Client(srv.sock, OVERLAY, 0, "overlay")
        ov.expect(HIDDEN)
        assert ov.focus()[2] == "ko" and ov.last_profile == P_MAGAZINE
        Client(srv.sock, OVERLAY, refused=True)               # only one
        ov.fill(0, 0, ov.w, ov.h, 0x40)
        srv.drain()

        # full-screen app: a tap at the top edge goes to the app (after release), not to the overlay
        srv.tap(300, 10)
        evs = k.input()
        assert (EV_ABS, PX, 300) in evs and (EV_ABS, PY, 10) in evs and (EV_KEY, BTN_TOUCH, 0) in evs, evs
        ov.quiet()
        # a swipe down from the top edge opens the overlay at the top of the screen
        srv.events((EV_ABS, TRACK, 5), (EV_ABS, PX, 500), (EV_ABS, PY, 8), (EV_KEY, BTN_TOUCH, 1), (EV_SYN, 0, 0))
        srv.events((EV_ABS, PY, 100), (EV_SYN, 0, 0))
        srv.events((EV_ABS, PY, 220), (EV_SYN, 0, 0))
        srv.events((EV_ABS, TRACK, -1), (EV_KEY, BTN_TOUCH, 0), (EV_SYN, 0, 0))
        assert ov.focus()[2] == "ko"
        ov.expect(VISIBLE)
        k.quiet()                                             # the swipe did not reach the app
        ups = [srv.update()] + srv.drain(0.5)
        # opened with GC16 (the app's mode left the page visible in the overlay's black areas)
        assert any("mode=0x4 " in u and u.endswith("area=" + panel(0, 0, W, ov.h)) for u in ups), ups
        assert srv.screen()[10 * W + 10] == 0x40
        # app damage under the open overlay stays hidden; damage across its edge shows only outside it
        srv.drain(0.3)
        k.fill(600, 100, 100, 50, 0x00)
        k.damage(600, 100, 100, 50, refresh=RF_UI)
        srv.no_update()
        assert srv.screen()[120 * W + 650] == 0x40
        k.fill(600, ov.h - 10, 100, 20, 0x11)
        k.damage(600, ov.h - 10, 100, 20, refresh=RF_UI)
        srv.update()
        scr = srv.screen()
        assert scr[(ov.h - 5) * W + 650] == 0x40 and scr[(ov.h + 5) * W + 650] == 0x11
        assert " overlay " in einkctl("list").stdout and "overlay 1072x%d+0+0 visible" % ov.h in einkctl("list").stdout
        # touch inside: to the overlay in its coordinates; outside: closes it, the app gets nothing
        srv.tap(200, 300)
        evs = ov.input()
        assert (EV_ABS, PX, 200) in evs and (EV_ABS, PY, 300) in evs, evs
        srv.tap(200, 1200)
        ov.expect(HIDDEN)
        k.quiet()
        assert "mode=0x4" in srv.update()                     # overlay area recomposed with GC16
        assert srv.screen()[10 * W + 10] == 0xFF
        # Back closes it (swallowed); damage while closed is not shown
        assert einkctl("overlay", "open").returncode == 0
        assert ov.focus()[2] == "ko"
        ov.expect(VISIBLE)
        srv.key(KEY_BACK)
        ov.expect(HIDDEN)
        k.quiet()
        srv.drain()
        ov.damage(refresh=RF_UI)
        srv.no_update()

        # status bar visible (normal app in front): a tap on the bar opens the overlay below the bar
        k.close()
        a.expect(VISIBLE)
        b.expect(VISIBLE)
        assert b.focus()[2] == "reader" and ov.focus()[2] == "reader"
        assert b.last_profile == P_MAGAZINE                   # stored for "reader" earlier
        srv.drain()
        srv.tap(500, 30)
        ov.expect(FOCUS)
        ov.expect(VISIBLE)
        b.quiet()
        ups = [srv.update()] + srv.drain(0.5)
        assert any(u.endswith("area=" + panel(0, BAR, W, ov.h)) for u in ups), ups
        # focus change closes it
        einkctl("home")                                       # no launcher: ENOENT, nothing changes
        ov.quiet()
        c = Client(srv.sock, APP, 0, "third")
        ov.expect(HIDDEN)
        c.close()
        assert ov.focus()[2] == "third" and ov.focus()[2] == "reader"
        time.sleep(2.5)                                       # focus GC16 and delayed clean done
        srv.drain()

        # a mode change redraws the whole screen once in the new mode, at once; with the overlay open
        # it closes without a GC16 redraw of its area
        full = "area=" + panel(0, 0, W, H)
        assert einkctl("app-profile", "video").returncode == 0
        ups = [srv.update()] + srv.drain(0.3)
        assert ups[-2].endswith("mode=0x4 dither=0 " + full) and ups[-1].endswith("mode=0xb3 dither=3 " + full), ups
        assert ov.focus()[2] == "reader" and ov.last_profile == P_VIDEO   # the mode change
        assert einkctl("overlay", "open").returncode == 0
        ov.focus()
        ov.expect(VISIBLE)
        srv.drain(0.5)
        assert einkctl("app-profile", "magazine").returncode == 0
        ov.expect(HIDDEN)
        ups = [srv.update()] + srv.drain(0.3)
        assert ups[0].endswith("mode=0x4 dither=0 " + full) and ups[1].endswith("mode=0xb1 dither=4 " + full), ups
        assert len(ups) == 2, ups                             # no separate GC16 of the overlay area
        assert einkctl("app-profile", "magazine").returncode == 0   # unchanged: no redraw
        srv.no_update()
    finally:
        srv.stop()


def test_policies(exe, ctl, tmp):
    """per-app display policy (docs/eink-center.md step 1): presets with Bigme's values, Custom values
    per app name, storage + migration from the old profiles file, FL_PROFILE apps"""
    d = os.path.join(tmp, "pol")
    os.makedirs(d)
    with open(os.path.join(d, "profiles"), "w") as f:              # format until 2026-12-07
        f.write("# old\ncomic\treader\nvideo\tother app\n")
    srv = Server(exe, d)
    env = dict(srv.env)

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=env, capture_output=True, text=True, timeout=10)

    try:
        a = Client(srv.sock, APP, 0, "reader")
        a.expect(VISIBLE)
        r = einkctl("app-policy")
        assert r.returncode == 0 and r.stdout.startswith("app=reader preset=comic mode=regal auto_clean=0 "), r
        assert " contrast=90 " in r.stdout and " color_enhance=90 " in r.stdout and r.stdout.endswith("anti_flicker=0\n"), r.stdout
        srv.drain(1.0)

        # Custom values: stored per app, select Custom, applied at once (GC16 + redraw), kept on reconnect
        r = einkctl("app-policy", "mode=hd", "auto_clean=0", "contrast=-20")
        assert r.returncode == 0 and r.stdout == "custom\n", r
        ups = [srv.update(), srv.update()]
        assert "mode=0x4 " in ups[0] and "mode=0xb1 " in ups[1], ups
        r = einkctl("app-policy").stdout
        assert r.startswith("app=reader preset=custom mode=hd auto_clean=0 ") and " contrast=-20 " in r, r
        st = open(srv.state).read()
        assert "reader\tcustom\tmode=hd auto_clean=0 clean_every=0 scroll=1 contrast=-20 " in st, st
        assert "other app\tvideo\n" in st, st                     # migrated entry kept
        assert "profile=custom" in einkctl("list").stdout
        # a preset again: the Custom values stay stored for later
        assert einkctl("app-policy", "preset=magazine").stdout == "magazine\n"
        assert "reader\tmagazine\tmode=hd" in open(srv.state).read()
        assert einkctl("app-profile", "custom").returncode == 0
        assert einkctl("app-policy").stdout.startswith("app=reader preset=custom mode=hd")
        # bad input: nothing changes
        for bad in (["mode=gc16"], ["contrast=101"], ["nokey=1"], ["mode"], ["preset=foo"]):
            r = einkctl("app-policy", *bad)
            assert r.returncode == 1 and r.stderr, (bad, r)
        assert einkctl("profile", "custom").returncode == 1            # default must be a preset

        # step 2: scroll mode (on in all presets). Finger moving on the app: its content in A2; after
        # release "fast" frames stay A2 for 500 ms, then the scrolled area once in the app's mode (hd)
        assert "scroll=1" in einkctl("app-policy").stdout
        srv.drain(1.0)
        srv.events((EV_ABS, TRACK, 3), (EV_ABS, PX, 500), (EV_ABS, PY, 800), (EV_KEY, BTN_TOUCH, 1), (EV_SYN, 0, 0))
        a.damage(0, 0, 50, 50, RF_PARTIAL)
        assert "mode=0xb1 " in srv.update()                         # not moved yet: the app's mode
        srv.events((EV_ABS, PY, 700), (EV_SYN, 0, 0))               # 100 px
        a.input()
        time.sleep(0.1)
        a.damage(0, 0, 50, 50, RF_PARTIAL)
        assert "mode=0xb3 " in srv.update()
        time.sleep(0.05)
        a.damage(0, 0, 50, 50, RF_FAST)                             # KOReader pans with "fast"
        assert "mode=0xb3 " in srv.update()
        a.damage(0, 100, 50, 50, RF_FULL)                           # explicit full is kept
        assert "mode=0x4 " in srv.update() and "mode=0xb1 " in srv.update()
        srv.events((EV_ABS, TRACK, -1), (EV_KEY, BTN_TOUCH, 0), (EV_SYN, 0, 0))
        t0 = time.time()
        a.damage(0, 0, 50, 50, RF_FAST)                             # the app's last scrolled frame: A2
        assert "mode=0xb3 " in srv.update()
        time.sleep(0.05)
        a.damage(0, 200, 50, 50, RF_PARTIAL)                        # e.g. a swiped page: the app's mode
        assert "mode=0xb1 " in srv.update()
        u = srv.update(2.0)                                         # hd: GC16 first, then the mode
        assert "mode=0x4 " in u and u.endswith("area=" + panel(0, BAR, 50, 50)) and time.time() - t0 > 0.4, u
        assert "mode=0xb1 " in srv.update()
        srv.no_update(0.8)
        # step 2: full refresh every N updates, counted as Bigme (>= 40 % of the screen, >= 0.8 s apart)
        assert einkctl("app-policy", "scroll=0", "clean_every=2").returncode == 0
        srv.drain(1.0)
        a.damage(0, 0, 20, 20, RF_PARTIAL)                         # small (a menu): not counted
        assert "mode=0xb1 " in srv.update()
        time.sleep(0.9)
        a.damage(0, 0, W, 700, RF_PARTIAL)                         # page-sized: 1
        assert "mode=0xb1 " in srv.update()
        srv.no_update(0.3)
        a.damage(0, 0, W, 700, RF_PARTIAL)                         # 0.3 s later: not counted
        assert "mode=0xb1 " in srv.update()
        srv.no_update(0.3)
        time.sleep(0.4)
        a.damage(0, 0, W, 700, RF_PARTIAL)                         # 2: clean of the dirty union
        assert "mode=0xb1 " in srv.update()
        u = srv.update()
        assert "mode=0x4 " in u and u.endswith("area=" + panel(0, BAR, W, 700)), u
        assert "mode=0xb1 " in srv.update()
        srv.no_update(0.5)
        assert einkctl("app-policy", "clean_every=0").returncode == 0
        # own extension: a dither type for the content mode (Bigme's UI has none: hwcomposer values per mode)
        srv.drain(0.5)
        assert einkctl("app-policy", "dither=7").returncode == 0
        srv.drain(0.5)
        a.fill(0, 0, 50, 50, 0x40)
        a.damage(0, 0, 50, 50, RF_PARTIAL)
        u = srv.update()
        assert "mode=0xb1 " in u and " dither=7 " in u, u
        assert einkctl("app-policy", "dither=0").returncode == 0
        srv.drain(0.5)
        a.damage(0, 0, 50, 50, RF_PARTIAL)
        u = srv.update()
        assert "mode=0xb1 " in u and " dither=4 " in u, u
        assert einkctl("app-policy", "dither=9").returncode != 0
        # step 4b: image settings as a table in einkd's blit, only for the focused app; a change
        # redraws the screen in the app's mode (hd), no GC16
        srv.drain(0.5)
        a.fill(0, 0, 50, 50, 0x80)
        a.damage(0, 0, 50, 50, RF_PARTIAL)
        assert "mode=0xb1 " in srv.update()
        px = lambda: srv.screen()[(BAR + 10) * W + 10]
        assert px() == 0x80
        assert einkctl("app-policy", "contrast=0", "dark=100").returncode == 0   # black point 150: 128 -> 0
        u = srv.update()
        assert "mode=0xb1 " in u and u.endswith("area=" + panel(0, 0, W, H)), u
        assert px() == 0 and srv.screen()[(BAR // 2) * W + 500] != 0  # status bar unchanged
        srv.no_update(0.3)
        assert einkctl("app-policy", "dark=0", "brightness=100").returncode == 0
        assert "mode=0xb1 " in srv.update() and px() > 0xb0
        assert einkctl("app-policy", "brightness=0").returncode == 0
        assert "mode=0xb1 " in srv.update() and px() == 0x80
        srv.no_update(0.3)
        # step 5: text enhance sharpens edges (the rect grows by 1 px: neighbours), flat areas stay
        a.fill(0, 0, 50, 50, 0xff)
        a.fill(10, 10, 4, 4, 0x80)
        a.damage(10, 10, 4, 4, RF_PARTIAL)
        assert srv.update().endswith("area=" + panel(10, BAR + 10, 4, 4))
        assert einkctl("app-policy", "text_enhance=100").returncode == 0
        assert "mode=0xb1 " in srv.update()
        scr = srv.screen()
        assert scr[(BAR + 10) * W + 10] < 0x80 and scr[(BAR + 11) * W + 11] == 0x80, "edge darker, inside flat"
        assert scr[(BAR + 9) * W + 10] == 0xff, "light side clamps at white"
        a.damage(10, 10, 4, 4, RF_PARTIAL)
        assert srv.update().endswith("area=" + panel(9, BAR + 9, 6, 6))
        # anti-flicker: written to the driver switch on change, the screen redrawn in the mode
        assert open(srv.af).read() == "0\n"
        assert einkctl("app-policy", "text_enhance=0", "anti_flicker=1").returncode == 0
        assert "mode=0xb1 " in srv.update() and open(srv.af).read() == "1\n"
        assert einkctl("app-policy", "anti_flicker=0").returncode == 0
        assert "mode=0xb1 " in srv.update() and open(srv.af).read() == "0\n"
        srv.no_update(0.3)
        a.close()

        # FL_PROFILE app: Custom values are per app, the choice goes to the app (PROFILE custom)
        k = Client(srv.sock, APP, FL_PROFILE, "ko")
        k.expect(VISIBLE)
        k.set_profile(P_VIDEO)                                      # first Custom values: copy of video
        assert einkctl("app-policy", "scroll=1").stdout == "custom\n"
        assert struct.unpack("<HH", k.expect(PROFILE))[0] == 4
        assert einkctl("app-policy").stdout.startswith("app=ko preset=custom mode=extreme auto_clean=1 clean_every=0 scroll=1")
        assert einkctl("app-policy", "mode=regal").stdout == "custom\n"
        assert struct.unpack("<HH", k.expect(PROFILE))[0] == 4
        assert "ko\t-\tmode=regal" in open(srv.state).read()      # no stored preset: the app keeps it
        k.set_profile(P_DEFAULT)                                    # e.g. another book
        assert einkctl("app-policy").stdout.startswith("app=ko preset=default mode=fast auto_clean=1")
        k.set_profile(4)                                            # a book with Custom
        assert einkctl("app-policy").stdout.startswith("app=ko preset=custom mode=regal")
        k.close()
    finally:
        srv.stop()

    # restart: the new file is read, the old one no longer matters
    os.unlink(os.path.join(d, "profiles"))
    srv = Server(exe, d)
    try:
        a = Client(srv.sock, APP, 0, "reader")
        a.expect(VISIBLE)
        r = subprocess.run([ctl, "app-policy"], env=srv.env, capture_output=True, text=True, timeout=10).stdout
        assert r.startswith("app=reader preset=custom mode=hd auto_clean=0 ") and " contrast=0 " in r, r
    finally:
        srv.stop()


def test_shot(exe, tmp):
    """SIGUSR1: the panel image as PGM (EINKD_SHOT), same bytes as the screen"""
    d = os.path.join(tmp, "shot")
    os.makedirs(d)
    out = os.path.join(d, "s.pgm")
    srv = Server(exe, d, env={"EINKD_SHOT": out})
    try:
        srv.drain()
        a = Client(srv.sock, APP, 0, "app")
        a.fill(0, 0, 40, 40, 0)
        a.damage(0, 0, 40, 40)
        srv.drain()
        srv.p.send_signal(signal.SIGUSR1)
        for _ in range(100):
            if os.path.exists(out):
                break
            time.sleep(0.02)
        data = open(out, "rb").read()
        hdr = b"P5\n%d %d\n255\n" % (W, H)
        assert data.startswith(hdr) and data[len(hdr):] == srv.screen(), "shot != screen"
    finally:
        srv.stop()


def test_first_frame(exe, tmp):
    """A new app's focus GC16 waits for its first frame (KOReader's unfinished first frame was shown and
    stayed as a ghost, 2026-12-07): nothing while it has not drawn, then one GC16 with its content
    instead of its own update; without a frame the GC16 comes after 2 s."""
    d = os.path.join(tmp, "first")
    os.makedirs(d)
    srv = Server(exe, d)
    try:
        srv.drain()
        a = Client(srv.sock, APP, 0, "slow", first=False)
        a.expect(VISIBLE)
        srv.no_update(0.6)
        a.fill(0, 0, 50, 50, 0)
        a.damage(0, 0, 50, 50, RF_FAST)
        line = srv.update()
        assert "mode=0x4 dither=0" in line and line.endswith(FULL), line
        assert srv.screen()[(BAR + 10) * W + 10] == 0
        srv.no_update(0.4)
        b = Client(srv.sock, APP, 0, "silent", first=False)
        b.expect(VISIBLE)
        t0 = time.time()
        line = srv.update(4.0)
        assert "mode=0x4 dither=0" in line and 1.6 < time.time() - t0 < 3.0, (line, time.time() - t0)
    finally:
        srv.stop()


def test_start_hold(exe, tmp):
    """EINKD_START_HOLD: after the start nothing is shown until the first app and the status bar have drawn, then
    both in one update; without them what is there after the time limit."""
    d = os.path.join(tmp, "hold")
    os.makedirs(d)
    srv = Server(exe, d, env={"EINKD_START_HOLD": "2500"})
    try:
        a = Client(srv.sock, APP, 0, "home", first=False)
        a.fill(0, 0, 50, 50, 0)
        a.damage(0, 0, a.w, a.h, RF_UI)
        srv.no_update(0.5)                       # the status bar has not drawn
        b = Client(srv.sock, STATUSBAR, 0, "bar", first=False)
        b.fill(0, 0, 50, 50, 0)
        b.damage(0, 0, b.w, b.h, RF_UI)
        line = srv.update(1.0)
        assert "mode=0x4 " in line and line.endswith(FULL), line
        scr = srv.screen()
        assert scr[10 * W + 10] == 0 and scr[(BAR + 10) * W + 10] == 0
        srv.drain()
        a.fill(100, 100, 20, 20, 0)
        a.damage(100, 100, 20, 20, RF_FAST)      # over: updates as always
        srv.update(1.0)
    finally:
        srv.stop()
    d = os.path.join(tmp, "hold2")
    os.makedirs(d)
    t0 = time.time()
    srv = Server(exe, d, env={"EINKD_START_HOLD": "8000"})   # no status bar: 1 s after the app's frame
    try:
        a = Client(srv.sock, APP, 0, "home", first=False)
        a.fill(0, 0, 50, 50, 0)
        a.damage(0, 0, a.w, a.h, RF_UI)
        srv.update(3.0)
        assert 0.9 < time.time() - t0 < 2.5, time.time() - t0
    finally:
        srv.stop()


def test_sleep_frost(exe, ctl, tmp):
    """cover=frost: einkd's blur and fade also over a sleep screen the app drew (a book cover), one GC16; the
    same when the cover of the sleep before is still up; wake=page still shows the page from before at once;
    cover=keep (default): the app's screen as it is."""
    d = os.path.join(tmp, "sleepfrost")
    os.makedirs(d)

    def einkctl(srv, *args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def until(c, want):
        t, body = c.recv()
        while t != want:
            assert t != 0, "connection closed"
            t, body = c.recv()
        return body

    srv = Server(exe, d, env={"EINKD_SLEEP_SCREEN": "dim", "EINKD_SLEEP_IMAGE": "/nonexistent"})
    try:
        srv.drain()
        b = Client(srv.sock, APP, FL_SLEEP, "app")
        res = {}

        def sleep_with_cover(draw=True):
            th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
            th.start()
            serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
            if draw:
                b.fill(0, 0, b.w, b.h, 0)                             # the "cover": black
                b.damage(0, 0, b.w, b.h, RF_FULL)
            b.sleep_ready(serial)
            th.join(10)
            ups = [u for u in srv.drain(0.4) if u.startswith("update")]
            return ups, srv.screen()[(b.y + 300) * W + b.x + 300]

        def page():
            b.fill(0, 0, b.w, b.h, 255)
            b.fill(100, 100, 300, 300, 0x40)
            b.damage(0, 0, b.w, b.h, RF_FULL)
            srv.drain()

        page()
        ups, v = sleep_with_cover()
        assert ups and v == 0, (ups, v)                               # cover=keep: the cover as drawn
        einkctl(srv, "resume"); until(b, RESUMED); srv.drain(0.4)
        assert einkctl(srv, "sleep-screen", "cover=frost").stdout.split()[-2] == "cover=frost"
        assert " cover=frost " in open(srv.state).read()
        page()
        ups, v = sleep_with_cover()
        assert len(ups) <= 2 and "mode=0x4 " in ups[0] and ups[0].endswith(FULL) and v == 128, (ups, v)   # faded cover
        assert einkctl(srv, "resume").stdout.strip() == "redraw"
        until(b, RESUMED); srv.drain(0.4)
        assert srv.screen()[(b.y + 300) * W + b.x + 300] == 0         # the app's surface again (it repaints itself)
        ups, v = sleep_with_cover(draw=False)                         # the cover still up, nothing drawn: frosted too
        assert ups and v == 128, (ups, v)
        einkctl(srv, "resume"); until(b, RESUMED); srv.drain(0.4)
        # wake=page: the page from before the sleep at once, as without the frost
        page()
        before = srv.screen()
        einkctl(srv, "sleep-screen", "wake=page")
        ups, v = sleep_with_cover()
        assert v == 128, v
        einkctl(srv, "resume")
        ups = [u for u in srv.drain(0.4) if u.startswith("update")]
        assert ups and "mode=0xb1 " in ups[0] and srv.screen() == before, ups
    finally:
        srv.stop()
    print("  cover=frost: an app's sleep screen frosted, also when still up, wake=page kept ok")


def test_sleep_clock(exe, ctl, tmp):
    """Clock on the sleep screen: "sleep clock" draws it as part of the sleep screen's one update (digits with a
    white rim over the screen, no box); "sleep-clock" while asleep updates its area (the changed pixels
    in 16 greys, the 60th a GC16, nothing within the same minute) and the output goes off again before the reply;
    "sleep-clock off" takes it away;
    resume repaints the area; 12-hour format without a leading zero; digits from an atlas file (b6-clockfont)
    or einkd's own; the setting clock=off|charging|always is kept for b6-suspend."""
    d = os.path.join(tmp, "sleepclock")
    os.makedirs(d)
    nowf, conf, atlas = os.path.join(d, "now"), os.path.join(d, "time.conf"), os.path.join(d, "clock.pgm")

    def at(h, m):
        open(nowf, "w").write("%d\n" % (h * 3600 + m * 60 + 7))

    def einkctl(srv, *args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def area(u):
        """the screen rect (x, y, w, h) of an update line"""
        lx0, ly0, lx1, ly1 = (int(v) for v in re.findall(r"-?\d+", u.split("area=")[1]))
        return PH - 1 - ly1, lx0, ly1 - ly0 + 1, lx1 - lx0 + 1

    def crop(scr, r):
        x, y, w, h = r
        return [scr[(y + k) * W + x:(y + k) * W + x + w] for k in range(h)]

    def cols(scr, r, c0, c1):
        """columns c0..c1 (fractions of the width) of rect r"""
        x, y, w, h = r
        return [scr[(y + k) * W + x + int(w * c0):(y + k) * W + x + int(w * c1)] for k in range(h)]

    at(12, 34)
    open(conf, "w").write("CLOCK_FORMAT=24\n")
    env = {"TZ": "UTC", "EINKD_CLOCK_FILE": nowf, "EINKD_TIME_CONF": conf, "EINKD_IDLE_OFF_MS": "0",
           "EINKD_CLOCK_FONT": atlas}
    srv = Server(exe, d, env=env)
    try:
        srv.drain()
        a = Client(srv.sock, LAUNCHER, 0, "launcher")
        a.fill(0, 0, a.w, a.h, 255)
        a.fill(0, 60, a.w, 400, 0x60)                                 # grey under the clock
        a.damage(0, 0, a.w, a.h, RF_FULL)
        srv.drain()
        page = srv.screen()
        assert einkctl(srv, "sleep-clock").returncode != 0            # awake: refused
        srv.no_update(0.2)
        assert einkctl(srv, "sleep-screen").stdout.split()[-3] == "clock=off"
        assert einkctl(srv, "sleep-screen", "clock=charging").stdout.split()[-3] == "clock=charging"
        assert einkctl(srv, "sleep-screen", "clock=always").stdout.split() == ["screen=keep", "blur=2", "wake=app", "clock=always", "cover=keep", "digits=fine"]
        assert einkctl(srv, "sleep-screen", "clock=on").returncode != 0
        # asleep with the clock (no atlas: einkd's own digits): one GC16 of its area (the screen itself is
        # kept: EINKD_SLEEP_SCREEN=keep)
        assert einkctl(srv, "sleep", "clock").returncode == 0
        ups = [u for u in srv.drain(0.4) if u.startswith("update")]
        assert ups and "mode=0x4 " in ups[0], ups
        r = area(ups[0])
        box = ups[0].split("area=")[1]
        assert all(u.endswith(box) for u in ups), ups
        assert abs(r[0] + r[2] / 2 - W / 2) <= 1 and r[1] == H * 12 // 100 and 300 < r[2] < 520 and 150 < r[3] < 180, r
        s1 = srv.screen()
        assert s1[:r[1] * W] == page[:r[1] * W] and s1[(r[1] + r[3]) * W:] == page[(r[1] + r[3]) * W:]
        c1 = b"".join(crop(s1, r))
        assert c1.count(0) > 8000 and c1.count(255) > 8000 and c1.count(0x60) > 20000, (c1.count(0), c1.count(255), c1.count(0x60))
        assert s1[r[1] * W + r[0]] == 0x60                             # no box: the screen shows around the digits
        assert einkctl(srv, "sleep-clock").returncode == 0             # the same minute: nothing
        srv.no_update(0.3)
        def inside(u):
            x, y, w, h = area(u)
            return x >= r[0] and y >= r[1] and x + w <= r[0] + r[2] and y + h <= r[1] + r[3] and (w, h) != (r[2], r[3])

        # a new minute: only the box of the changed pixels, as "changed pixels only" (0x400000)
        at(12, 35)
        assert einkctl(srv, "sleep-clock").returncode == 0
        ups = srv.drain(0.4)
        assert len(ups) == 2 and "mode=0x4000b1 " in ups[0] and inside(ups[0]) and ups[1] == "output off", ups
        assert area(ups[0])[2] < r[2] // 3, ups                        # one digit
        s2 = srv.screen()
        assert cols(s2, r, 0, .75) == cols(s1, r, 0, .75) and cols(s2, r, .75, 1) != cols(s1, r, .75, 1)   # the last digit
        x, y, w, h = area(ups[0])
        diff = [i for i in range(W * H) if s1[i] != s2[i]]
        assert (min(i % W for i in diff), max(i % W for i in diff), diff[0] // W, diff[-1] // W) == (x, x + w - 1, y, y + h - 1)
        for k in range(2, 61):                                         # the 60th update: a GC16 of the area
            at(13, k)
            assert einkctl(srv, "sleep-clock").returncode == 0
            ups = srv.drain(0.15)
            assert ups[-1] == "output off" and ups[0] == "output on", (k, ups)   # on for the update, off before the reply
            if k == 60:
                assert "mode=0x4 " in ups[1] and all(u.endswith(box) for u in ups[1:-1]), (k, ups)
            else:
                assert len(ups) == 3 and "mode=0x4000b1 " in ups[1] and inside(ups[1]), (k, ups)
        # 12-hour format: 13:05 is " 1:05" (the first digit's place shows the screen)
        open(conf, "w").write("CLOCK_FORMAT=12\n")
        at(13, 5)
        assert einkctl(srv, "sleep-clock").returncode == 0
        srv.drain(0.3)
        s3 = srv.screen()
        assert cols(s3, r, 0, .2) == cols(page, r, 0, .2) and cols(s3, r, .25, .45) != cols(page, r, .25, .45)
        open(conf, "w").write("CLOCK_FORMAT=24\n")
        # an app's draw while asleep is held
        a.fill(0, 0, 50, 50, 0)
        a.damage(0, 0, 50, 50, RF_FAST)
        srv.no_update(0.3)
        # off: the sleep screen below comes back
        assert einkctl(srv, "sleep-clock", "off").returncode == 0
        ups = srv.drain(0.4)
        assert "mode=0x4 " in ups[1] and ups[1].endswith(box) and ups[-1] == "output off", ups
        assert crop(srv.screen(), r) == crop(page, r)
        assert einkctl(srv, "sleep-clock", "off").returncode == 0      # once
        srv.no_update(0.3)
        at(13, 6)
        assert einkctl(srv, "sleep-clock").returncode == 0             # and on again: a GC16
        ups = srv.drain(0.4)
        assert "mode=0x4 " in ups[1] and ups[1].endswith(box), ups
        # resume: the area is repainted with the page (nobody else would), with what was held
        einkctl(srv, "resume")
        ups = [u for u in srv.drain(0.5) if u.startswith("update")]
        assert ups, ups
        end = srv.screen()
        assert crop(end, r) == crop(page, r) and end[a.y * W + a.x] == 0 and end[(r[1] + r[3]) * W:] == page[(r[1] + r[3]) * W:]
        a.fill(0, 0, 50, 50, 255)
        a.damage(0, 0, 50, 50, RF_FULL)
        srv.drain(0.4)
        # a sleep without the clock: as before, no update at all here
        assert einkctl(srv, "sleep").returncode == 0
        srv.no_update(0.4)
        assert einkctl(srv, "sleep-clock", "off").returncode == 0
        srv.no_update(0.2)
        einkctl(srv, "resume")
        srv.drain(0.3)
        assert crop(srv.screen(), r) == crop(page, r)
        # digits from an atlas (b6-clockfont's format): 11 cells of 20 x 30, every glyph a block of 10 x 30
        cell = lambda: b"".join(bytes(5) + b"\xff" * 10 + bytes(5) for _ in range(11))
        open(atlas, "wb").write(b"P5\n220 30\n255\n" + cell() * 30)
        assert einkctl(srv, "sleep", "clock").returncode == 0
        ups = [u for u in srv.drain(0.4) if u.startswith("update")]
        r2 = area(ups[0])
        assert r2[2] == 4 * 20 + 10 + 2 * 3 + 12 and r2[3] == 30 + 12, r2
        s4 = srv.screen()
        assert s4[(r2[1] + 20) * W + r2[0] + 6 + 10] == 0 and s4[(r2[1] + 20) * W + r2[0] + 6 + 2] == 255   # ink, rim
        einkctl(srv, "resume")
        srv.drain(0.4)
        open(atlas, "wb").write(b"P5\n7 3\n255\n" + bytes(21))          # not an atlas: einkd's own digits again
        assert einkctl(srv, "sleep", "clock").returncode == 0
        ups = [u for u in srv.drain(0.4) if u.startswith("update")]
        assert area(ups[0]) == r, (area(ups[0]), r)
        einkctl(srv, "resume")
    finally:
        srv.stop()
    print("  sleep-screen clock: with the sleep screen, changed pixels per minute, 60th GC16, off, resume, 12 h, atlas ok")


def test_sleep_clock_dots(exe, ctl, tmp):
    """digits=dots (the lower-power clock): every minute's changed pixels are black or white (a DU of their box), the digits keep their
    rim, the screen behind them is in dots only where a digit can be, and all of it is gone when the clock goes. The setting is
    kept over a restart and changes the look of the next sleep, both ways."""
    d = os.path.join(tmp, "sleepclockdots")
    os.makedirs(d)
    nowf, conf = os.path.join(d, "now"), os.path.join(d, "time.conf")

    def at(m):
        open(nowf, "w").write("%d\n" % (m * 60 + 7))

    def einkctl(srv, *args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    at(9 * 60 + 58)
    open(conf, "w").write("CLOCK_FORMAT=24\n")
    srv = Server(exe, d, env={"TZ": "UTC", "EINKD_CLOCK_FILE": nowf, "EINKD_TIME_CONF": conf, "EINKD_IDLE_OFF_MS": "0",
                              "EINKD_CLOCK_FONT": os.path.join(d, "none.pgm")})
    try:
        srv.drain()
        a = Client(srv.sock, LAUNCHER, 0, "launcher")
        a.fill(0, 0, a.w, a.h, 0xc0)
        a.damage(0, 0, a.w, a.h, RF_FULL)
        srv.drain()
        page = srv.screen()

        def sleep_look():
            assert einkctl(srv, "sleep", "clock").returncode == 0
            srv.drain(0.4)
            scr = srv.screen()
            return scr, {scr[i] for i in range(W * H) if scr[i] != page[i]} <= {0, 255}
        fine, bw = sleep_look()
        assert not bw                                                      # default: grey edges
        einkctl(srv, "resume")
        srv.drain(0.4)
        assert einkctl(srv, "sleep-screen", "digits=dots").stdout.split()[-1] == "digits=dots"
        assert " digits=dots\n" in open(srv.state).read()
        assert einkctl(srv, "sleep", "clock").returncode == 0
        srv.drain(0.4)
        old = srv.screen()
        diff = [i for i in range(W * H) if old[i] != page[i]]
        assert diff and all(old[i] in (0, 255) for i in diff)              # digits, rim, dots: no greys
        dots = [i for i in diff if old[i] == 0]
        assert len(dots) < len(diff)
        for m in (9 * 60 + 59, 10 * 60, 10 * 60 + 1, 20 * 60 + 47, 0):     # one digit, all digits, ...
            at(m)
            assert einkctl(srv, "sleep-clock").returncode == 0
            ups = srv.drain(0.3)
            assert ups[-1] == "output off" and "mode=0x4000b2 dither=3 " in ups[-2] and sum(u.startswith("update") for u in ups) == 1, ups
            new = srv.screen()
            ch = [i for i in range(W * H) if new[i] != old[i]]
            assert ch and all(new[i] in (0, 255) and old[i] in (0, 255) for i in ch)     # what a DU can do
            old = new
        assert einkctl(srv, "sleep-clock", "off").returncode == 0
        srv.drain(0.4)
        assert srv.screen() == page
        einkctl(srv, "resume")
        srv.drain(0.4)
        at(9 * 60 + 58)
        assert einkctl(srv, "sleep-screen", "digits=fine").returncode == 0
        assert sleep_look()[0] == fine                                     # and back: the same picture as before
        einkctl(srv, "resume")
    finally:
        srv.stop()
    print("  sleep-screen clock in dots: DU every minute, no greys where a digit can be, taken off cleanly ok")


def test_idle_output(exe, tmp):
    """Display output off at idle (EINKD_IDLE_OFF_MS, awake current step b): off that long after the last update
    and the last touch, never while a finger is down; on again with the next update (before it) or at a touch
    (before the app has drawn anything)."""
    d = os.path.join(tmp, "idleout")
    os.makedirs(d)
    srv = Server(exe, d, env={"EINKD_IDLE_OFF_MS": "500"})
    try:
        a = Client(srv.sock, APP, 0, "app")
        lines = srv.drain(0.3)
        assert lines[0] == "output on" and len(lines) > 1 and "output off" not in lines, lines   # off at the start, as KMS
        t0 = time.time()
        assert srv.update(2.0) == "output off"
        assert 0.1 < time.time() - t0 < 1.0, time.time() - t0
        srv.no_update(0.8)                                         # once
        a.fill(0, 0, 50, 50, 0)                                    # an update: on first, then the update
        a.damage(0, 0, 50, 50, RF_FAST)
        assert srv.update() == "output on"
        assert "update buf=" in srv.update()
        srv.drain(0.2)
        assert srv.update(2.0) == "output off"
        srv.tap(100, 300)                                          # a touch: on at once, nothing drawn
        assert srv.update(0.3) == "output on"
        srv.no_update(0.25)
        assert srv.update(1.0) == "output off"                     # ... and off again 0.5 s after it
        # a finger that stays down keeps the output on
        srv.events((EV_ABS, TRACK, 7), (EV_ABS, PX, 100), (EV_ABS, PY, 300), (EV_KEY, BTN_TOUCH, 1), (EV_SYN, 0, 0))
        assert srv.update(0.3) == "output on"
        srv.no_update(1.2)
        srv.events((EV_ABS, TRACK, -1), (EV_KEY, BTN_TOUCH, 0), (EV_SYN, 0, 0))
        t0 = time.time()
        assert srv.update(1.5) == "output off"
        assert time.time() - t0 > 0.3
    finally:
        srv.stop()
    srv = Server(exe, d, env={"EINKD_IDLE_OFF_MS": "0"})           # 0 = never
    try:
        a = Client(srv.sock, APP, 0, "app")
        assert "output off" not in srv.drain(1.0)
    finally:
        srv.stop()


def test_keyboard(exe, ctl, tmp):
    """External keyboard: taken when it appears, keys with text to the app in front (only with FL_KEYS), layout
    stored, Super alone = Home, Esc closes the overlay, releases follow their press, gone = releases."""
    d = tempfile.mkdtemp(dir=tmp)
    kbd = os.path.join(d, "event7")
    A, C, Y, ESC, SHIFT, CTRL, META, CAPS = 30, 46, 21, 1, 42, 29, 125, 58

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def flush(*cs):
        for c in cs:
            try:
                while True:
                    c.recv(0.2)
            except socket.timeout:
                pass

    def ev(code, value):
        os.write(kw, struct.pack("<qqHHiqqHHi", 0, 0, EV_KEY, code, value, 0, 0, EV_SYN, 0, 0))

    def keys(c, n):
        """the next n messages of a client, all KEY: (code, value, mods, text)"""
        out = []
        for _ in range(n):
            code, value, mods, _, text = struct.unpack("<HHHH8s", c.expect(KBKEY))
            out.append((code, value, mods, text.rstrip(b"\0").decode()))
        return out

    def start():
        s = Server(exe, tmp, env={"EINKD_KBD": os.path.join(d, "event*")})
        time.sleep(0.2)
        return s

    srv = start()
    kw = None
    try:
        launcher = Client(srv.sock, LAUNCHER, FL_KEYS, "launcher")
        old = Client(srv.sock, APP, 0, "old")
        a = Client(srv.sock, APP, FL_KEYS, "app")
        ov = Client(srv.sock, OVERLAY, FL_KEYS, "overlay")
        assert einkctl("keyboard").stdout.strip() == "layout=us connected=0"
        os.mkfifo(kbd)                                          # the keyboard connects while einkd runs
        kw = os.open(kbd, os.O_RDWR)
        os.chmod(kbd, 0o600)
        time.sleep(0.3)
        assert einkctl("keyboard").stdout.strip() == "layout=us connected=1"
        flush(launcher, old, a, ov)
        ev(A, 1); ev(A, 2); ev(A, 0)
        assert keys(a, 3) == [(A, 1, 0, "a"), (A, 2, 0, "a"), (A, 0, 0, "a")]
        ev(SHIFT, 1); ev(Y, 1); ev(Y, 0); ev(SHIFT, 0)
        assert keys(a, 4) == [(SHIFT, 1, 1, ""), (Y, 1, 1, "Y"), (Y, 0, 1, "Y"), (SHIFT, 0, 0, "")]
        ev(CTRL, 1); ev(C, 1); ev(C, 0); ev(CTRL, 0)
        assert keys(a, 4)[1] == (C, 1, 2, "c")
        ev(CAPS, 1); ev(CAPS, 0); ev(A, 1); ev(A, 0); ev(CAPS, 1); ev(CAPS, 0)
        assert keys(a, 6)[2] == (A, 1, 32, "A")
        r = einkctl("keyboard", "fr")
        assert r.returncode != 0
        assert einkctl("keyboard", "de").stdout.strip() == "layout=de connected=1"
        ev(Y, 1); ev(Y, 0)
        assert keys(a, 2)[0] == (Y, 1, 0, "z")
        for c in (launcher, old, ov):
            c.quiet(0.05)
        # overlay open: nothing is typed into the covered app, Esc closes it
        einkctl("overlay", "open")
        flush(a, ov)
        ev(A, 1); ev(A, 0)
        a.quiet(); ov.quiet(0.05)
        ev(ESC, 1); ev(ESC, 0)
        flush(ov)
        assert "overlay" in einkctl("list").stdout and "overlay" not in "".join(
            l for l in einkctl("list").stdout.splitlines() if "visible" in l)
        a.quiet()
        # Super + key is no Home; Super alone is; a key held across the change is released where it was pressed
        ev(META, 1); ev(A, 1); ev(A, 0); ev(META, 0)
        assert [k[2] for k in keys(a, 4)] == [16, 16, 16, 0]
        ev(A, 1)
        keys(a, 1)
        ev(META, 1); ev(META, 0)
        flush(launcher)
        ev(A, 2); ev(A, 0); ev(C, 1); ev(C, 0)
        assert keys(launcher, 2)[0][:2] == (C, 1)
        got = []
        try:
            while True:
                t, body = a.recv(0.3)
                if t == KBKEY:
                    got.append(struct.unpack("<HH", body[:4]))
        except socket.timeout:
            pass
        assert got == [(META, 1), (META, 0), (A, 0)] or got == [(META, 1), (A, 0), (META, 0)], got
        # an app without the flag gets nothing
        oid = [l.split()[0] for l in einkctl("list").stdout.splitlines() if " old " in l][0].strip(":#")
        assert einkctl("focus", oid).returncode == 0
        flush(old, launcher)
        ev(A, 1); ev(A, 0)
        old.quiet(); launcher.quiet(0.05)
        # disconnect with a key held: released
        einkctl("home")
        flush(launcher)
        ev(C, 1)
        keys(launcher, 1)
        os.unlink(kbd)
        os.close(kw)
        kw = None
        assert keys(launcher, 1)[0][:2] == (C, 0)
        assert einkctl("keyboard").stdout.strip() == "layout=de connected=0"
        for c in (launcher, old, a, ov):
            c.close()
    finally:
        if kw is not None:
            os.close(kw)
        err = srv.stop()
    assert "keyboard connected" in err and "keyboard gone" in err
    srv = start()                                               # the layout is stored
    try:
        assert einkctl("keyboard").stdout.strip() == "layout=de connected=0"
        einkctl("keyboard", "us")
    finally:
        srv.stop()
    print("  external keyboard: hotplug, text, layouts, overlay, Home, releases ok")


def test_idle(exe, ctl, tmp):
    """Auto sleep: AUTO_SLEEP from the power config (a "minute" is 400 ms here), the command runs after
    that long without input, touch resets the timer, CTL_IDLE queries and sets (0 = off)."""
    d = os.path.join(tmp, "idle")
    os.makedirs(d)
    with open(os.path.join(d, "b6-power.conf"), "w") as f:
        f.write('USB_STAY_AWAKE=yes\nAUTO_SLEEP="2"\n')
    srv = Server(exe, d)

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def actions():
        return open(srv.actions).read() if os.path.exists(srv.actions) else ""

    try:
        assert einkctl("idle").stdout.strip() == "2"
        a = Client(srv.sock, APP, 0, "app")                # touch goes to an app (its messages unread)
        for _ in range(4):                                 # touch every 0.4 s: never 0.8 s idle
            time.sleep(0.4)
            srv.tap(100, 300)
        assert actions() == "", actions()
        time.sleep(1.2)
        assert actions() == "autosleep\n", actions()
        time.sleep(0.9)                                    # once per period
        assert actions() == "autosleep\nautosleep\n", actions()
        assert einkctl("idle", "0").stdout.strip() == "0"
        time.sleep(1.0)
        assert actions().count("autosleep") == 2
        assert einkctl("idle", "5000").returncode != 0
        assert einkctl("idle", "1").stdout.strip() == "1"
        time.sleep(0.7)
        assert actions().count("autosleep") == 3
    finally:
        srv.stop()
    with open(os.path.join(d, "b6-power.conf"), "w") as f:     # no AUTO_SLEEP line: 10
        f.write("USB_STAY_AWAKE=yes\n")
    srv = Server(exe, d)
    try:
        assert subprocess.run([ctl, "idle"], env=srv.env, capture_output=True, text=True).stdout.strip() == "10"
    finally:
        srv.stop()


def test_keys(exe, ctl, tmp):
    """Soft keys: defaults, forwarded actions (menu next prev ko:), system actions (home overlay
    refresh sleep light app: none), Back closing the overlay, bad settings refused, stored."""
    for f in ("b6-keys.conf", "actions"):
        if os.path.exists(os.path.join(tmp, f)):
            os.unlink(os.path.join(tmp, f))
    srv = Server(exe, tmp)

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def actions():
        return open(srv.actions).read() if os.path.exists(srv.actions) else ""

    try:
        assert einkctl("keys").stdout == "1=menu\n2=home\n3=back\n4=home\n5=overlay\n"
        launcher = Client(srv.sock, LAUNCHER, 0, "launcher")
        a = Client(srv.sock, APP, 0, "app")
        ov = Client(srv.sock, OVERLAY, 0, "overlay")
        time.sleep(0.3)
        for c in (launcher, a, ov):
            while True:
                try:
                    c.recv(0.2)
                except socket.timeout:
                    break
        srv.drain()
        press = [(EV_KEY, None, 1), (EV_SYN, 0, 0), (EV_KEY, None, 0), (EV_SYN, 0, 0)]

        def got(code):
            return [(t, code if c is None else c, v) for t, c, v in press]

        srv.key(KEY_MENU)                                       # 1 = menu: to the app
        assert a.input() == got(KEY_MENU)
        srv.key(KEY_VOLUP)                                      # 5 = overlay: opens it, app gets nothing
        assert ov.focus()[2] == "app"
        ov.expect(VISIBLE)
        a.quiet()
        srv.key(KEY_BACK)                                       # 3 = back: closes the overlay first
        ov.expect(HIDDEN)
        a.quiet()
        srv.key(KEY_VOLUP)
        ov.focus()
        ov.expect(VISIBLE)
        srv.key(KEY_VOLUP)                                      # overlay again: closes it
        ov.expect(HIDDEN)
        srv.drain()

        r = einkctl("keys", "5=next", "4=ko:toc")
        assert r.returncode == 0 and r.stdout == "1=menu\n2=home\n3=back\n4=ko:toc\n5=next\n", r
        assert "4=ko:toc\n5=next\n" in open(srv.keys).read()
        srv.key(KEY_VOLUP)
        assert a.input() == got(KEY_PAGEDOWN)
        srv.key(KEY_VOLDOWN)                                    # ko: action of key 4: KEY_MACRO1 + 3
        assert a.input() == got(KEY_MACRO1 + 3)
        assert einkctl("keys", "5=prev").returncode == 0
        srv.key(KEY_VOLUP)
        assert a.input() == got(KEY_PAGEUP)

        # system actions: not passed on
        assert einkctl("keys", "1=sleep", "2=light", "3=app:Notes", "4=refresh", "5=none").returncode == 0
        srv.key(KEY_MENU)
        srv.key(KEY_HOME)
        t0 = time.time()
        while actions() != "sleep\nlight\n" and time.time() - t0 < 3:
            time.sleep(0.05)
        assert actions() == "sleep\nlight\n", actions()
        srv.key(KEY_BACK)                                       # app:NAME -> LAUNCH to the launcher
        body = launcher.expect(LAUNCH)
        assert body[:48].rstrip(b"\0") == b"Notes", body
        assert einkctl("launch", "Terminal").returncode == 0          # CTL_LAUNCH (overlay "Settings...")
        assert launcher.expect(LAUNCH)[:48].rstrip(b"\0") == b"Terminal"
        srv.key(KEY_VOLDOWN)                                    # refresh: full GC16
        assert "mode=0x4 " in srv.update()
        srv.key(KEY_VOLUP)                                      # none
        a.quiet()
        srv.no_update()

        # home: the launcher to the front
        assert einkctl("keys", "4=home").returncode == 0
        srv.key(KEY_VOLDOWN)
        assert [l for l in einkctl("list").stdout.splitlines() if " focused" in l][0].split()[2] == "launcher"
        a.expect(HIDDEN)                                        # the app went behind, got no key
        a.quiet()

        # refused, nothing changed
        for bad in ("6=menu", "1=bogus", "1=app:", "x"):
            assert einkctl("keys", bad).returncode != 0, bad
        assert einkctl("keys").stdout == "1=sleep\n2=light\n3=app:Notes\n4=home\n5=none\n"
    finally:
        srv.stop()
    srv = Server(exe, tmp)                                      # stored: read at start
    try:
        assert subprocess.run([ctl, "keys"], env=srv.env, capture_output=True, text=True,
                              timeout=10).stdout == "1=sleep\n2=light\n3=app:Notes\n4=home\n5=none\n"
    finally:
        srv.stop()
    os.unlink(srv.keys)


def test_keyzone(exe, tmp):
    """Mainline touch (EINKD_KEYZONE=1 stands in for the edt-ft5x06 name): a finger going down below the
    display (y >= 1448) is soft key 1..5 by x, pressed while down, never a touch; the display stays touch."""
    for f in ("b6-keys.conf", "actions"):
        if os.path.exists(os.path.join(tmp, f)):
            os.unlink(os.path.join(tmp, f))
    srv = Server(exe, tmp, env={"EINKD_KEYZONE": "1"})
    try:
        a = Client(srv.sock, APP, 0, "app")
        time.sleep(0.3)
        while True:
            try:
                a.recv(0.2)
            except socket.timeout:
                break
        srv.drain()
        srv.tap(160, 1505)                                      # key 1 = menu: to the app as a key
        assert a.input() == [(EV_KEY, KEY_MENU, 1), (EV_SYN, 0, 0), (EV_KEY, KEY_MENU, 0), (EV_SYN, 0, 0)]
        srv.tap(562, 1519)                                      # key 3 = back
        assert a.input() == [(EV_KEY, KEY_BACK, 1), (EV_SYN, 0, 0), (EV_KEY, KEY_BACK, 0), (EV_SYN, 0, 0)]
        srv.tap(500, 700)                                       # on the display: a touch, no key
        ev = a.input()
        assert (EV_KEY, BTN_TOUCH, 1) in ev and not any(t == EV_KEY and c != BTN_TOUCH for t, c, _ in ev), ev
        srv.tap(1000, 1447)                                     # last display row: still a touch
        ev = a.input()
        assert (EV_KEY, BTN_TOUCH, 1) in ev, ev
    finally:
        err = srv.stop()
    assert "soft-key zone on" in err, err


def test_power_fallback(exe, ctl, tmp):
    """Q4: "einkctl overlay power" without an overlay client, or with one that does not redraw within 1 s,
    shows einkd's own power menu (box y 360..1100, buttons Power off / Restart / Cancel at y 520 / 710 / 900,
    x 96..975); Restart runs EINKD_POWER_CMD reboot; a tap outside or Back closes it; an overlay that answers
    keeps the menu its own."""
    d = os.path.join(tmp, "powerfb")
    os.makedirs(d)
    font = os.path.join(d, "f.psf")                 # 8x16 PSF2: printable glyphs solid
    glyphs = b"".join((b"\xff" if 0x21 <= i < 0x7F else b"\x00") * 16 for i in range(128))
    with open(font, "wb") as f:
        f.write(struct.pack("<8I", 0x864AB572, 0, 32, 0, 128, 16, 16, 8) + glyphs)
    act = os.path.join(d, "actions")
    srv = Server(exe, d, env={"EINKD_FONT": font, "EINKD_POWER_CMD": "echo power >> " + act})

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def px(x, y):
        return srv.screen()[y * W + x]

    def actions():
        return open(act).read() if os.path.exists(act) else ""

    try:
        a = Client(srv.sock, APP, 0, "app")
        a.fill(0, 0, a.w, a.h, 0xC0)
        a.damage()
        srv.drain()
        # 1. no overlay client: the menu at once (GC16 of the box), app pixels outside it untouched
        assert einkctl("overlay", "power").returncode == 0
        u = srv.gc16()
        assert "area=" + panel(0, 360, W, 741) in u, u
        assert px(500, 520) == 0 and px(536, 362) == 0 and px(200, 600) == 0xFF and px(500, 200) == 0xC0
        a.fill(0, 0, a.w, a.h, 0x80)                 # app draws meanwhile: modal, nothing reaches the panel
        a.damage()
        srv.no_update()
        srv.tap(536, 785)                            # Restart
        u = srv.gc16()
        assert "area=" + panel(0, 360, W, 741) in u and px(500, 520) == 0x80, u   # app's newest content
        for _ in range(20):
            if actions():
                break
            time.sleep(0.05)
        assert actions() == "power reboot\n", actions()
        # 2. overlay client that does not answer: the fallback after 1 s; touch outside closes, no action
        ov = Client(srv.sock, OVERLAY, 0, "overlay")
        time.sleep(0.3)
        srv.drain()
        t0 = time.time()
        assert einkctl("overlay", "power").returncode == 0
        lines = srv.drain(1.5)
        assert any("area=" + panel(0, 360, W, 741) in l for l in lines), lines
        assert time.time() - t0 >= 0.9
        assert px(500, 520) == 0
        srv.tap(500, 200)                            # outside
        srv.gc16()
        assert px(500, 520) == 0x80 and actions() == "power reboot\n"
        # Back closes it and does not reach the app
        assert einkctl("overlay", "power").returncode == 0
        srv.drain(1.5)
        assert px(500, 520) == 0
        while True:
            try:
                a.recv(0.1)
            except socket.timeout:
                break
        srv.key(KEY_BACK)
        srv.gc16()
        assert px(500, 520) == 0x80
        try:
            m = a.recv(0.3)
            assert m[0] != INPUT, "Back reached the app"
        except socket.timeout:
            pass
        # 3. the overlay answers (redraws its power page): no fallback
        while True:
            try:
                ov.recv(0.1)
            except socket.timeout:
                break
        assert einkctl("overlay", "power").returncode == 0
        ov.fill(0, 0, ov.w, ov.h, 0x40)
        ov.damage()
        time.sleep(1.4)
        srv.drain()
        assert px(500, 520) != 0 and px(500, 120) == 0x40
    finally:
        err = srv.stop()
    assert err.count("showing einkd's own") == 3, err
    assert "power menu: echo power" in err


def test_sleep_mode(exe, ctl, tmp):
    """CTL_SLEEP_MODE (einkctl sleep-mode, Settings → Display): default gc16 or EINKD_SLEEP_MODE; a mode set here is
    stored in the policy file and wins over the environment after a restart."""
    d = os.path.join(tmp, "sleepmode")
    os.makedirs(d)

    def einkctl(srv, *args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    srv = Server(exe, d)
    try:
        assert einkctl(srv, "sleep-mode").stdout.strip() == "gc16"
        assert not os.path.exists(srv.state) or "!sleep" not in open(srv.state).read()
        assert einkctl(srv, "sleep-mode", "bogus").returncode == 2
        assert einkctl(srv, "sleep-mode", "app").stdout.strip() == "app"
        assert "!sleep\tapp\n" in open(srv.state).read()
        assert einkctl(srv, "rotate", "1").returncode == 0          # other stored settings keep it
        assert "!sleep\tapp\n" in open(srv.state).read() and "!rotation\t1" in open(srv.state).read()
    finally:
        srv.stop()
    srv = Server(exe, d, env={"EINKD_SLEEP_MODE": "hd"})
    try:
        assert einkctl(srv, "sleep-mode").stdout.strip() == "app"   # stored: wins over the environment
        assert einkctl(srv, "sleep-mode", "regal").stdout.strip() == "regal"
        assert "!sleep\tregal\n" in open(srv.state).read()
    finally:
        srv.stop()
    d2 = os.path.join(tmp, "sleepmode2")
    os.makedirs(d2)
    srv = Server(exe, d2, env={"EINKD_SLEEP_MODE": "hd"})
    try:
        assert einkctl(srv, "sleep-mode").stdout.strip() == "hd"    # nothing stored: the environment
    finally:
        srv.stop()
    print("  sleep-screen mode: query, set, stored, stored wins over EINKD_SLEEP_MODE ok")


def test_sleep_screen(exe, ctl, tmp):
    """einkd's own sleep screen (EINKD_SLEEP_SCREEN, default dim): for a focused app that draws none, the screen
    lightly blurred and faded with the picture of tools/b6_sleep_image.py at the bottom right, one GC16; on
    resume the composed screen again, one GC16, and "redraw" for b6-suspend. An app that draws its own sleep
    screen keeps it."""
    d = os.path.join(tmp, "sleepscreen")
    os.makedirs(d)
    pam = os.path.join(d, "sleep.pam")
    subprocess.run([sys.executable, os.path.join(SRC, "..", "tools", "b6_sleep_image.py"), "-o", pam], check=True)
    head, pic = open(pam, "rb").read().split(b"ENDHDR\n", 1)
    pw, ph = (int(head.split(k)[1].split()[0]) for k in (b"WIDTH", b"HEIGHT"))
    margin = 56

    def einkctl(srv, *args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def px(scr, x, y):
        return scr[y * W + x]

    srv = Server(exe, d, env={"EINKD_SLEEP_SCREEN": "dim", "EINKD_SLEEP_IMAGE": pam})
    try:
        srv.drain()
        a = Client(srv.sock, LAUNCHER, 0, "launcher")                 # no FL_SLEEP: never asked for a sleep screen
        a.fill(0, 0, a.w, a.h, 255)
        a.fill(200, 300, 400, 300, 0)                                 # a black block
        a.damage(0, 0, a.w, a.h, RF_FULL)
        srv.drain()
        before = srv.screen()
        bx, by = a.x + 400, a.y + 450                                 # the block's centre on the screen
        assert px(before, bx, by) == 0 and px(before, 100, a.y + 100) == 255
        r = einkctl(srv, "sleep")
        assert r.returncode == 0, r
        def one_sleep_update(ups):
            """one GC16 of the whole screen (the fake backend has no own-dither GC16: flash + HD pass there)"""
            assert ups and "mode=0x4 " in ups[0] and ups[0].endswith(FULL), ups
            assert len(ups) == 1 or (len(ups) == 2 and "mode=0xb1 " in ups[1] and ups[1].endswith(FULL)), ups
        def until(c, want):
            """the next message of type want; others before it (VISIBLE, PROFILE) are dropped"""
            t, body = c.recv()
            while t != want:
                assert t != 0, "connection closed"
                t, body = c.recv()
            return body
        one_sleep_update(srv.drain(0.4))
        dim = srv.screen()
        assert px(dim, bx, by) == 128, px(dim, bx, by)                # faded: half the contrast
        assert px(dim, 100, a.y + 100) == 255                         # white stays white
        edge = [px(dim, a.x + 200 + k, by) for k in range(-8, 9)]     # blurred: a ramp over the block's edge
        assert edge[0] == 255 and edge[-1] == 128 and edge == sorted(edge, reverse=True) and len(set(edge)) >= 5, edge
        # the picture: bottom right, blended by its alpha (no background: transparent where nothing is drawn)
        x0, y0 = W - margin - pw, H - margin - ph
        for (x, y) in ((98, 118), (98, 128), (216, 20)):               # the reader's body, a letter's stroke
            g, al = pic[(y * pw + x) * 2], pic[(y * pw + x) * 2 + 1]
            assert al == 255 and px(dim, x0 + x, y0 + y) == g, (x, y, g, al, px(dim, x0 + x, y0 + y))
        assert pic[1] == 0 and px(dim, x0, y0) == 255                 # transparent corner: the (white) screen
        assert 0 in dim[(y0 + 20) * W + x0:(y0 + 20) * W + x0 + pw] + dim[(y0 + 34) * W + x0:(y0 + 34) * W + x0 + pw]
        a.fill(0, 0, 50, 50, 0)                                       # asleep: an update is held
        a.damage(0, 0, 50, 50, RF_FAST)
        srv.no_update(0.3)
        assert einkctl(srv, "resume").stdout.strip() == "redraw"      # an update follows: the light waits for it
        ups = srv.drain(0.4)
        assert len(ups) == 1 and "mode=0x4 " in ups[0] and ups[0].endswith(FULL), ups
        after = srv.screen()
        assert px(after, a.x + 10, a.y + 10) == 0 and px(after, bx, by) == 0      # the screen as the apps have it now
        assert after[(a.y + 60) * W:] == before[(a.y + 60) * W:]
        # a sleep cancelled right away: the screen comes back too
        assert einkctl(srv, "sleep").returncode == 0
        assert srv.screen() != after
        assert einkctl(srv, "resume").stdout.strip() == "redraw"
        srv.drain(0.4)
        assert srv.screen() == after
        # an app with FL_SLEEP that draws nothing for the sleep (KOReader without a screensaver): einkd's screen
        b = Client(srv.sock, APP, FL_SLEEP, "app")
        b.fill(0, 0, b.w, b.h, 255)
        b.fill(100, 100, 300, 300, 0)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        srv.drain()
        shown = srv.screen()
        res = {}
        th = threading.Thread(target=lambda: res.setdefault("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.sleep_ready(serial)
        th.join(10)
        assert res["r"].returncode == 0, res
        one_sleep_update(srv.drain(0.4))
        assert px(srv.screen(), b.x + 250, b.y + 250) == 128
        assert einkctl(srv, "resume").stdout.strip() == "redraw"
        until(b, RESUMED)
        srv.drain(0.4)
        assert srv.screen() == shown
        # the app draws its own sleep screen: kept as it is
        th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.fill(0, 0, b.w, b.h, 0x80)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        b.sleep_ready(serial)
        th.join(10)
        srv.drain(0.4)
        own = srv.screen()
        assert px(own, b.x + 250, b.y + 250) == 0x80 and px(own, W - margin - pw // 2, H - margin - ph // 2) == 0x80
        assert einkctl(srv, "resume").stdout.strip() == "redraw"
        until(b, RESUMED)
        srv.drain(0.4)
        # options (CTL_SLEEP_SCREEN): query, set, stored; a bad word changes nothing
        assert einkctl(srv, "sleep-screen").stdout.strip() == "screen=dim blur=2 wake=app clock=off cover=keep digits=fine"
        assert einkctl(srv, "sleep-screen", "blur=9").returncode != 0
        assert einkctl(srv, "sleep-screen", "wake=page", "blur=x").returncode != 0
        assert einkctl(srv, "sleep-screen").stdout.strip() == "screen=dim blur=2 wake=app clock=off cover=keep digits=fine"
        assert einkctl(srv, "sleep-screen", "wake=page").stdout.strip() == "screen=dim blur=2 wake=page clock=off cover=keep digits=fine"
        assert "!sleepscreen\tscreen=dim blur=2 wake=page clock=off cover=keep digits=fine\n" in open(srv.state).read()
        # wake=page: after the app's own sleep screen, einkd puts the screen from before the sleep back at once,
        # drawn as a page (HD, no flash); the app's redraw comes later
        b.fill(0, 0, b.w, b.h, 255)
        b.fill(100, 100, 300, 300, 0)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        srv.drain()
        assert srv.screen() == shown
        th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.fill(0, 0, b.w, b.h, 0x80)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        b.sleep_ready(serial)
        th.join(10)
        srv.drain(0.4)
        assert px(srv.screen(), b.x + 250, b.y + 250) == 0x80
        assert einkctl(srv, "resume").stdout.strip() == "redraw"
        ups = srv.drain(0.4)
        assert len(ups) == 1 and "mode=0x4 " not in ups[0] and ups[0].endswith(FULL), ups
        assert srv.screen() == shown, "the page from before the sleep"
        until(b, RESUMED)
        b.fill(0, 0, b.w, b.h, 255)                               # the app redraws: as always
        b.damage(0, 0, b.w, b.h, RF_FULL)
        assert srv.drain(0.4)
        assert einkctl(srv, "sleep-screen", "wake=app").stdout.strip() == "screen=dim blur=2 wake=app clock=off cover=keep digits=fine"
        # an app whose own sleep screen from the sleep before is still up (presses back to back) and that draws
        # nothing for this sleep: the screen stays as it is, einkd's own is not laid over it
        b.fill(0, 0, b.w, b.h, 0x80)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        srv.drain()
        cover = srv.screen()
        th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.sleep_ready(serial)
        th.join(10)
        assert srv.drain(0.4) == [] and srv.screen() == cover
        einkctl(srv, "resume")
        until(b, RESUMED)
        srv.drain(0.4)
        # ... but when it shows a page again and draws nothing for the sleep ("Leave screen as is" switched on in
        # the app meanwhile), einkd's own sleep screen takes over
        b.fill(0, 0, b.w, b.h, 255)
        b.fill(100, 100, 300, 300, 0)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        srv.drain()
        th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.sleep_ready(serial)
        th.join(10)
        one_sleep_update(srv.drain(0.4))
        assert px(srv.screen(), b.x + 250, b.y + 250) == 128
        einkctl(srv, "resume")
        until(b, RESUMED)
        srv.drain(0.4)
        # blur strength: 0 = faded only (a sharp edge), 4 = a wide ramp; screen=keep: no own sleep screen
        # (a new connection: an app that draws no sleep screens)
        b.close()
        b = Client(srv.sock, APP, FL_SLEEP, "app")
        b.fill(0, 0, b.w, b.h, 255)
        b.fill(100, 100, 300, 300, 0)
        b.damage(0, 0, b.w, b.h, RF_FULL)
        srv.drain()
        ramps = {}
        for blur in (0, 2, 4):
            assert einkctl(srv, "sleep-screen", "blur=%d" % blur).stdout.strip() == "screen=dim blur=%d wake=app clock=off cover=keep digits=fine" % blur
            th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
            th.start()
            serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
            b.sleep_ready(serial)
            th.join(10)
            srv.drain(0.4)
            row = [px(srv.screen(), b.x + x, b.y + 250) for x in range(60, 140)]   # across the square's left edge
            assert row[0] == 255 and row[-1] == 128 and row == sorted(row, reverse=True), (blur, row)
            ramps[blur] = len(set(row))
            assert einkctl(srv, "resume").stdout.strip() == "redraw"
            until(b, RESUMED)
            srv.drain(0.4)
        assert ramps[0] == 2 and ramps[0] < ramps[2] < ramps[4], ramps
        assert einkctl(srv, "sleep-screen", "screen=keep", "blur=2").stdout.strip() == "screen=keep blur=2 wake=app clock=off cover=keep digits=fine"
        th = threading.Thread(target=lambda: res.__setitem__("r", einkctl(srv, "sleep")))
        th.start()
        serial, _ = struct.unpack("<II", until(b, PREPARE_SLEEP))
        b.sleep_ready(serial)
        th.join(10)
        assert srv.drain(0.4) == []
        einkctl(srv, "resume")
        until(b, RESUMED)
    finally:
        srv.stop()
    # stored options win over EINKD_SLEEP_SCREEN at the next start
    srv = Server(exe, d, env={"EINKD_SLEEP_SCREEN": "dim", "EINKD_SLEEP_IMAGE": pam})
    try:
        assert einkctl(srv, "sleep-screen").stdout.strip() == "screen=keep blur=2 wake=app clock=off cover=keep digits=fine"
    finally:
        srv.stop()
    # no picture file: blurred and faded only; EINKD_SLEEP_SCREEN=keep: nothing is drawn, no update on resume
    d2 = os.path.join(tmp, "sleepscreen2")
    os.makedirs(d2)
    for mode in ("dim", "keep"):
        srv = Server(exe, d2, env={"EINKD_SLEEP_SCREEN": mode, "EINKD_SLEEP_IMAGE": os.path.join(d2, "none.pam")})
        try:
            srv.drain()
            a = Client(srv.sock, LAUNCHER, 0, "launcher")
            a.fill(0, 0, a.w, a.h, 0)
            a.damage(0, 0, a.w, a.h, RF_FULL)
            srv.drain()
            before = srv.screen()
            assert einkctl(srv, "sleep").returncode == 0
            ups = srv.drain(0.4)
            if mode == "dim":
                assert ups and "mode=0x4 " in ups[0] and px(srv.screen(), W - 100, H - 100) == 128, ups
                assert einkctl(srv, "resume").stdout.strip() == "redraw"
                assert len(srv.drain(0.4)) == 1 and srv.screen() == before
            else:
                assert ups == [] and srv.screen() == before
                assert einkctl(srv, "resume").stdout.strip() == ""
                srv.no_update(0.3)
        finally:
            srv.stop()
    print("  own sleep screen: dimmed screen + picture as one GC16, restored on resume, app's own screen kept ok")


def test_rotation(exe, ctl, tmp):
    """Q6 rotation (CTL_ROTATE, einkctl rotate): clients get a new CONFIGURE in the landscape size + ORIENT;
    einkd composes in screen coordinates and sends the portrait panel (pixel mapping per rotation); touch in
    screen coordinates; stored in the policy file. A full-screen FL_ROTATES client (KOReader) keeps its portrait
    surface and portrait touch and draws rotated itself."""
    d = os.path.join(tmp, "rotate")
    os.makedirs(d)
    srv = Server(exe, d)

    def einkctl(*args):
        return subprocess.run([ctl, *args], env=srv.env, capture_output=True, text=True, timeout=10)

    def portrait(rot, lx, ly):
        return {0: (lx, ly), 1: (ly, H - 1 - lx), 2: (W - 1 - lx, H - 1 - ly), 3: (W - 1 - ly, lx)}[rot]

    try:
        b = Client(srv.sock, STATUSBAR, 0, "bar")
        a = Client(srv.sock, APP, 0, "app")
        assert (a.w, a.h, a.rot) == (W, H - BAR, 0)
        srv.drain()
        assert einkctl("rotate").stdout.strip() == "0"
        assert einkctl("rotate", "5").returncode != 0
        prev = 0
        for rot in (1, 3, 0, 2):
            assert einkctl("rotate", str(rot)).stdout.strip() == str(rot)
            lw, lh = (H, W) if rot & 1 else (W, H)
            if (rot ^ prev) & 1:                     # size change: new surfaces, the app redraws
                b.configure(skip=True)
                assert (b.x, b.y, b.w, b.h, b.rot) == (0, 0, lw, BAR, rot), (b.w, b.h, b.rot)
                a.configure(skip=True)
                assert (a.x, a.y, a.w, a.h, a.rot) == (0, BAR, lw, lh - BAR, rot), (a.w, a.h, a.rot)
                srv.no_update(0.3)                   # the focus GC16 waits for the app's frame
                a.fill(0, 0, a.w, a.h, 255)
                a.fill(10, 20, 3, 2, 0)              # 3 x 2 black at surface (10, 20) = screen (10, 84)
                a.damage()
            else:                                    # same layout (left <-> right): surfaces and content stay
                b.orient()
                a.orient()
                assert a.rot == rot and (a.w, a.h) == (lw, lh - BAR)
            prev = rot
            u = srv.gc16()
            assert FULL in u, u                      # whole panel
            scr = srv.screen()
            for dx in range(3):
                for dy in range(2):
                    px, py = portrait(rot, 10 + dx, BAR + 20 + dy)
                    assert scr[py * W + px] == 0, (rot, dx, dy)
            px, py = portrait(rot, 13, BAR + 20)
            assert scr[py * W + px] == 255
            # a partial damage: only its rect, in portrait panel coordinates
            a.fill(100, 200, 50, 40, 0)
            a.damage(100, 200, 50, 40, RF_UI)
            u = srv.update()
            x0, y0 = portrait(rot, 100, BAR + 200)
            x1, y1 = portrait(rot, 149, BAR + 239)
            assert "area=" + panel(min(x0, x1), min(y0, y1), abs(x1 - x0) + 1, abs(y1 - y0) + 1) in u, (rot, u)
            srv.drain()
            # touch: the driver's portrait point -> screen -> app surface
            tx, ty = portrait(rot, 400, 500)
            srv.tap(tx, ty)
            ev = a.input()
            assert (EV_ABS, PX, 400) in ev and (EV_ABS, PY, 500 - BAR) in ev, (rot, ev)
        assert "!rotation\t2" in open(srv.state).read()
        assert einkctl("rotate", "left").stdout.strip() == "1"
        b.configure(skip=True)
        a.configure(skip=True)
        a.damage()
        srv.drain()
        # self-rotating full-screen app: portrait surface, portrait touch, ORIENT 1
        k = Client(srv.sock, APP, FL_FULLSCREEN | FL_ROTATES, "reader", first=False)
        assert (k.x, k.y, k.w, k.h, k.rot) == (0, 0, W, H, 1), (k.w, k.h, k.rot)
        k.expect(VISIBLE)
        k.fill(0, 0, W, H, 255)
        k.fill(5, 7, 4, 3, 0)
        k.damage()
        srv.gc16()
        scr = srv.screen()
        assert scr[7 * W + 5] == 0 and scr[9 * W + 8] == 0 and scr[7 * W + 9] == 255
        srv.drain()
        srv.tap(500, 1000)
        ev = k.input()
        assert (EV_ABS, PX, 500) in ev and (EV_ABS, PY, 1000) in ev, ev
        assert einkctl("rotate", "right").stdout.strip() == "3"
        k.configure(skip=True)                                # the same portrait surface, ORIENT 3
        assert (k.w, k.h, k.rot) == (W, H, 3)
        k.close()
    finally:
        srv.stop()
    srv = Server(exe, d)                             # stored rotation
    try:
        assert subprocess.run([ctl, "rotate"], env=srv.env, capture_output=True, text=True).stdout.strip() == "3"
        a = Client(srv.sock, APP, 0, "app")
        assert (a.w, a.h, a.rot) == (H, W - BAR, 3)
        assert subprocess.run([ctl, "rotate", "0"], env=srv.env, capture_output=True, text=True).returncode == 0
        a.configure(skip=True)
        assert (a.w, a.h, a.rot) == (W, H - BAR, 0)
        assert "!rotation" not in open(srv.state).read()
    finally:
        srv.stop()


def test_kms_static():
    """KMS backend rules (einkd_kms.h; runs only on the device): blocking commits, the enabling commit is a
    whole-plane GC16 from a fully written buffer, sleep = CRTC off, waveform values from the enum by name,
    "eink stock" requests when the kernel has the property, no PMIC / I2C / panel access, stock backend when
    there is no e-ink plane."""
    k = open(os.path.join(SRC, "einkd_kms.h")).read()
    d = open(os.path.join(SRC, "einkd.c")).read()
    assert "NONBLOCK" not in k and "TEST_ONLY" not in k                 # every commit waits for the copy
    assert "k->wf[modeset ? 0 : wf]" in k and '{ "gc16", "du", "glr16", "gl16" }' in k
    assert "KWF_GC16, KWF_DU, KWF_GLR16, KWF_GL16, KWF_A2" in d                   # same order as the names above
    assert '{ "a2" }' in k and "&k->wf[4], 1)) k->wf[4] = k->wf[1];" in k   # a2 optional: older kernels -> du
    assert '"eink waveform"' in k and "if (!k->plane) goto no;" in k     # no e-ink plane -> stock backend
    for bad in ("i2c", "I2C", "0x68", "b6_epd", "/sys/", "debug"):
        assert bad not in k, bad
    send = d[d.index("static int hw_send"):d.index("static int hw_open")]
    assert send.index("if (!hw->k.active || stock)") < send.index("hw->k.active ? c : SCREEN")
    assert "(wf == KWF_DU || wf == KWF_A2) && dither == 3" in send and "kms_dither3(hw->k.map" in send
    # stock modes: the property when the kernel has it, 0 on the enabling commit, no einkd self clean then
    assert '"eink stock", NULL, NULL, 0)' in k
    # ... and on the enabling commit only "show nothing" (bit 22), which needs a kernel that has it and is never
    # the first commit after einkd's start; the update then follows as an ordinary commit with its own request.
    # At a resume with a repaint announced the output goes on at once.
    assert "if (k->P.stock) KADD(k->P.stock, modeset ? stock & KMS_STOCK_KEEP : stock);" in k
    assert "#define KMS_STOCK_KEEP (1ull << 22)" in k
    en = k[k.index("static int kms_enable"):]
    assert en.index("if (k->active) return 1;") < en.index("if (!k->commits || !(k->stock_max & KMS_STOCK_KEEP)) return 0;") < \
        en.index("kms_commit(k, 1, 0, KMS_STOCK_KEEP,")
    assert send.index("kms_fill(hw->k.map, hw->k.pitch, hw->screen, SCREEN);") < send.index("kms_enable(&hw->k)") < \
        send.index("if (!hw->k.active || stock)")
    wake = d[d.index("static void hw_wake"):d.index("static int hw_open")]
    # the enabling commit runs in a thread (0.2 s for the bridge, beside the app's drawing); every other use
    # of the KMS state waits for it first
    assert wake.index("if (!hw->kms || hw->waking || hw->k.active) return;") < wake.index("kms_fill(") < \
        wake.index("pthread_create(&hw->wake_th, NULL, hw_wake_run, hw)")
    assert "hw->wake_err = kms_enable(&hw->k) < 0 ? errno : 0;" in d
    assert send.index("hw_join(hw);") < send.index("if (!hw->k.active) {")
    off = d[d.index("static int hw_off"):d.index("static int hw_send")]
    assert off.index("hw_join(hw);") < off.index("return kms_commit(&hw->k, 0, 0, 0, 0, 0, 0, 0);")
    assert d.count("kms_commit(&hw->k, 0,") == 1 and "kms_commit(&hw.k" not in d
    assert "hw_join(&hw);\n\tflush_pending(&s.p, now_ms());" in d
    assert "s->wake_on = s->sleep_app || own;" in d and "if (s.wake_on) { s.wake_on = 0; hw_wake(&hw); s.last_touch = now; }" in d   # no idle off before the redraw
    # idle: output off IDLE_OFF_MS after the last update and touch (not in -F unless asked), on at a touch
    assert 'idle_off_ms = getenv("EINKD_IDLE_OFF_MS") ? atoll(getenv("EINKD_IDLE_OFF_MS")) : fake ? 0 : IDLE_OFF_MS;' in d
    assert "rect_empty(s.p.pend) && s.await < 0 && !s.pw_wait && !count_fingers(s.sent)" in d
    assert "s->last_touch = now;\n\tif (!s->asleep) s->wake_on = 1;" in d
    assert "s.p.self_clean = hw.kms && !hw.k.P.stock;" in d
    assert "kms_stock(hw->k.P.stock != 0, code, dither, kms_ca, kms_af, &p)" in send
    sleep = d[d.index("s.asleep = s.p.hold = 1;\n\t\t\tif (hw.kms"):]
    assert sleep.index("hw_off(&hw)") < sleep.index("sleep_finish(&s, 0)")
    assert ': fake || hw.kms ? NULL : "/sys/kernel/debug/eink_debug/anti_flicker"' in d   # no stock debugfs


def test_bigme_image(st, t):
    """einkd's image processing equals tools/bigme_image.py (model of Bigme's SurfaceFlinger shader):
    synthetic identity colour table always, Bigme's g_c001 when work/super has it (never in git)."""
    sys.path.insert(0, os.path.join(HERE, ".."))
    import bigme_image as B
    ident = os.path.join(t, "ident.bmp")
    open(ident, "wb").write(B.identity_table())
    tables = [(ident, B.load_table(ident))]
    real = os.path.join(HERE, "..", "..", "work", "super", "system", "system", "etc", "g_c001")
    if os.path.exists(real):
        tables.append((real, B.load_table(real)))
    for path, px in tables:
        for c, b, e in ((0, 0, 0), (90, 0, 0), (60, 0, 0), (0, 40, 0), (0, 0, 80), (90, 0, 90), (0, 0, 70), (30, 20, 50)):
            got = subprocess.run([st, "bigme", path, str(c), str(b), str(e)], check=True, capture_output=True,
                                 text=True).stdout.split()
            want = B.curve(c, b, e, px)
            bad = [i for i in range(256) if int(got[i]) != want[i]]
            assert not bad, (path, c, b, e, bad[:8], [(got[i], want[i]) for i in bad[:8]])
    print("einkd bigme image: %d table(s) ok" % len(tables))


def test_dither3(st, t):
    """einkd's stock dither (KMS backend) equals tools/eink_frames.py dither3 (byte-exact against stock A2
    captures) on synthetic images: full screen (four bands) and partial areas (one pass, overlapping rows)."""
    sys.path.insert(0, os.path.join(HERE, ".."))
    import eink_frames as E
    import random
    rnd = random.Random(7)
    ramp = bytes((x * 255 // (E.LW - 1) + (y % 7)) & 0xff for y in range(E.LH) for x in range(E.LW))
    noise = bytes(rnd.randrange(256) for _ in range(E.LW * E.LH))
    src, out = os.path.join(t, "d3.in"), os.path.join(t, "d3.out")
    for img, area in ((ramp, (0, 0, E.LW - 1, E.LH - 1)), (noise, (0, 0, E.LW - 1, E.LH - 1)),
                      (ramp, (101, 203, 700, 650)), (noise, (0, 0, 15, 2)), (noise, (1400, 1000, 1447, 1071))):
        open(src, "wb").write(E.layer_to_screen(img))
        subprocess.run([st, "dither3", src, out, "%d,%d,%d,%d" % area], check=True)
        got = E.screen_to_layer(open(out, "rb").read())
        assert got == bytes(E.dither3(img, area)), area


def main():
    if not shutil.which("cc"):
        print("einkd self-test SKIPPED (no host cc)")
        return
    with tempfile.TemporaryDirectory() as t:
        st = os.path.join(t, "selftest")
        cc(st, "einkd.c", "-DEINKD_SELFTEST")
        out = subprocess.run([st], check=True, capture_output=True, text=True).stdout
        assert "self-test OK" in out, out
        test_dither3(st, t)
        test_bigme_image(st, t)
        exe, ctl, term = (os.path.join(t, n) for n in ("einkd", "einkctl", "einkterm"))
        cc(exe, "einkd.c")
        cc(ctl, "einkctl.c")
        cc(term, "einkterm.c")
        ts = os.path.join(t, "einkterm-st")
        cc(ts, "einkterm.c", "-DEINKTERM_SELFTEST")
        assert "self-test OK" in subprocess.run([ts], check=True, capture_output=True, text=True).stdout

        test_kms_static()
        test_server(exe, ctl, t)
        test_profiles_overlay(exe, ctl, t)
        test_policies(exe, ctl, t)
        test_keys(exe, ctl, t)
        test_keyzone(exe, t)
        test_keyboard(exe, ctl, t)
        test_idle(exe, ctl, t)
        test_idle_output(exe, t)
        test_power_fallback(exe, ctl, t)
        test_rotation(exe, ctl, t)
        test_sleep_mode(exe, ctl, t)
        test_sleep_screen(exe, ctl, t)
        test_sleep_clock(exe, ctl, t)
        test_sleep_clock_dots(exe, ctl, t)
        test_sleep_frost(exe, ctl, t)
        test_first_frame(exe, t)
        test_start_hold(exe, t)
        test_shot(exe, t)
        test_term(exe, term, t)

        if shutil.which("aarch64-linux-gnu-gcc"):
            subprocess.run(["bash", os.path.join(SRC, "build.sh")], check=True,
                           env=dict(os.environ, OUT=os.path.join(t, "arm")), capture_output=True)
            for b in ("einkd", "einkctl", "einkterm"):
                data = open(os.path.join(t, "arm", b), "rb").read()
                assert data[:4] == b"\x7fELF" and int.from_bytes(data[18:20], "little") == 183
    print("einkd self-test OK")


if __name__ == "__main__":
    sys.exit(main())
