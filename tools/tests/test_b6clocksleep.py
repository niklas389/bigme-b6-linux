#!/usr/bin/env python3
"""Self-test for einkd/b6clocksleep.c, run by the real b6-suspend with a faked /sys, interrupts, time and einkd:
the clock's minutes in one process (alarm, handshake, sync rule, one CTL_SLEEP_CLOCK each), and every other wake,
refusal or cancel handed to b6-suspend, which then acts as with its own sleeps."""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_b6suspend as S  # noqa: E402

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
MAGIC, HELLO, CTL, REPLY, OP_CLOCK = 0x324b4945, 1, 4, 0x87, 18
T0 = 1798329600                         # a full minute


class Einkd:
    """Accepts control clients; counts their CTL_SLEEP_CLOCK requests and how many connections there were."""
    def __init__(self, path):
        self.ticks, self.conns, self.status, self.path = 0, 0, 0, path
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.s.bind(path)
        self.s.listen(4)
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            c, _ = self.s.accept()
            self.conns += 1
            while True:
                m = c.recv(2048)
                if not m:
                    break
                magic, typ, _ = struct.unpack("<IHH", m[:8])
                assert magic == MAGIC
                if typ == CTL:
                    assert struct.unpack("<HH", m[8:12]) == (OP_CLOCK, 1)
                    self.ticks += 1
                    c.send(struct.pack("<IHHi", MAGIC, REPLY, 12 + 1024, self.status) + bytes(1024))


class Rig(S.Fake):
    def __init__(self, t, exe, **kw):
        super().__init__(t, mainline=True, **kw)
        os.rename(os.path.join(self.sys, "class/power_supply/chg"), os.path.join(self.sys, "class/power_supply/mt6370-charger"))
        open(os.path.join(t, "policies"), "w").write("!sleepscreen\tscreen=dim clock=always\n")
        self.now = os.path.join(t, "now")
        self.set_now(T0 + 30)
        self.date = os.path.join(t, "date")
        open(self.date, "w").write('#!/bin/sh\nexec date -u -d "@$(cat %s)" "$1"\n' % self.now)
        os.chmod(self.date, 0o755)
        os.makedirs(os.path.join(self.sys, "class/rtc/rtc0"))
        self.w("class/rtc/rtc0/wakealarm", "\n")
        self.w("power/sync_on_suspend", "1\n")
        self.w("class/power_supply/battery/capacity", "80\n")
        self.w("class/power_supply/battery/voltage_now", "4000000\n")
        self.w("class/power_supply/battery/status", "Discharging\n")
        self.e = Einkd(os.path.join(t, "sock"))
        self.exe = exe
        self.seen = []

    def set_now(self, t):
        open(self.now + ".n", "w").write("%d\n" % t)
        os.replace(self.now + ".n", self.now)
        self.t_now = t

    def rtext(self, rel):
        return self.text(os.path.join(self.sys, rel)).strip()

    def serve(self, wakes):
        """One suspend per entry: (seconds slept, interrupt, action before the wake or None)."""
        wc = os.path.join(self.sys, "power/wakeup_count")
        os.remove(wc)
        os.mkfifo(wc)

        def run():
            for dt, irq, act in wakes:
                with open(wc, "w") as f:
                    f.write("7\n")
                with open(wc) as f:
                    self.seen.append((self.rtext("class/rtc/rtc0/wakealarm"), self.rtext("power/sync_on_suspend"),
                                      os.path.exists(os.path.join(self.run, "b6-suspend.asleep")), f.read().strip()))
                self.irq[irq] += 1
                self.w_irqs()
                self.set_now(self.t_now + dt)
                if act:
                    act()
                with open(os.path.join(self.sys, "power/state")) as f:
                    self.mems.append(f.read().strip())
        threading.Thread(target=run, daemon=True).start()

    def go(self, **env):
        return subprocess.run(S.SH + [S.SUSPEND], capture_output=True, text=True, timeout=30, env=self.env(
            B6_DATE=self.date, B6_CLOCKSLEEP=self.exe, B6_CLOCK_NOW=self.now, EINKD_SOCK=self.e.path, TZ="UTC", **env))

    def ectl(self):
        return [c for c in self.text(self.calls).split("\n") if c.startswith("einkctl")]


RTC, KEY = "178", "179"


def main():
    if not shutil.which("cc"):
        print("no cc: skipped")
        return
    with tempfile.TemporaryDirectory() as b:
        exe = os.path.join(b, "b6-clocksleep")
        subprocess.run(["cc", "-O1", "-g", "-fsanitize=address,undefined", "-Wall", "-Wextra", "-Werror", "-o", exe,
                        os.path.join(ROOT, "einkd/b6clocksleep.c")], check=True)

        # 32 minutes, then the power key: one tick each over one connection, no process for them (einkctl is only
        # called for the sleep and the resume), alarms at the minute, the sync only before the first (then every 6 h), no journal lines
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.serve([(31, RTC, None)] + [(60, RTC, None)] * 31 + [(10, KEY, None)])
            r = f.go()
            log = f.text(f.log)
            assert r.returncode == 0 and f.mems == ["mem"] * 33, (r, len(f.mems), log)
            assert f.e.ticks == 32 and f.e.conns == 1, (f.e.ticks, f.e.conns)
            assert f.ectl() == ["einkctl sleep clock", "einkctl resume"], f.ectl()
            assert [s[0] for s in f.seen] == ["+30"] + ["+59"] * 32, f.seen
            assert [i for i, s in enumerate(f.seen) if s[1] == "1"] == [0], f.seen
            assert all(s[2] and s[3] == "7" for s in f.seen)
            assert "sleeping again" not in log and "awake after 33 suspend(s)" in log and "mtk-pmic-keys" in log, log
            assert f.rtext("power/sync_on_suspend") == "1" and f.rtext("class/rtc/rtc0/wakealarm") == "0"
            assert not [x for x in os.listdir(f.run) if x in ("b6-suspend.asleep", "b6-suspend.clock", "b6-suspend.cancel")]
            assert os.path.exists(os.path.join(f.run, "b6-suspend.wakepress"))      # the press is still to come

        # another timed wake inside a minute: b6-suspend logs it and sleeps on; the clock goes on
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.serve([(12, RTC, None), (19, RTC, None), (20, KEY, None)])
            r = f.go()
            log = f.text(f.log)
            assert r.returncode == 0 and len(f.mems) == 3 and f.e.ticks == 1, (r, f.mems, log)
            assert log.count("sleeping again") == 1 and "awake after 3 suspend(s)" in log, log
            assert [s[0] for s in f.seen] == ["+30", "+18", "+59"], f.seen

        # a press noticed only by its mark (b6-power-key ran while the reader was asleep)
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.serve([(31, RTC, lambda: open(os.path.join(f.run, "b6-suspend.pressed"), "w").close())])
            r = f.go()
            assert r.returncode == 0 and len(f.mems) == 1 and "(power key)" in f.text(f.log), (r, f.text(f.log))

        # USB power during the sleep (wall charger, charging): b6-suspend takes over (awake loop), then the key
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)

            def plug():
                f.w("class/power_supply/mt6370-charger/online", "1\n")
                f.w("class/power_supply/mt6370-charger/usb_type", "Unknown SDP [DCP] CDP\n")
            f.serve([(31, RTC, plug), (31, KEY, None)])
            r = f.go(CHARGE_SETTLE="0")
            assert r.returncode == 0 and len(f.mems) == 2, (r, f.text(f.log))
            assert "einkctl sleep-clock" in f.ectl() or f.e.ticks == 1, f.ectl()

        # battery empty: noticed at the 10th sleep, b6-suspend stays awake for the power-off
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.serve([(31, RTC, lambda: f.w("class/power_supply/battery/capacity", "2\n"))] + [(60, RTC, None)] * 9)
            r = f.go()
            assert r.returncode == 0 and len(f.mems) == 10 and "battery empty" in f.text(f.log), (r, f.mems, f.text(f.log))

        # einkd does not take the time: no endless loop in the helper, b6-suspend's own way follows
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.e.status = 11
            f.serve([(31, RTC, None), (31, KEY, None)])
            r = f.go()
            assert r.returncode == 0 and len(f.mems) == 2 and f.ectl()[1:-1] == ["einkctl sleep-clock"], (r, f.ectl(), f.text(f.log))

        # cancelled before a sleep; the alarm is taken back
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            f.serve([(31, RTC, lambda: open(os.path.join(f.run, "b6-suspend.cancel"), "w").close()), (1, RTC, None)])
            r = f.go()
            assert r.returncode == 0 and f.mems == ["mem"] and "cancelled" in f.text(f.log), (r, f.mems, f.text(f.log))
            assert f.rtext("class/rtc/rtc0/wakealarm") == "0"

        # the suspend is refused: b6-suspend's rule for aborted attempts
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            st = os.path.join(f.sys, "power/state")
            os.remove(st)
            os.mkdir(st)                                   # writing fails
            open(f.uptime, "w").write("1000.5 900.0\n")
            open(f.conf, "a").write("ABORT_TIMEOUT=0\n")
            r = f.go()
            assert r.returncode == 1 and "suspend aborted" in f.text(f.log) and "giving up" in f.text(f.log), (r, f.text(f.log))
            assert not os.path.exists(os.path.join(f.run, "b6-suspend.asleep"))

        # an attempt aborted by a wakeup event that is no wake source (battery gauge): tried again, nobody notices
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            st = os.path.join(f.sys, "power/state")
            wc = os.path.join(f.sys, "power/wakeup_count")
            os.remove(st)
            os.mkdir(st)                                   # the first attempt fails
            os.remove(wc)
            os.mkfifo(wc)

            def kernel():
                for k in range(2):
                    with open(wc, "w") as fh:
                        fh.write("7\n")
                    with open(wc) as fh:
                        fh.read()
                    if k == 0:
                        os.rmdir(st)
                        open(st, "w").close()
                f.irq[KEY] += 1                            # the second attempt sleeps; the power key ends it
                f.w_irqs()
                f.set_now(f.t_now + 20)
            threading.Thread(target=kernel, daemon=True).start()
            r = f.go()
            log = f.text(f.log)
            assert r.returncode == 0 and "aborted" not in log and "awake after 1 suspend" in log and f.text(st).strip() == "mem", (r, log)

        # after the helper's own sleeps an aborted attempt is not "giving up" at once (the limit counts from the last sleep)
        with tempfile.TemporaryDirectory() as t:
            f = Rig(t, exe)
            st = os.path.join(f.sys, "power/state")
            open(f.uptime, "w").write("1000.5 900.0\n")

            wc = os.path.join(f.sys, "power/wakeup_count")
            for x in (st, wc):
                os.remove(x)
                os.mkfifo(x)

            def hs():
                with open(wc, "w") as fh:
                    fh.write("7\n")
                with open(wc) as fh:
                    fh.read()

            def kernel():
                hs()
                f.irq[RTC] += 1                                # the alarm of the next minute
                f.w_irqs()
                f.set_now(f.t_now + 30)
                open(f.uptime, "w").write("5000.5 900.0\n")     # an hour of clock sleeps later
                with open(st) as fh:                           # the helper's "mem": it goes on in the same call
                    assert fh.read().strip() == "mem"
                os.remove(st)
                os.mkdir(st)                                   # from now on every attempt fails
                while True:
                    hs()
            threading.Thread(target=kernel, daemon=True).start()

            def cancel():
                import time
                while "suspend aborted" not in f.text(f.log):
                    time.sleep(0.05)
                open(os.path.join(f.run, "b6-suspend.cancel"), "w").close()
            threading.Thread(target=cancel, daemon=True).start()
            r = f.go()
            log = f.text(f.log)
            assert "suspend aborted" in log and "giving up" not in log, (r, log)
    print("b6-clocksleep self-test OK")


if __name__ == "__main__":
    main()
