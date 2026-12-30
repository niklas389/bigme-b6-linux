#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-suspend and b6-power-key on a fake sysfs.

/sys/power/state and wakeup_count are FIFOs served by a thread, which sets the wake reason each
suspend "returns" with. b6light is a stub that logs its calls. Checks: re-suspend after
unwanted wakes, stop on the power key, USB to a computer keeps it awake (a wall charger, DCP, does
not), cancel file, abort limit, display and frontlight restored, battery history hooks, "auto" (idle
timeout), USB_WAKE (plug ends a sleep, unplug or a charger event does not), no sleep while the charger charges
(any charger: waits with the screen off until full, unplugged or the power key), COVER_WAKE (and the kernel
wake sources power/wakeup), policy script (debounce, USB, cancel while running); mainline wake reason from interrupt counts;
b6-battlog."""
import os
import re
import shutil
import stat
import subprocess
import tempfile
import threading
import time

SBIN = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "overlay", "usr",
                    "local", "sbin")
SUSPEND, POWERKEY = os.path.join(SBIN, "b6-suspend"), os.path.join(SBIN, "b6-power-key")
SH = os.environ.get("B6_TEST_SH", "sh").split()   # e.g. "work/busybox-static sh" (aarch64 via qemu)
RTC, KEY = "16 SPM\n333 mt6397-rtc\n", "16 SPM\n325 mtk-pmic-keys\n327 mtk-pmic-keys\n"


class Fake:
    def __init__(self, t, usb=False, mainline=False):
        self.t = t
        self.mainline = mainline
        self.sys, self.run = os.path.join(t, "sys"), os.path.join(t, "run")
        dirs = ["power", "class/power_supply/chg", "class/power_supply/battery"]
        if not mainline:   # mainline: no Android wakeup_reasons, no fbdev
            dirs += ["kernel/wakeup_reasons", "class/graphics/fb0"]
        for d in dirs:
            os.makedirs(os.path.join(self.sys, d))
        os.makedirs(self.run)
        self.w("power/wakeup_count", "7\n")
        self.irqs = os.path.join(t, "interrupts")
        self.irq = {"178": 1, "179": 0, "15": 40}
        self.w_irqs()
        if not mainline:
            self.w("kernel/wakeup_reasons/last_suspend_time", "60 0\n")
            self.w("class/graphics/fb0/blank", "0\n")
        self.w("class/power_supply/chg/type", "USB\n")
        self.w("class/power_supply/chg/online", "1\n" if usb else "0\n")
        self.w("class/power_supply/battery/type", "Battery\n")
        os.mkfifo(os.path.join(self.sys, "power/state"))
        self.log, self.calls = os.path.join(t, "log"), os.path.join(t, "light.calls")
        self.light = os.path.join(t, "b6light")
        with open(self.light, "w") as f:
            # remembers "off" like the real b6light (/run/b6light), so a second "pre" would save 0 0
            st = os.path.join(t, "light.state")
            f.write('#!/bin/sh\necho "$*" >> %s\n[ "$1" = -t ] && shift\ncase $1 in\n status) cat %s 2>/dev/null || echo "cold 40 warm 10" ;;\n'
                    ' off) [ -e %s ] && { sleep 0.3; echo "fade done" >> %s; }; echo "cold 0 warm 0" > %s ;;\n'
                    ' set) echo "cold $2 warm $3" > %s ;;\nesac\nexit 0\n'
                    % (self.calls, st, os.path.join(t, "light.slow"), self.calls, st, st))
        os.chmod(self.light, 0o755)
        self.einkctl = os.path.join(t, "einkctl")
        with open(self.einkctl, "w") as f:
            # "resume" answers as einkd does after an app's sleep screen ($t/einkctl.redraw exists)
            f.write('#!/bin/sh\necho "einkctl $*" >> %s\n[ "$1" = resume ] && [ -e %s ] && echo redraw\nexit 0\n'
                    % (self.calls, os.path.join(t, "einkctl.redraw")))
        os.chmod(self.einkctl, 0o755)
        # rc-service stub: "b6-wifi status" is 0 while $t/wifi.on exists; stop/start logged; start
        # takes 1 s (checks that the background start does not keep the suspend lock)
        self.rc = os.path.join(t, "rc-service")
        on = os.path.join(t, "wifi.on")
        with open(self.rc, "w") as f:
            f.write('#!/bin/sh\ncase $2 in\n status) [ -e %s ] ;;\n stop) echo "rc $*" >> %s; rm -f %s ;;\n'
                    ' start) sleep 1; echo "rc $*" >> %s; touch %s ;;\nesac\n' % (on, self.calls, on, self.calls, on))
        os.chmod(self.rc, 0o755)
        self.wifi_on = on
        self.uptime = os.path.join(t, "uptime")
        open(self.uptime, "w").write("1000.5 900.0\n")
        self.conf = os.path.join(t, "conf")
        open(self.conf, "w").write('WAKE_ON="mtk-pmic-keys hall"\nUSB_STAY_AWAKE=yes\n')
        self.mems = []

    def w(self, rel, text):
        open(os.path.join(self.sys, rel), "w").write(text)

    def w_irqs(self):
        names = {"178": "mt6358-irq  64 Edge      mt6397-rtc", "179": "mt6358-irq  48 Edge      mtk-pmic-keys",
                 "15": "mt-eint   0 Level     ft5426"}
        lines = ["           CPU0       CPU1"]
        lines += [" %s: %10d %10d  %s" % (i, self.irq[i], 0, names[i]) for i in ("15", "178", "179")]
        lines.append(" IPI0:       9       9       Rescheduling interrupts")
        open(self.irqs, "w").write("\n".join(lines) + "\n")

    def env(self, **extra):
        e = dict(os.environ, B6_SYS=self.sys, B6_RUN=self.run, B6_CONF=self.conf, B6_LIGHT=self.light,
                 B6_EINKCTL=self.einkctl, B6_LOG=self.log, B6_UPTIME=self.uptime, B6_RC=self.rc,
                 B6_BT_CMD=os.path.join(self.t, "b6-bluetooth"),      # absent: no Bluetooth (bt_stub)
                 B6_INTERRUPTS=self.irqs, B6_EINKD_STATE=os.path.join(self.t, "policies"))
        e.update(extra)
        return e

    def wakes(self, reasons, on_mem=None):
        """Serve one "mem" per reason; on_mem(i) runs after the i-th was read. wakeup_count becomes a
        FIFO too: the script reads it only after it has evaluated the previous wake, so the next
        reason is set in a fixed order."""
        wc = os.path.join(self.sys, "power/wakeup_count")
        os.remove(wc)
        os.mkfifo(wc)

        def serve():
            for i, r in enumerate(reasons):
                with open(wc, "w") as f:                 # script reads the count
                    f.write("7\n")
                with open(wc) as f:                      # script writes it back
                    f.read()
                if self.mainline:     # the waking interrupt's count rises (and touch while resuming)
                    self.irq["178" if "rtc" in r else "179"] += 1
                    self.irq["15"] += 3
                    self.w_irqs()
                else:
                    self.w("kernel/wakeup_reasons/last_resume_reason", r)
                with open(os.path.join(self.sys, "power/state")) as f:
                    self.mems.append(f.read().strip())
                if on_mem:
                    on_mem(i)
        th = threading.Thread(target=serve, daemon=True)
        th.start()
        return th

    def suspend(self, *args):
        return subprocess.run(SH + [SUSPEND, *args], env=self.env(), capture_output=True, text=True, timeout=20)

    def text(self, path):
        return open(path).read() if os.path.exists(path) else ""


def main():
    for tool in ("flock", "sh"):
        if not shutil.which(tool):
            print("b6-suspend self-test SKIPPED (no %s)" % tool)
            return
    for s in (SUSPEND, POWERKEY):
        subprocess.run(["sh", "-n", s], check=True)
        assert os.stat(s).st_mode & stat.S_IXUSR, s

    # 0. battery empty at a timed wake: no further sleep (the power-off started at that wake was frozen for 3 h,
    #    2026-12-17); a normal timed wake logs the battery for the per-period drain
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        f.w("class/power_supply/battery/status", "Discharging\n")
        f.w("class/power_supply/battery/capacity", "40\n")
        f.w("class/power_supply/battery/voltage_now", "3800000\n")

        def drained(i):
            if i == 1:
                f.w("class/power_supply/battery/capacity", "2\n")
        th = f.wakes([RTC, RTC, RTC], on_mem=drained)
        r = f.suspend()
        th.join(2)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"] * 2, (r, f.mems, log)
        assert "sleeping again, battery 40% 3800mV" in log and "battery empty (2% 3800mV): staying awake" in log, log
        f.w("class/power_supply/battery/capacity", "40\n")
    with tempfile.TemporaryDirectory() as t:                     # under 3.45 V counts as empty; charging never does
        f = Fake(t)
        f.w("class/power_supply/battery/status", "Discharging\n")
        f.w("class/power_supply/battery/capacity", "9\n")
        f.w("class/power_supply/battery/voltage_now", "3440000\n")
        th = f.wakes([RTC, RTC])
        r = f.suspend()
        th.join(2)
        assert f.mems == ["mem"] and "battery empty" in f.text(f.log), (f.mems, f.text(f.log))
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        f.w("class/power_supply/battery/status", "Charging\n")
        f.w("class/power_supply/battery/capacity", "1\n")
        th = f.wakes([RTC, KEY])
        r = f.suspend()
        th.join(5)
        assert f.mems == ["mem"] * 2 and "battery empty" not in f.text(f.log), (f.mems, f.text(f.log))

    # 1. charger alarm twice, then the power key: three suspends, display and light restored
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        th = f.wakes([RTC, RTC, KEY])
        r = f.suspend()
        th.join(5)
        assert r.returncode == 0 and f.mems == ["mem"] * 3, (r, f.mems)
        log = f.text(f.log)
        assert log.count("sleeping again") == 2 and "awake after 3 suspend(s)" in log, log
        assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "0"
        # the light fades out while the sleep screen is prepared (in parallel: either order in the call log)
        calls = f.text(f.calls).split("\n")
        assert calls[0] == "status" and sorted(calls[1:3]) == ["-t off", "einkctl sleep"] and \
            calls[3:5] == ["einkctl resume", "-t set 40 10"], calls
        # woken by the key and its press not handled yet: stamped (uptime in 1/100 s) for b6-power-key; the phase
        # files are gone
        assert f.text(os.path.join(f.run, "b6-suspend.wakepress")).strip() == "100050"
        assert not any(os.path.exists(os.path.join(f.run, "b6-suspend." + n)) for n in ("asleep", "pressed", "waking", "again"))
        assert not os.path.exists(os.path.join(f.run, "b6-suspend.light"))

    # 1b. WiFi running: stopped before the first suspend (not again on re-suspend), started in the
    #     background after the wake; the suspend lock is free while the start still runs
    with tempfile.TemporaryDirectory() as t:
        import time
        f = Fake(t)
        open(f.wifi_on, "w").close()
        th = f.wakes([RTC, KEY])
        r = f.suspend()
        th.join(5)
        assert r.returncode == 0 and f.mems == ["mem"] * 2, (r, f.mems)
        calls = f.text(f.calls).split("\n")
        # the stop runs in the background while the sleep screen is drawn
        assert sorted(calls[:4]) == ["-t off", "einkctl sleep", "rc b6-wifi stop", "status"], calls
        assert calls.index("rc b6-wifi stop") < calls.index("einkctl resume"), calls   # awaited before the suspend
        assert calls.count("rc b6-wifi stop") == 1 and "WiFi off for the sleep" in f.text(f.log)
        assert subprocess.run(["flock", "-n", os.path.join(f.run, "b6-suspend.lock"), "true"]).returncode == 0
        for _ in range(30):
            if "rc b6-wifi start" in f.text(f.calls):
                break
            time.sleep(0.1)
        assert f.text(f.calls).split("\n")[-2] == "rc b6-wifi start", f.text(f.calls)
        assert not os.path.exists(os.path.join(f.run, "b6-suspend.wifi"))
    # 1c. Bluetooth on: off once before the first suspend, not on again between two sleeps, on after the wake;
    #     off already: untouched
    for on in (True, False):
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t)
            bt, st = os.path.join(t, "b6-bluetooth"), os.path.join(t, "bt.on")
            with open(bt, "w") as fh:
                fh.write('#!/bin/sh\ncase $1 in\n status) [ -e %s ] && echo on || echo off ;;\n'
                         ' off) sleep 0.3; echo "bt off" >> %s; rm -f %s ;;\n on) echo "bt on" >> %s; touch %s ;;\nesac\n'
                         % (st, f.calls, st, f.calls, st))
            os.chmod(bt, 0o755)
            if on:
                open(st, "w").close()
            th = f.wakes([RTC, RTC, KEY])
            r = f.suspend()
            th.join(5)
            assert r.returncode == 0 and f.mems == ["mem"] * 3, (r, f.mems)
            for _ in range(30):
                if os.path.exists(st) or not on:
                    break
                time.sleep(0.1)
            calls = [c for c in f.text(f.calls).split("\n") if c.startswith("bt ")]
            assert calls == (["bt off", "bt on"] if on else []), calls
            assert not os.path.exists(os.path.join(f.run, "b6-suspend.bt"))
    # WIFI_SLEEP=on: WiFi untouched
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        open(f.wifi_on, "w").close()
        open(f.conf, "a").write("WIFI_SLEEP=on\n")
        th = f.wakes([KEY])
        assert f.suspend().returncode == 0
        th.join(5)
        assert "rc b6-wifi" not in f.text(f.calls), f.text(f.calls)

    # 2. USB power connected and USB_STAY_AWAKE=yes: no suspend at all
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        open(f.wifi_on, "w").close()
        assert f.suspend().returncode == 0
        assert f.mems == [] and "staying awake after 0" in f.text(f.log), f.text(f.log)
        assert "rc b6-wifi" not in f.text(f.calls), "WiFi stopped although no suspend happened"
        assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "0"
        assert f.suspend("usb-online").returncode == 0
    with tempfile.TemporaryDirectory() as t:
        assert Fake(t).suspend("usb-online").returncode == 1

    # 2b. USB plugged in during sleep (USB_WAKE=yes, default): the wake comes before the charger reports
    #     online; the plug ends the sleep within USB_WAKE_WAIT
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        usb_plug = "16 SPM\n163 type_c_port0-IRQ\n"
        th = f.wakes([usb_plug], on_mem=lambda i: threading.Timer(
            1.0, f.w, ("class/power_supply/chg/online", "1\n")).start())
        r = f.suspend()
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"], (r, f.mems, log)
        assert "awake after 1" in log and "sleeping again" not in log, log
        assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "0"

    # 2c. USB_WAKE=no: the plug wake is not wanted ("sleeping again"); the loop still ends once USB is online
    #     (USB_STAY_AWAKE, computer)
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        open(f.conf, "a").write("USB_WAKE=no\n")
        th = f.wakes([usb_plug], on_mem=lambda i: threading.Timer(
            1.0, f.w, ("class/power_supply/chg/online", "1\n")).start())
        r = f.suspend()
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"], (r, f.mems, log)
        assert "sleeping again" in log and "staying awake after 1" in log, log

    # 2d. charger wake without a plug (USB stays off): wait USB_WAKE_WAIT, then sleep again; unplug wake
    #     (USB on before, wall charger, USB_STAY_AWAKE=no) is not wanted either
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        open(f.conf, "a").write("USB_WAKE_WAIT=2\n")
        th = f.wakes([usb_plug, KEY])
        r = subprocess.run(SH + [SUSPEND], env=f.env(B6_SLEEP="0.2"), capture_output=True, text=True, timeout=20)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"] * 2 and log.count("sleeping again") == 1, (f.mems, log)
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        f.w("class/power_supply/chg/usb_type", "SDP [DCP]\n")
        open(f.conf, "a").write("USB_STAY_AWAKE=no\nUSB_WAKE_WAIT=1\n")
        th = f.wakes([usb_plug, KEY], on_mem=lambda i: i or f.w("class/power_supply/chg/online", "0\n"))
        r = subprocess.run(SH + [SUSPEND], env=f.env(B6_SLEEP="0.2"), capture_output=True, text=True, timeout=20)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"] * 2 and log.count("sleeping again") == 1, (f.mems, log)

    # 2d2. no sleep while the charger charges (any charger; the charging temperature rule needs the system awake):
    #      wall charger, charging: screen off, no suspend; full -> suspend; a timed wake at which the charger
    #      charges again -> held again, then the next suspend; the power key (cancel file) ends the wait at once
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        f.w("class/power_supply/chg/usb_type", "Unknown SDP [DCP] CDP\n")
        f.w("class/power_supply/battery/status", "Charging\n")
        th = f.wakes([RTC, KEY], on_mem=lambda i: i or f.w("class/power_supply/battery/status", "Charging\n"))
        p = subprocess.Popen(SH + [SUSPEND], env=f.env(CHARGE_SETTLE="0.1", CHARGE_POLL="0.01"))
        time.sleep(1.0)
        assert f.mems == [] and "charging: staying awake with the screen off" in f.text(f.log), f.text(f.log)
        assert "einkctl sleep" in f.text(f.calls) and os.path.exists(os.path.join(f.run, "b6-screen.off"))
        f.w("class/power_supply/battery/status", "Full\n")             # full: the first suspend
        for _ in range(50):
            if len(f.mems) == 1 and f.text(f.log).count("charging: staying awake") == 2:
                break
            time.sleep(0.1)
        log = f.text(f.log)
        assert len(f.mems) == 1 and log.count("charging: staying awake") == 2 and "charging ended (Full)" in log, log
        f.w("class/power_supply/battery/status", "Full\n")             # topped up: the second suspend, key wake
        assert p.wait(10) == 0
        th.join(5)
        log = f.text(f.log)
        assert f.mems == ["mem"] * 2 and log.count("charging ended (Full)") == 2 and "sleeping again" in log, log
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        f.w("class/power_supply/chg/usb_type", "Unknown SDP [DCP] CDP\n")
        f.w("class/power_supply/battery/status", "Charging\n")
        p = subprocess.Popen(SH + [SUSPEND], env=f.env(CHARGE_POLL="0.05"))
        time.sleep(0.8)
        t0 = time.time()
        open(os.path.join(f.run, "b6-suspend.cancel"), "w").close()   # b6-power-key's "press while going to sleep"
        assert p.wait(10) == 0 and time.time() - t0 < 1.0, time.time() - t0
        log = f.text(f.log)
        assert f.mems == [] and "cancelled" in log and "einkctl resume" in f.text(f.calls), log
    # unplugged while it waits: sleeps; "Not charging" (temperature stop) and USB off with a stale status: no wait
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        f.w("class/power_supply/chg/usb_type", "Unknown SDP [DCP] CDP\n")
        f.w("class/power_supply/battery/status", "Charging\n")
        th = f.wakes([KEY])
        p = subprocess.Popen(SH + [SUSPEND], env=f.env(CHARGE_POLL="0.01"))
        time.sleep(0.8)
        assert f.mems == []
        f.w("class/power_supply/chg/online", "0\n")
        assert p.wait(10) == 0
        th.join(5)
        assert f.mems == ["mem"], f.text(f.log)
    for usb, status in ((True, "Not charging\n"), (False, "Charging\n")):
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t, usb=usb)
            f.w("class/power_supply/chg/usb_type", "Unknown SDP [DCP] CDP\n")
            f.w("class/power_supply/battery/status", status)
            th = f.wakes([KEY])
            r = f.suspend()
            th.join(5)
            assert r.returncode == 0 and f.mems == ["mem"] and "charging:" not in f.text(f.log), f.text(f.log)

    # 2e. cover: opening wakes with COVER_WAKE=yes (mainline name "cover", V1 "hall"), not with COVER_WAKE=no;
    #     kernel wake sources follow USB_WAKE / COVER_WAKE (power/wakeup of the MT6371 and the cover switch)
    cover = "16 SPM\n20 cover\n"
    for setting, mems in (("yes", ["mem"]), ("no", ["mem"] * 2)):
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t)
            open(f.conf, "w").write('WAKE_ON="mtk-pmic-keys"\nUSB_STAY_AWAKE=yes\nCOVER_WAKE=%s\nUSB_WAKE=%s\n'
                                    % (setting, setting))
            for d, name in (("bus/i2c/devices/3-0034", "mt6370"), ("bus/i2c/devices/0-0038", "ft5426"),
                            ("bus/platform/devices/cover-switch", None)):
                os.makedirs(os.path.join(f.sys, d, "power"))
                f.w(d + "/power/wakeup", "enabled\n" if setting == "no" else "disabled\n")
                if name:
                    f.w(d + "/name", name + "\n")
            th = f.wakes([cover, KEY])
            r = f.suspend()
            th.join(5)
            assert r.returncode == 0 and f.mems == mems, (setting, f.mems, f.text(f.log))
            want = "enabled" if setting == "yes" else "disabled"
            assert f.text(os.path.join(f.sys, "bus/i2c/devices/3-0034/power/wakeup")).strip() == want
            assert f.text(os.path.join(f.sys, "bus/platform/devices/cover-switch/power/wakeup")).strip() == want
            assert f.text(os.path.join(f.sys, "bus/i2c/devices/0-0038/power/wakeup")).strip() != want  # untouched

    # 3. cancel file created during the first sleep ends the loop after that wake
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        th = f.wakes([RTC, KEY], on_mem=lambda i: open(os.path.join(f.run, "b6-suspend.cancel"), "w").close())
        assert f.suspend().returncode == 0
        assert f.mems == ["mem"] and "cancelled" in f.text(f.log), (f.mems, f.text(f.log))
        assert not os.path.exists(os.path.join(f.run, "b6-suspend.cancel"))
        th.join(0.1)

    # 3b. a press while the reader goes to sleep (here: while WiFi stops) is seen right before the kernel is asked:
    #     no suspend, screen on again, WiFi started again
    with tempfile.TemporaryDirectory() as t:
        import time
        f = Fake(t)
        open(f.wifi_on, "w").close()
        open(f.rc, "w").write('#!/bin/sh\ncase $2 in\n status) [ -e %s ] ;;\n stop) sleep 0.4; echo "rc $*" >> %s; '
                              ': > %s/b6-suspend.cancel ;;\n start) echo "rc $*" >> %s ;;\nesac\n'
                              % (f.wifi_on, f.calls, f.run, f.calls))
        r = f.suspend()
        assert r.returncode == 0 and f.mems == [] and "cancelled" in f.text(f.log), (r, f.text(f.log))
        for _ in range(20):
            if "rc b6-wifi start" in f.text(f.calls):
                break
            time.sleep(0.1)
        calls = f.text(f.calls).split("\n")
        assert calls.index("rc b6-wifi stop") < calls.index("einkctl resume") < calls.index("rc b6-wifi start"), calls
        assert not os.path.exists(os.path.join(f.run, "b6-suspend.asleep"))
    # 3c. the key's press is handled while b6-suspend.asleep exists (the reader slept): a wanted wake whatever the
    #     interrupt counts say, and no stamp is left for a later press
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        th = f.wakes([RTC, RTC], on_mem=lambda i: i == 0 and open(os.path.join(f.run, "b6-suspend.pressed"), "w").close())
        assert f.suspend().returncode == 0
        assert f.mems == ["mem"] and "(power key)" in f.text(f.log) and "awake after 1" in f.text(f.log), f.text(f.log)
        assert not any(os.path.exists(os.path.join(f.run, "b6-suspend." + n)) for n in ("asleep", "pressed", "wakepress"))
        th.join(0.1)
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        th = f.wakes([KEY], on_mem=lambda i: open(os.path.join(f.run, "b6-suspend.pressed"), "w").close())
        assert f.suspend().returncode == 0 and f.mems == ["mem"]
        th.join(5)
        assert not any(os.path.exists(os.path.join(f.run, "b6-suspend." + n)) for n in ("asleep", "pressed", "wakepress"))
    # 3d. a press that makes the kernel refuse the suspend: awake at once, no retry
    with tempfile.TemporaryDirectory() as t:
        import time
        f = Fake(t)
        wc, st = os.path.join(f.sys, "power/wakeup_count"), os.path.join(f.sys, "power/state")
        os.remove(wc); os.mkfifo(wc); os.remove(st); os.mkdir(st)      # "echo mem" fails

        def serve():
            with open(wc, "w") as fh:
                fh.write("7\n")
            while not os.path.exists(os.path.join(f.run, "b6-suspend.asleep")):
                time.sleep(0.01)
            open(os.path.join(f.run, "b6-suspend.pressed"), "w").close()
            with open(wc) as fh:
                fh.read()
        th = threading.Thread(target=serve, daemon=True)
        th.start()
        r = f.suspend()
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and "power key while suspending: staying awake" in log and "aborted" not in log, log
        assert "einkctl resume" in f.text(f.calls)
    # 3d2. the key aborts the suspend at the press (kernel patch 0032), b6-power-key's cancel comes at the
    #      release: the loop waits for it instead of trying again; awake well inside a second
    with tempfile.TemporaryDirectory() as t:
        import time
        f = Fake(t)
        wc, st = os.path.join(f.sys, "power/wakeup_count"), os.path.join(f.sys, "power/state")
        os.remove(wc); os.mkfifo(wc); os.remove(st); os.mkdir(st)      # "echo mem" fails

        def serve():
            with open(wc, "w") as fh:
                fh.write("7\n")
            while not os.path.exists(os.path.join(f.run, "b6-suspend.asleep")):
                time.sleep(0.01)
            with open(wc) as fh:
                fh.read()
            time.sleep(0.2)
            open(os.path.join(f.run, "b6-suspend.cancel"), "w").close()
        th = threading.Thread(target=serve, daemon=True)
        th.start()
        t0 = time.time()
        r = f.suspend()
        dt = time.time() - t0
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and "cancelled" in log and "aborted" not in log and dt < 1.0, (dt, log)
        assert "einkctl resume" in f.text(f.calls)
    # 3e. phases of the wake-up: b6-suspend.waking until the screen is on (einkctl resume runs inside it),
    #     b6-suspend.woke after it (the battery log runs inside it); a press in the second phase
    #     (b6-suspend.again): asleep again when the script is done
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        R = lambda n: os.path.join(f.run, "b6-suspend." + n)
        open(f.einkctl, "w").write('#!/bin/sh\necho "einkctl $*" >> %s\nif [ "$1" = resume ]; then\n'
                                   '  [ -e %s ] && [ ! -e %s ] && echo "resume in waking" >> %s\nfi\nexit 0\n'
                                   % (f.calls, R("waking"), R("woke"), f.calls))
        bl = os.path.join(t, "battlog")
        open(bl, "w").write('#!/bin/sh\nif [ "$1" = awake ] && [ ! -e %s/once ]; then\n  : > %s/once\n'
                            '  [ -e %s ] && [ ! -e %s ] && : > %s\nfi\nexit 0\n' % (t, t, R("woke"), R("waking"), R("again")))
        os.chmod(bl, 0o755)
        th = f.wakes([KEY, KEY])
        r = subprocess.run(SH + [SUSPEND], env=f.env(B6_BATTLOG=bl), capture_output=True, text=True, timeout=30)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem", "mem"], (r, f.mems, log)
        assert "power key while waking up: sleeping again" in log and log.count("awake after 1 suspend(s)") == 2, log
        calls = f.text(f.calls).split("\n")
        assert calls.count("einkctl sleep") == 2 and calls.count("resume in waking") == 2, calls
        assert not any(os.path.exists(R(n)) for n in ("again", "waking", "woke", "cancel"))

    # 4. every attempt aborted (wakeup_count not writable): give up after ABORT_TIMEOUT, display
    #    restored; active wakeup sources logged; USB plugged in during the aborts ends the loop
    if os.geteuid() != 0:
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t)
            os.chmod(os.path.join(f.sys, "power/wakeup_count"), 0o444)
            os.makedirs(os.path.join(f.sys, "kernel/debug"))
            f.w("kernel/debug/wakeup_sources", "name\tactive_count\tevent_count\twakeup_count\texpire_count\t"
                "active_since\ttotal_time\nchg_lock\t1\t1\t0\t0\t1500\t9\nidle\t1\t1\t0\t0\t0\t9\n")
            open(f.conf, "a").write("ABORT_TIMEOUT=2\n")
            r = subprocess.run(SH + [SUSPEND], env=f.env(B6_UPTIME="/proc/uptime"), capture_output=True,
                               text=True, timeout=30)
            log = f.text(f.log)
            assert r.returncode == 1 and "giving up after" in log, (r, log)
            assert "active: chg_lock \n" in log and "idle" not in log, log
            assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "0"
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t)
            os.chmod(os.path.join(f.sys, "power/wakeup_count"), 0o444)
            threading.Timer(1.5, f.w, ("class/power_supply/chg/online", "1\n")).start()
            r = subprocess.run(SH + [SUSPEND], env=f.env(B6_UPTIME="/proc/uptime"), capture_output=True,
                               text=True, timeout=30)
            assert r.returncode == 0 and "staying awake after 0" in f.text(f.log), f.text(f.log)

    # 5. pre / post alone (screen off/on; elogind hook form); a second pre keeps the saved light
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        assert f.suspend("pre").returncode == 0
        assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "4"
        assert os.path.exists(os.path.join(f.run, "b6-screen.off"))
        assert f.suspend("pre").returncode == 0
        assert f.text(os.path.join(f.run, "b6-suspend.light")).strip() == "cold 40 warm 10"
        assert f.suspend("post").returncode == 0
        assert f.text(os.path.join(f.sys, "class/graphics/fb0/blank")).strip() == "0"
        assert not os.path.exists(os.path.join(f.run, "b6-screen.off"))
        assert f.text(f.calls).split("\n")[-2:-1] == ["-t set 40 10"], f.text(f.calls)
        assert f.suspend("bogus").returncode == 2

    # 5-fade. the fade runs beside the sleep-screen handshake and "pre" returns only when the light is off
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        open(os.path.join(t, "light.slow"), "w").close()
        assert f.suspend("pre").returncode == 0
        calls = f.text(f.calls).split("\n")
        assert "-t off" in calls and "-i" not in " ".join(calls), calls              # faded, not switched
        assert calls.index("einkctl sleep") < calls.index("fade done"), calls        # in parallel
        assert f.text(os.path.join(t, "light.state")).strip() == "cold 0 warm 0"      # awaited

    # 5a. screen on, mainline e-ink driver: the light comes back when the first update after the resume is on
    #     the panel (b6eink/state: a new seq, not busy, nothing pending); bounded when no update comes;
    #     WAKE_LIGHT=with: at once
    with tempfile.TemporaryDirectory() as t:
        import time
        f = Fake(t)
        state = "kernel/debug/b6eink/state"
        os.makedirs(os.path.dirname(os.path.join(f.sys, state)))
        f.w(state, "seq 7 busy 0 pending 0 known 1 enabled 0\n")
        # no sleep screen from an app (launcher in front): no update follows, the light is back at once
        assert f.suspend("pre").returncode == 0
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        assert time.time() - t0 < 1.0
        assert f.text(f.calls).split("\n")[-3:-1] == ["einkctl resume", "-t set 40 10"], f.text(f.calls)
        open(os.path.join(t, "einkctl.redraw"), "w").close()
        assert f.suspend("pre").returncode == 0
        threading.Timer(0.3, f.w, (state, "seq 8 busy 1 pending 0 known 1 enabled 1\n")).start()
        threading.Timer(0.7, f.w, (state, "seq 8 busy 0 pending 0 known 1 enabled 1\n")).start()
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        dt = time.time() - t0
        assert 0.65 < dt < 1.4, dt
        assert f.text(f.calls).split("\n")[-3:-1] == ["einkctl resume", "-t set 40 10"], f.text(f.calls)
        # a chain (KOReader: GC16, then the HD pass): the light is back when the first update is done
        # (b6eink/last reports it), not when the queue is empty; the state's seq says nothing here (the
        # chained update is numbered while the first still runs: light before the GC16 was over, 2026-12-21)
        last = "kernel/debug/b6eink/last"
        assert f.suspend("pre").returncode == 0
        f.w(state, "seq 8 busy 0 pending 0 known 1 enabled 1\n")
        f.w(last, "seq 8 commits 1\nwaveform stock slot 0 built 0\n")
        threading.Timer(0.2, f.w, (state, "seq 10 busy 2 pending 0 known 1 enabled 1\n")).start()
        threading.Timer(0.7, f.w, (last, "seq 9 commits 1\nwaveform stock slot 0 built 0\n")).start()
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        dt = time.time() - t0
        assert 0.65 < dt < 1.3, dt
        f.w(state, "seq 10 busy 0 pending 0 known 1 enabled 1\n")
        os.remove(os.path.join(f.sys, last))
        # no update at all: the light still comes back, after at most ~1.5 s
        assert f.suspend("pre").returncode == 0
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        dt = time.time() - t0
        assert 1.4 < dt < 3.5, dt
        assert f.text(f.calls).split("\n")[-2:-1] == ["-t set 40 10"], f.text(f.calls)
        # WAKE_LIGHT=with: no wait
        open(f.conf, "a").write("WAKE_LIGHT=with\n")
        assert f.suspend("pre").returncode == 0
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        assert time.time() - t0 < 1.0
        assert f.text(f.calls).split("\n")[-2:-1] == ["-t set 40 10"], f.text(f.calls)
        # light was off before the screen went off: nothing to restore, no wait
        open(f.conf, "a").write("WAKE_LIGHT=after\n")
        open(os.path.join(t, "light.state"), "w").write("cold 0 warm 0\n")
        assert f.suspend("pre").returncode == 0
        t0 = time.time()
        assert f.suspend("post").returncode == 0
        assert time.time() - t0 < 1.0 and f.text(f.calls).split("\n")[-2] == "einkctl resume", f.text(f.calls)
        # a level saved by a screen-off that was not undone (presses back to back) survives a pre that finds
        # the light off, and the next post restores it
        open(os.path.join(f.run, "b6-suspend.light"), "w").write("cold 40 warm 10\n")
        assert f.suspend("pre").returncode == 0
        assert f.text(os.path.join(f.run, "b6-suspend.light")).strip() == "cold 40 warm 10"
        assert f.suspend("post").returncode == 0
        assert "-t set 40 10" in f.text(f.calls).split("\n")[-3:], f.text(f.calls)

    # 5b. watch: screen off on USB, then unplugged -> suspend; wake by key restores screen and light
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        assert f.suspend("pre").returncode == 0
        th = f.wakes([KEY])
        threading.Timer(0.5, f.w, ("class/power_supply/chg/online", "0\n")).start()
        r = subprocess.run(SH + [SUSPEND, "watch"], env=f.env(WATCH_INTERVAL="0.2"), capture_output=True,
                           text=True, timeout=30)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"], (r, f.mems, log)
        assert "USB (computer) gone" in log and "awake after 1" in log, log
        assert not os.path.exists(os.path.join(f.run, "b6-screen.off"))
        assert f.text(f.calls).split("\n")[-2:-1] == ["-t set 40 10"], f.text(f.calls)
    # watch ends when the screen is switched on (marker gone), without suspending
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        r = subprocess.run(SH + [SUSPEND, "watch"], env=f.env(WATCH_INTERVAL="0.2"), capture_output=True,
                           text=True, timeout=10)
        assert r.returncode == 0 and f.mems == []

    # 6. policy: b6-power-key with a stub b6-suspend that logs its arguments
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        stub = os.path.join(t, "stub")
        open(stub, "w").write('#!/bin/sh\n[ "$1" = usb-host ] && exec %s usb-host\necho "$*" >> %s/stub.log\n'
                              '[ "$1" = pre ] && : > %s/b6-screen.off\n[ "$1" = post ] && rm -f %s/b6-screen.off\nexit 0\n'
                              % (SUSPEND, t, f.run, f.run))
        os.chmod(stub, 0o755)
        env = f.env(B6_SUSPEND=stub)
        key = lambda: subprocess.run(SH + [POWERKEY], env=env, capture_output=True, text=True, timeout=10)
        stublog = os.path.join(t, "stub.log")
        assert key().returncode == 0 and f.text(stublog) == "now\n", f.text(stublog)
        # the press that woke the reader: stamped by b6-suspend (uptime 1000.5 = 100050), swallowed once within
        # 1.5 s; no time window otherwise: the next press counts at once
        wp, R = os.path.join(f.run, "b6-suspend.wakepress"), lambda n: os.path.join(f.run, "b6-suspend." + n)
        open(wp, "w").write("100000\n")
        key()
        assert f.text(stublog) == "now\n" and not os.path.exists(wp), "press that woke the device was not ignored"
        key()
        assert f.text(stublog) == "now\nnow\n", "press right after a wake was ignored"
        open(wp, "w").write("99000\n")                           # an old stamp (10 s): not that press
        key()
        assert f.text(stublog) == "now\nnow\nnow\n" and not os.path.exists(wp)
        open(stublog, "w").write("now\n")
        # handled while the reader slept (b6-suspend.asleep): marked for b6-suspend, nothing else
        open(R("asleep"), "w").close()
        key()
        assert os.path.exists(R("pressed")) and f.text(stublog) == "now\n"
        os.remove(R("asleep")); os.remove(R("pressed"))
        f.w("class/power_supply/chg/online", "1\n")
        key()                                                   # USB: screen off + unplug watcher
        assert f.text(stublog) == "now\npre\nwatch\n", f.text(stublog)
        key()                                                   # USB, screen off: screen on
        assert f.text(stublog) == "now\npre\nwatch\npost\n", f.text(stublog)
        assert not os.path.exists(os.path.join(f.run, "b6-screen.off"))
        # USB, presses back to back while the screen still goes off: they do not queue up. Each flips the wish,
        # the running toggle works towards the last one: 2 presses = off, then on; 3 = off only; 4 = off, on
        open(stub, "w").write('#!/bin/sh\n[ "$1" = usb-host ] && exec %s usb-host\necho "$*" >> %s/stub.log\n'
                              '[ "$1" = pre ] && { sleep 0.6; : > %s/b6-screen.off; }\n'
                              '[ "$1" = post ] && { sleep 0.2; rm -f %s/b6-screen.off; }\nexit 0\n'
                              % (SUSPEND, t, f.run, f.run))
        import time
        for presses, want in ((2, "pre\npost\n"), (3, "pre\nwatch\n"), (4, "pre\npost\n")):
            open(stublog, "w").close()
            ps = []
            for k in range(presses):
                ps.append(subprocess.Popen(SH + [POWERKEY], env=env))
                time.sleep(0.12)
            assert all(p.wait(10) == 0 for p in ps)
            assert f.text(stublog) == want, (presses, f.text(stublog))
            assert not os.path.exists(os.path.join(f.run, "b6-screen.want"))
            if os.path.exists(os.path.join(f.run, "b6-screen.off")):
                os.remove(os.path.join(f.run, "b6-screen.off"))
        assert "press during a screen toggle" in f.text(f.log)
        # a step that does not change the screen's state ends the runner (no endless loop)
        open(stub, "w").write('#!/bin/sh\n[ "$1" = usb-host ] && exec %s usb-host\necho "$*" >> %s/stub.log\nexit 0\n'
                              % (SUSPEND, t))
        open(stublog, "w").close()
        assert key().returncode == 0 and f.text(stublog) == "pre\npre\npre\n", f.text(stublog)
        open(stublog, "w").write("now\npre\nwatch\npost\n")
        f.w("class/power_supply/chg/online", "0\n")
        holder = subprocess.Popen(["flock", os.path.join(f.run, "b6-suspend.lock"), "sleep", "3"])
        try:
            import time
            time.sleep(0.3)
            key()
            assert os.path.exists(os.path.join(f.run, "b6-suspend.cancel")), "no cancel while running"
            assert f.text(stublog) == "now\npre\nwatch\npost\n"
            # ... while it is waking up and the screen is not on yet: ignored (not a request to sleep)
            os.remove(R("cancel")); open(R("waking"), "w").close()
            key()
            assert not os.path.exists(R("again")) and not os.path.exists(R("cancel"))
            assert "press while waking up: ignored" in f.text(f.log), f.text(f.log)
            # ... the screen is on, the script still finishes: sleep again afterwards; a second press takes that back
            os.remove(R("waking")); open(R("woke"), "w").close()
            key()
            assert os.path.exists(R("again")) and not os.path.exists(R("cancel"))
            key()
            assert not os.path.exists(R("again")) and f.text(stublog) == "now\npre\nwatch\npost\n"
        finally:
            holder.kill()

    # 7. wall charger (DCP): USB power does not keep the device awake; SDP and unknown types do
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        f.w("class/power_supply/chg/usb_type", "Unknown SDP [DCP] CDP\n")
        assert f.suspend("usb-online").returncode == 0 and f.suspend("usb-host").returncode == 1
        th = f.wakes([KEY])
        assert f.suspend().returncode == 0
        th.join(5)
        assert f.mems == ["mem"], (f.mems, f.text(f.log))
        f.w("class/power_supply/chg/usb_type", "Unknown [SDP] DCP CDP\n")
        assert f.suspend("usb-host").returncode == 0

    # 8. battery history: "asleep" after the screen is off, "awake" before it is on again
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        bl = os.path.join(t, "battlog")
        open(bl, "w").write('#!/bin/sh\necho "battlog $*" >> %s\necho "$1 $(cat $B6_RUN/b6-suspend.sleeping 2>/dev/null)" >> %s/marks\n'
                            % (f.calls, t))
        os.chmod(bl, 0o755)
        th = f.wakes([KEY])
        assert subprocess.run(SH + [SUSPEND], env=f.env(B6_BATTLOG=bl), capture_output=True, timeout=30).returncode == 0
        th.join(5)
        calls = f.text(f.calls).split("\n")
        # the screen comes first on both edges: the battery log runs after it (2026-12-18)
        assert calls.index("-t off") < calls.index("battlog asleep") < calls.index("einkctl resume") < \
            calls.index("battlog awake"), calls
        # the marker for b6-battlog's own samples: b6-suspend's PID during the sleep, gone before "awake"
        marks = f.text(os.path.join(t, "marks")).split("\n")
        assert re.fullmatch(r"asleep \d+", marks[0]) and marks[1].strip() == "awake", marks

    # 9. auto (idle timeout): sleeps; not on USB to a computer; not if the screen is already off
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        th = f.wakes([KEY])
        assert f.suspend("auto").returncode == 0
        th.join(5)
        assert f.mems == ["mem"] and "auto sleep after idle" in f.text(f.log), f.text(f.log)
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, usb=True)
        assert f.suspend("auto").returncode == 0 and f.mems == [] and "staying awake" in f.text(f.log)
        assert "einkctl sleep" not in f.text(f.calls), "screen switched off on USB"
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        open(os.path.join(f.run, "b6-screen.off"), "w").close()
        assert f.suspend("auto").returncode == 0 and f.mems == [] and f.text(f.calls) == ""

    # 9b. SYSTEM_SLEEP=no (mainline root): auto and now never write "mem", screen untouched
    for cmd in ("auto", "now"):
        with tempfile.TemporaryDirectory() as t:
            f = Fake(t)
            with open(f.conf, "a") as c:
                c.write("SYSTEM_SLEEP=no\n")
            r = f.suspend(cmd)
            assert r.returncode == 0 and f.mems == [] and f.text(f.calls) == "", (r, f.mems, f.text(f.calls))
            assert "system sleep disabled" in f.text(f.log), f.text(f.log)
            assert not os.path.exists(os.path.join(f.run, "b6-screen.off"))
    src = open(os.path.join(SBIN, "..", "..", "..", "..", "build.sh")).read()
    assert "AUTO_SLEEP=0" not in src and "SYSTEM_SLEEP=no" not in src   # mainline sleeps (s2idle), auto sleep as V1

    # 9c. mainline root (no wakeup_reasons, no fb0): the wake reason comes from the interrupt counts;
    #     two RTC wakes sleep again, the power key ends the sleep; touch counting up does not match WAKE_ON
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t, mainline=True)
        for k, v in (("capacity", "80"), ("voltage_now", "4000000"), ("charge_counter", "-123456")):
            f.w("class/power_supply/battery/" + k, v + "\n")
        th = f.wakes([RTC, RTC, KEY])
        r = f.suspend()
        th.join(5)
        assert r.returncode == 0 and f.mems == ["mem"] * 3, (r, f.mems, f.text(f.log))
        log = f.text(f.log)
        assert log.count("woken by 15 ft5426 178 mt6397-rtc - sleeping again") == 2, log
        assert "awake after 3 suspend(s)" in log and "179 mtk-pmic-keys" in log, log
        assert r.stderr == "", r.stderr      # no fb0 writes on mainline
        assert "suspending, battery 80% 4000mV cc -123456uAh" in log, log   # coulomb counter in the log
        calls = f.text(f.calls).split("\n")
        assert calls[0] == "status" and sorted(calls[1:3]) == ["-t off", "einkctl sleep"], calls

    # 10. b6-battlog: lines "epoch capacity status state", nothing without a valid capacity, trimmed
    with tempfile.TemporaryDirectory() as t:
        f = Fake(t)
        bl = os.path.join(SBIN, "b6-battlog")
        logf = os.path.join(t, "lib", "battery.log")
        env = f.env(B6_BATTLOG_FILE=logf, B6_BATTLOG_MAX="8")
        f.w("class/power_supply/battery/capacity", "-1\n")
        assert subprocess.run(SH + [bl, "awake"], env=env).returncode == 0 and not os.path.exists(logf)
        f.w("class/power_supply/battery/capacity", "73\n")
        f.w("class/power_supply/battery/status", "Not charging\n")
        subprocess.run(SH + [bl, "asleep"], env=env, check=True)
        line = f.text(logf).split()
        assert len(line) == 4 and line[1:] == ["73", "Not_charging", "asleep"] and int(line[0]) > 1.7e9, line
        for _ in range(9):
            subprocess.run(SH + [bl], env=env, check=True)
        n = len(f.text(logf).splitlines())
        assert n <= 8 and f.text(logf).splitlines()[-1].endswith(" awake"), n
        assert subprocess.run(SH + [bl, "bogus"], env=env, capture_output=True).returncode == 2
        p = subprocess.Popen(SH + [bl, "loop"], env=dict(env, B6_BATTLOG_INTERVAL="0.2"))
        import time
        time.sleep(1.0)
        p.kill()
        assert len(f.text(logf).splitlines()) >= 3
        # the loop during a sleep (b6-suspend's marker): "asleep"; a marker of a dead process: "awake"
        dead = subprocess.Popen(["true"])
        dead.wait()
        for pid, want in ((os.getpid(), "asleep"), (dead.pid, "awake")):
            open(os.path.join(env["B6_RUN"], "b6-suspend.sleeping"), "w").write("%d\n" % pid)
            os.unlink(logf)
            p = subprocess.Popen(SH + [bl, "loop"], env=dict(env, B6_BATTLOG_INTERVAL="5"))
            time.sleep(0.5)
            p.kill()
            assert f.text(logf).split()[3] == want, (pid, want, f.text(logf))

    # 9. clock on the sleep screen (einkd's option clock=, read from its policy file)
    def clock_fake(t, mode, **kw):
        f = Fake(t, **kw)
        open(os.path.join(t, "policies"), "w").write("launcher\tmagazine\n!sleepscreen\tscreen=dim blur=2 wake=app clock=%s\n" % mode)
        f.now = os.path.join(t, "now")                              # "HHMM SS"
        open(f.now, "w").write("1234 30\n")
        f.date = os.path.join(t, "date")
        open(f.date, "w").write('#!/bin/sh\nread hm s < %s\ncase $1 in +%%H%%M) echo $hm ;; +%%S) echo $s ;; esac\n' % f.now)
        os.chmod(f.date, 0o755)
        os.makedirs(os.path.join(f.sys, "class/rtc/rtc0"))
        f.w("class/rtc/rtc0/wakealarm", "\n")
        f.cenv = lambda **e: f.env(B6_DATE=f.date, **e)
        return f

    def ecalls(f):
        return [c for c in f.text(f.calls).split("\n") if c.startswith("einkctl")]

    # always, on battery: drawn with the sleep screen; an RTC alarm at the next full minute; the wake at that
    # minute updates the clock and sleeps again without a journal line; another timed wake is logged as before
    with tempfile.TemporaryDirectory() as t:
        f = clock_fake(t, "always")
        alarms = []
        syncs = []
        f.w("power/sync_on_suspend", "1\n")

        def on_mem(i):
            alarms.append(f.text(os.path.join(f.sys, "class/rtc/rtc0/wakealarm")).strip())
            syncs.append(f.text(os.path.join(f.sys, "power/sync_on_suspend")).strip())
            if i == 0:
                open(f.now, "w").write("1235 01\n")
        th = f.wakes([RTC, RTC, KEY], on_mem)
        r = subprocess.run(SH + [SUSPEND], env=f.cenv(), capture_output=True, text=True, timeout=30)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"] * 3, (r, f.mems, log)
        assert ecalls(f) == ["einkctl sleep clock", "einkctl sleep-clock", "einkctl resume"], ecalls(f)
        assert alarms == ["+30", "+59", "+59"], alarms
        # the kernel's sync only before the first sleep of the run (and every CLOCK_SYNC-th); on again afterwards
        assert syncs == ["1", "0", "0"], syncs
        assert f.text(os.path.join(f.sys, "power/sync_on_suspend")).strip() == "1"
        assert "CLOCK_SYNC=30" in open(SUSPEND).read()
        assert log.count("sleeping again") == 1 and "awake after 3 suspend(s)" in log, log
        assert f.text(os.path.join(f.sys, "class/rtc/rtc0/wakealarm")).strip() == "0"   # no alarm left behind
        assert not os.path.exists(os.path.join(f.run, "b6-suspend.clock"))

    # a CONNSYS power-on fault (debugfs b6consys/fault) is saved once per boot, with the journal line
    with tempfile.TemporaryDirectory() as t:
        f = clock_fake(t, "always")
        flog = os.path.join(t, "consys-fault.log")
        os.makedirs(os.path.join(f.sys, "kernel/debug/b6consys"), exist_ok=True)
        f.w("kernel/debug/b6consys/fault", "none\n")

        def on_mem(i):
            if i == 0:
                f.w("kernel/debug/b6consys/fault", "faults 1 first 1798200000 standing failed power-ons in a row 2\non:  x\n")
        th = f.wakes([RTC, RTC, KEY], on_mem)
        r = subprocess.run(SH + [SUSPEND], env=f.cenv(CONSYS_FAULT_LOG=flog), capture_output=True, text=True,
                           timeout=30)
        th.join(5)
        log = f.text(f.log)
        assert r.returncode == 0 and f.mems == ["mem"] * 3, (r, f.mems, log)
        assert log.count("CONNSYS power-on fault: faults 1") == 1, log
        saved = f.text(flog)
        assert saved.count("== ") == 1 and "standing failed power-ons in a row 2\non:  x" in saved, saved
        assert os.path.exists(os.path.join(f.run, "b6-consys-fault"))
    # less than 3 s to the minute: waited for awake, the clock updated, then the alarm for the minute after
    with tempfile.TemporaryDirectory() as t:
        f = clock_fake(t, "always")
        open(f.now, "w").write("1234 58\n")
        open(f.date, "w").write('#!/bin/sh\nread hm s < %s\ncase $1 in +%%H%%M) echo $hm ;; +%%S) echo $s; echo "1235 00" > %s ;; esac\n'
                                % (f.now, f.now))
        alarms = []
        th = f.wakes([KEY], lambda i: alarms.append(f.text(os.path.join(f.sys, "class/rtc/rtc0/wakealarm")).strip()))
        r = subprocess.run(SH + [SUSPEND], env=f.cenv(B6_SLEEP="0.1"), capture_output=True, text=True, timeout=30)
        th.join(5)
        assert ecalls(f) == ["einkctl sleep clock", "einkctl sleep-clock", "einkctl resume"], ecalls(f)
        assert alarms == ["+60"], alarms
    # charging, on battery: no clock, no alarm, calls as without the setting; off and no policy file: the same
    for mode in ("charging", "off", None):
        with tempfile.TemporaryDirectory() as t:
            f = clock_fake(t, mode or "off")
            if mode is None:
                os.remove(os.path.join(t, "policies"))
            th = f.wakes([RTC, KEY])
            r = subprocess.run(SH + [SUSPEND], env=f.cenv(), capture_output=True, text=True, timeout=30)
            th.join(5)
            assert r.returncode == 0 and ecalls(f) == ["einkctl sleep", "einkctl resume"], (mode, ecalls(f))
            assert f.text(os.path.join(f.sys, "class/rtc/rtc0/wakealarm")).strip() == "", mode
            assert f.text(f.log).count("sleeping again") == 1
    # charging, screen off on a computer's USB port (watch): drawn at screen-off, updated by the loop each
    # minute, taken off when USB power goes; then the reader sleeps without it
    with tempfile.TemporaryDirectory() as t:
        f = clock_fake(t, "charging", usb=True)
        assert subprocess.run(SH + [SUSPEND, "pre"], env=f.cenv(), capture_output=True).returncode == 0
        assert ecalls(f) == ["einkctl sleep clock"], ecalls(f)
        th = f.wakes([KEY])
        threading.Timer(0.5, lambda: open(f.now, "w").write("1235 02\n")).start()
        threading.Timer(1.2, f.w, ("class/power_supply/chg/online", "0\n")).start()
        r = subprocess.run(SH + [SUSPEND, "watch"], env=f.cenv(WATCH_INTERVAL="0.2"), capture_output=True, text=True, timeout=30)
        th.join(5)
        assert r.returncode == 0 and f.mems == ["mem"], (r, f.mems, f.text(f.log))
        assert ecalls(f) == ["einkctl sleep clock", "einkctl sleep-clock", "einkctl sleep-clock off", "einkctl resume"], ecalls(f)
        assert f.text(os.path.join(f.sys, "class/rtc/rtc0/wakealarm")).strip() == ""

    print("b6-suspend self-test OK")


if __name__ == "__main__":
    main()
