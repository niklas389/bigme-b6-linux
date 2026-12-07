#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-clock (stubs for ntpd, hwclock, date): sync writes the
RTC and records "network", a failed sync records nothing; set EPOCH sets the clock (date -s @EPOCH) and
the RTC, rejects bad input; host records "host"; last prints the record; NTP_SERVER from the config;
loop syncs only while wlan0 is up."""
import os
import subprocess
import sys
import tempfile
import time

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(ROOT, "rootfs", "overlay", "usr", "local", "sbin", "b6-clock")


def stub(path, body):
    with open(path, "w") as f:
        f.write("#!/bin/sh\n" + body + "\n")
    os.chmod(path, 0o755)


def main():
    with tempfile.TemporaryDirectory() as t:
        calls = os.path.join(t, "calls")
        stub(os.path.join(t, "ntpd"), 'echo "ntpd $*" >> %s; [ ! -e %s/ntp-fail ]' % (calls, t))
        stub(os.path.join(t, "hwclock"), 'echo "hwclock $*" >> %s' % calls)
        stub(os.path.join(t, "date"), 'case "$1" in -s) echo "date $*" >> %s;; +%%s) echo 1796660000;; *) echo NOW;; esac' % calls)
        conf, last = os.path.join(t, "b6-time.conf"), os.path.join(t, "lib", "clock.last")
        with open(conf, "w") as f:
            f.write("CLOCK_FORMAT=24\nNTP_SERVER=ntp.example\nINTERVAL=1\nRETRY=1\n")
        env = dict(os.environ, B6_TIME_CONF=conf, B6_CLOCK_LAST=last, B6_NTPD=os.path.join(t, "ntpd"),
                   B6_HWCLOCK=os.path.join(t, "hwclock"), B6_DATE=os.path.join(t, "date"), B6_SYS=t,
                   B6_LOG=os.path.join(t, "log"))

        def run(*a):
            return subprocess.run(["sh", SCRIPT, *a], env=env, capture_output=True, text=True, timeout=20)

        def take():
            s = open(calls).read() if os.path.exists(calls) else ""
            if os.path.exists(calls):
                os.unlink(calls)
            return s

        assert run("last").stdout == "" and run("last").returncode == 0
        # 1. sync: ntpd once against the configured server, RTC written, recorded
        r = run("sync")
        assert r.returncode == 0, r.stderr
        assert take() == "ntpd -n -q -p ntp.example\nhwclock -w -u\n"
        assert run("last").stdout == "1796660000 network\n"
        # 2. failed sync: no RTC write, record kept, exit 1
        open(os.path.join(t, "ntp-fail"), "w").close()
        assert run("sync").returncode == 1
        assert take() == "ntpd -n -q -p ntp.example\n"
        assert run("last").stdout == "1796660000 network\n"
        assert "failed" in open(env["B6_LOG"]).read()
        os.unlink(os.path.join(t, "ntp-fail"))
        # 3. set by hand
        r = run("set", "1800000000")
        assert r.returncode == 0, r.stderr
        assert take() == "date -s @1800000000\nhwclock -w -u\n"
        assert run("last").stdout == "1796660000 manual\n"
        for bad in ([], ["12ab"], ["-5"], [""]):
            assert run("set", *bad).returncode == 2, bad
        assert take() == ""
        # 4. host
        assert run("host").returncode == 0
        assert take() == "hwclock -w -u\n" and run("last").stdout.endswith(" host\n")
        assert run("bogus").returncode == 2
        # 5. loop: nothing while wlan0 is down, syncs once it is up
        os.makedirs(os.path.join(t, "sys", "class", "net", "wlan0"))
        state = os.path.join(t, "sys", "class", "net", "wlan0", "operstate")
        open(state, "w").write("down\n")
        p = subprocess.Popen(["sh", SCRIPT, "loop"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(2.5)
            assert take() == ""
            open(state, "w").write("up\n")
            time.sleep(2.5)
            assert take().count("ntpd -n -q -p ntp.example") >= 1
        finally:
            p.kill()
            p.wait()
    print("b6-clock self-test OK")


if __name__ == "__main__":
    sys.exit(main())
