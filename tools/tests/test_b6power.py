#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-power (stubs): each action shows its screen (shutdown: the
custom off image, else the default image, else text), holds the
panel (einkctl sleep) and then runs its command; slot-a sets slot A active first and does nothing if
that fails; a failing final command resumes the panel, stops the screen and (slot-a) sets slot B
again; unknown actions are refused."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(ROOT, "rootfs", "overlay", "usr", "local", "sbin", "b6-power")


def main():
    with tempfile.TemporaryDirectory() as t:
        calls = os.path.join(t, "calls")

        def stub(name, body=""):
            p = os.path.join(t, name)
            with open(p, "w") as f:
                f.write('#!/bin/sh\necho "%s $*" >> %s\n%s\n' % (name, calls, body))
            os.chmod(p, 0o755)
            return p

        env = dict(os.environ, B6_SCREEN=stub("screen", "sleep 30"), B6_EINKCTL=stub("einkctl"),
                   B6_SLOT=stub("b6slot", '[ -e %s/slot-fail ] && exit 1; exit 0' % t),
                   B6_POWEROFF=stub("poweroff", '[ -e %s/cmd-fail ] && exit 1; exit 0' % t),
                   B6_REBOOT=stub("reboot", '[ -e %s/cmd-fail ] && exit 1; exit 0' % t),
                   B6_FASTBOOT=stub("fastboot", "exit 0"), B6_SETTLE="0.3", B6_LOG=os.path.join(t, "log"),
                   B6_OFF_IMAGE=os.path.join(t, "custom.png"), B6_OFF_DEFAULT=os.path.join(t, "default.png"),
                   B6_RUN=t)

        def run(*a):
            if os.path.exists(calls):
                os.unlink(calls)
            r = subprocess.run(["sh", SCRIPT, *a], env=env, capture_output=True, text=True, timeout=20)
            subprocess.run(["pkill", "-f", os.path.join(t, "screen")], capture_output=True)
            return r.returncode, open(calls).read().splitlines() if os.path.exists(calls) else []

        rc, c = run("shutdown")
        assert rc == 0 and c == ["screen -i eb0d Switched off Hold the power key to start", "einkctl sleep",
                                 "poweroff "], c
        # off screen: the custom image, else the default, else the text (empty files do not count)
        for name in ("default.png", "custom.png"):
            open(os.path.join(t, name), "w").write("png")
            rc, c = run("shutdown")
            assert rc == 0 and c[0] == "screen -i eb0d -I %s/%s Switched off Hold the power key to start" % (
                t, name), c
        open(os.path.join(t, "custom.png"), "w").close()
        rc, c = run("shutdown")
        assert c[0].startswith("screen -i eb0d -I %s/default.png " % t), c
        for name in ("default.png", "custom.png"):
            os.unlink(os.path.join(t, name))
        rc, c = run("empty")                         # battery empty (b6-system): message, then poweroff
        assert rc == 0 and c[0] == "screen -i ea34 Battery empty Connect the charger, then hold the power key to start" \
            and c[1:] == ["einkctl sleep", "poweroff "], c
        cancel = os.path.join(t, "b6-suspend.cancel")   # a running sleep loop ends instead of sleeping again
        assert os.path.exists(cancel)
        os.unlink(cancel)
        assert run("bogus")[0] == 2 and not os.path.exists(cancel)
        rc, c = run("reboot")
        assert rc == 0 and c[0].startswith("screen -i eb13 Restarting") and c[1:] == ["einkctl sleep", "reboot "], c
        rc, c = run("fastboot")
        assert rc == 0 and c[0].startswith("screen -i eb40 Fastboot") and c[1:] == ["einkctl sleep", "fastboot "], c
        rc, c = run("slot-a")
        assert rc == 0 and c[0] == "b6slot set-active _a" and c[1].startswith("screen -i eb31 Starting slot A") \
            and c[2:] == ["einkctl sleep", "reboot "], c
        open(os.path.join(t, "slot-fail"), "w").close()
        rc, c = run("slot-a")                         # slot not switched: nothing else happens
        assert rc == 1 and c == ["b6slot set-active _a"], c
        os.unlink(os.path.join(t, "slot-fail"))
        open(os.path.join(t, "cmd-fail"), "w").close()
        rc, c = run("slot-a")                         # reboot fails: slot B again, panel resumed
        assert rc == 1 and c[-3:] == ["reboot ", "b6slot set-active _b", "einkctl resume"], c
        rc, c = run("shutdown")
        assert rc == 1 and c[-2:] == ["poweroff ", "einkctl resume"], c
        for bad in ("bogus", "android"):              # android: renamed to slot-a 2026-12-08
            rc, c = run(bad)
            assert rc == 2 and c == [], (bad, c)
    print("b6-power self-test OK")


if __name__ == "__main__":
    sys.exit(main())
