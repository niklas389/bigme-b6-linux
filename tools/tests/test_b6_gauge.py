#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-gauge (the fuel gauge's state of charge across boots) and its
systemd units: save writes the driver's "soc" atomically, restore writes it back and logs whether the driver took
it (a fake attribute that refuses, as the driver does when the voltage contradicts), junk in the state file or a
missing driver is harmless; b6-suspend saves before a sleep. The driver's side: test_mt6357_fg.py."""
import os
import subprocess
import tempfile

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
TOOL = os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-gauge")
UNITS = os.path.join(REPO, "debian", "overlay", "etc", "systemd", "system")


def main():
    subprocess.run(["sh", "-n", TOOL], check=True)
    assert os.access(TOOL, os.X_OK)
    with tempfile.TemporaryDirectory() as t:
        dev, f, log = os.path.join(t, "dev"), os.path.join(t, "state", "gauge"), os.path.join(t, "log")
        os.mkdir(dev)
        env = dict(os.environ, B6_GAUGE_DEV=dev, B6_GAUGE_FILE=f, B6_LOG=log)
        run = lambda *a: subprocess.run(["sh", TOOL, *a], env=env, capture_output=True, text=True, timeout=10)
        text = lambda p: open(p).read()
        open(os.path.join(dev, "soc"), "w").write("8734\n")
        open(os.path.join(dev, "full_soc"), "w").write("8800\n")
        # save: value + time, directory created, no temporary file left
        assert run("save").returncode == 0
        soc, when = text(f).split()
        assert soc == "8734" and int(when) > 1700000000 and os.listdir(os.path.dirname(f)) == ["gauge"]
        assert "8734" in run("status").stdout and "full_soc 8800" in run("status").stdout
        # restore: the stored value is written to the driver
        open(os.path.join(dev, "soc"), "w").write("9000\n")          # "from the voltage" after the boot
        assert run("restore").returncode == 0
        assert text(os.path.join(dev, "soc")).strip() == "8734" and "restored 87.34 %" in text(log), text(log)
        # the driver refuses (voltage contradicts): logged, nothing breaks
        os.remove(os.path.join(dev, "soc"))
        os.mkdir(os.path.join(dev, "soc"))                           # a write fails
        assert run("restore").returncode == 0 and "stored 87.34 % not used" in text(log), text(log)
        os.rmdir(os.path.join(dev, "soc"))
        open(os.path.join(dev, "soc"), "w").write("5000\n")
        # junk in the state file: ignored; values out of range too
        for junk in ("", "abc 1\n", "-5 1\n", "10001 1\n", "87.3 1\n"):
            open(f, "w").write(junk)
            assert run("restore").returncode == 0 and text(os.path.join(dev, "soc")).strip() == "5000", junk
        assert "unreadable" in text(log)
        # no state file: the gauge keeps its own start; an unreadable soc is not saved
        os.remove(f)
        assert run("restore").returncode == 0 and "starts from the voltage" in text(log)
        open(os.path.join(dev, "soc"), "w").write("\n")
        assert run("save").returncode == 0 and not os.path.exists(f)
        # no driver (stock kernel, rescue without the attribute): nothing happens
        env["B6_GAUGE_DEV"] = os.path.join(t, "none")
        assert run("save").returncode == 0 and run("restore").returncode == 0 and not os.path.exists(f)
        assert run("bogus").returncode == 2
    # units: restore at boot / save at shutdown in one unit, a timer for the periodic save, both enabled
    svc = open(os.path.join(UNITS, "b6-gauge.service")).read()
    assert "ExecStart=/usr/local/sbin/b6-gauge restore" in svc and "ExecStop=/usr/local/sbin/b6-gauge save" in svc
    assert "RemainAfterExit=yes" in svc and "Type=oneshot" in svc
    assert "ExecStart=/usr/local/sbin/b6-gauge save" in open(os.path.join(UNITS, "b6-gauge-save.service")).read()
    tm = open(os.path.join(UNITS, "b6-gauge.timer")).read()
    assert "OnUnitActiveSec=10min" in tm and "Unit=b6-gauge-save.service" in tm
    build = open(os.path.join(REPO, "debian", "build.sh")).read()
    assert "b6-gauge.service b6-gauge.timer" in build
    # b6-suspend saves before the kernel sleeps (a sleep that ends with an empty battery)
    sus = open(os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-suspend")).read()
    assert sus.index("battlog asleep") < sus.index('"$GAUGE" save') < sus.index("\t\tsleep_loop\n")
    print("b6-gauge self-test OK")


if __name__ == "__main__":
    main()
