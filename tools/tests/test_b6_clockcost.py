#!/usr/bin/env python3
"""Self-test for tools/b6_clockcost.sh: syntax, its two pieces of arithmetic run for real (clock stand-in, report),
and that everything it changes on the reader is put back on every exit."""
import os
import re
import subprocess
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P = os.path.join(ROOT, "tools", "b6_clockcost.sh")


def main():
    s = open(P).read()
    subprocess.run(["sh", "-n", P], check=True)

    # report: 10 wakes in 100 s, 425 uAh, floor 6.03 mA -> (425 - 167.5) / 10 per wake
    rep = s[s.index("report() {"):s.index("\nfor ph in")]
    with tempfile.TemporaryDirectory() as t:
        open(os.path.join(t, "floor"), "w").write("6.03\n")
        out = subprocess.run(["sh", "-c", "R=%s\n%s\nreport draw 10 100.0 5000 200.0 4575" % (t, rep)],
                             capture_output=True, text=True, check=True).stdout
        assert re.search(r"draw +10 wakes +100\.0 s +425 uAh +15\.30 mA +per wake +25\.8 uAh", out), out

        # the date stand-in: seconds count to 60 at the end of a "minute", a new minute is told to einkd once
        d = s[s.index("cat > $R/date <<D\n") + len("cat > $R/date <<D\n"):s.index("\nD\n")]
        run = os.path.join(t, "run")
        os.mkdir(run)
        up, cc = os.path.join(t, "uptime"), os.path.join(t, "cc")
        open(cc, "w").write("1000\n")
        d = d.replace("\\$", "$").replace("$((60 - $P", "$((60 - 10").replace("up / $P", "up / 10").replace("up % $P", "up % 10") \
            .replace("$R/", run + "/").replace("$CC", cc).replace("-gt $N", "-gt 2").replace("/proc/uptime", up) \
            .replace("/run/b6-suspend.cancel", run + "/cancel").replace("/usr/local/bin/b6-clocksleep", run + "/none")
        f = os.path.join(t, "date")
        open(f, "w").write(d)
        open(os.path.join(run, "last"), "w").write("0 0\n")

        def date(sec, fmt):
            open(up, "w").write("%.2f 1.0\n" % sec)
            return subprocess.run(["sh", f, fmt], capture_output=True, text=True, check=True).stdout.strip()
        assert date(123.4, "+%S") == "53" and date(129.9, "+%S") == "59"
        assert date(123, "+%H%M") == "12" and date(125, "+%H%M") == "12" and open(run + "/now").read() == "720\n"
        assert date(131, "+%H%M") == "13" and not os.path.exists(run + "/cancel")
        assert date(141, "+%H%M") == "14" and os.path.exists(run + "/cancel")      # after N minutes: the end
        assert len(open(run + "/ticks").readlines()) == 3

    # put back on every exit: einkd's drop-in, sync setting, alarm, light, WiFi, screen
    fin = s[s.index("finish() {"):s.index("trap finish EXIT")]
    for x in ("rm -f $DROP/clockcost.conf", "echo 1 > /sys/power/sync_on_suspend", "echo 0 > $ALARM", "einkctl resume",
              "systemctl restart einkd", "b6light -t set", "systemctl start b6-wifi.service"):
        assert x in fin, x
    assert s.index("trap finish EXIT") < s.index("systemctl stop b6-wifi.service")
    assert "/run/" in re.search(r"^DROP=(\S+)", s, re.M).group(1)              # gone after a restart in any case
    # no panel, PMIC or driver switches from here
    assert not re.search(r"i2c(set|get|transfer)|/sys/module|debug/b6|/dev/mem", s)
    print("b6_clockcost self-test OK")


if __name__ == "__main__":
    main()
