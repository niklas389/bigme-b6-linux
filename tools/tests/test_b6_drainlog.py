#!/usr/bin/env python3
"""Self-test for tools/b6_drainlog.sh with a fake power-supply directory: one line per sample, cutoff only after
3 low samples while discharging (stop + power-off commands run, in that order), no cutoff while charging."""
import os
import subprocess
import tempfile

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(REPO, "tools", "b6_drainlog.sh")


def run(t, status, volt, count):
    ps = os.path.join(t, "ps")
    os.makedirs(ps, exist_ok=True)
    for k, v in (("status", status), ("capacity", "3"), ("voltage_now", volt), ("current_now", "-150000"),
                 ("charge_now", "60000"), ("temp", "251")):
        open(os.path.join(ps, k), "w").write(v + "\n")
    log, marks = os.path.join(t, "log"), os.path.join(t, "marks")
    env = dict(os.environ, B6_PS=ps, B6_LOG=log, B6_INTERVAL="0", B6_COUNT=str(count),
               B6_STOP="echo stop >> %s" % marks, B6_POWEROFF="echo off >> %s" % marks)
    subprocess.run(["sh", SCRIPT], env=env, check=True, timeout=30)
    m = open(marks).read().split() if os.path.exists(marks) else []
    return open(log).read().splitlines(), m


def main():
    with tempfile.TemporaryDirectory() as t:
        lines, marks = run(t, "Discharging", "3600000", 4)
        assert len(lines) == 5 and lines[0].startswith("# start") and not marks, (lines, marks)
        f = lines[1].split()
        assert f[2:] == ["Discharging", "3", "3600000", "-150000", "60000", "251"], f
    with tempfile.TemporaryDirectory() as t:
        lines, marks = run(t, "Discharging", "3390000", 10)
        assert marks == ["stop", "off"], marks
        assert sum(1 for x in lines if not x.startswith("#")) == 3 and lines[-1].startswith("# cutoff"), lines
    with tempfile.TemporaryDirectory() as t:
        lines, marks = run(t, "Charging", "3390000", 5)
        assert not marks and len(lines) == 6
    print("b6_drainlog self-test OK")


if __name__ == "__main__":
    main()
