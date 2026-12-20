#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-pm against fake b6pm debugfs and cpuidle sysfs trees:
up writes spmfw 1 / start / ready in that order and enables cpu-sleep on every CPU; IDLE=no leaves it off;
a missing b6pm dir or a failing setup step leaves the idle state off (exit 1); a second "up" (dvfsrc already
started) still succeeds; idle off/on; WFI (state0) is never touched; cpufreq: "up" writes "start 8" (or
CPUFREQ_TOP) to b6cpufreq/start, also after a failed idle setup, not with CPUFREQ=no, not when already started;
a missing b6cpufreq dir fails "up"; system sleep: "up" writes deep to mem_sleep after the SPM start (SLEEP=s2idle:
s2idle), not when the SPM setup fails."""
import os
import stat
import subprocess
import tempfile

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "overlay", "usr", "local",
                      "sbin", "b6-pm")


def tree(t, cpus=8):
    pm = os.path.join(t, "b6pm")
    os.makedirs(pm)
    for f in ("spm", "mcdi"):
        open(os.path.join(pm, f), "w").close()
    open(os.path.join(pm, "dvfsrc"), "w").close()
    cpu = os.path.join(t, "cpu")
    for c in range(cpus):
        for i, name in enumerate(("WFI", "cpu-sleep", "cluster-sleep")):
            d = os.path.join(cpu, "cpu%d" % c, "cpuidle", "state%d" % i)
            os.makedirs(d)
            for f, v in (("name", name), ("disable", "1" if i else "0"), ("usage", "0"), ("time", "0")):
                open(os.path.join(d, f), "w").write(v + "\n")
    os.makedirs(os.path.join(cpu, "cpufreq"))   # not a cpuN directory
    for pol, freqs in (("policy0", "2200000 2130000 2068000 2015000 1962000 1909000 1856000 1803000 1750000 "
                                   "1617000 1484000 1351000 1218000 1085000 979000 900000"),
                       ("policy4", "1600000 1515000 1439000 1374000 1309000 1244000 1179000 1114000 1050000 "
                                   "948000 846000 745000 643000 542000 501000 400000")):
        d = os.path.join(cpu, "cpufreq", pol)
        os.makedirs(d)
        open(os.path.join(d, "scaling_available_frequencies"), "w").write(freqs + " \n")
        open(os.path.join(d, "cpuinfo_max_freq"), "w").write(freqs.split()[0] + "\n")
        open(os.path.join(d, "scaling_max_freq"), "w").write(freqs.split()[0] + "\n")
    os.makedirs(os.path.join(t, "power"))
    open(os.path.join(t, "power", "mem_sleep"), "w").write("[s2idle] deep\n")
    cf = os.path.join(t, "b6cpufreq")
    os.makedirs(cf)
    open(os.path.join(cf, "start"), "w").close()
    open(os.path.join(cf, "state"), "w").write("started 0 registered 0 top 0\n")
    return pm, cpu


def cfstart(t):
    return open(os.path.join(t, "b6cpufreq", "start")).read()


def memsleep(t):
    return open(os.path.join(t, "power", "mem_sleep")).read()


def maxf(cpu):
    return [open(os.path.join(cpu, "cpufreq", p, "scaling_max_freq")).read().strip() for p in ("policy0", "policy4")]


def disabled(cpu, state=1):
    return [open(os.path.join(cpu, c, "cpuidle", "state%d" % state, "disable")).read().strip()
            for c in sorted(d for d in os.listdir(cpu) if d.startswith("cpu") and d[3:].isdigit())]


def run(t, pm, cpu, *args, conf=None):
    env = dict(os.environ, B6_PMDIR=pm, B6_CPUDIR=cpu, B6_PM_CONF=conf or os.path.join(t, "none.conf"),
               B6_CFDIR=os.path.join(t, "b6cpufreq"), B6_SYSPOWER=os.path.join(t, "power"),
               B6_EEMDIR=os.path.join(t, "b6eem"))
    return subprocess.run(["sh", SCRIPT, *args], env=env, capture_output=True, text=True)


def main():
    n = 0
    with tempfile.TemporaryDirectory() as t:
        pm, cpu = tree(t)
        r = run(t, pm, cpu, "up")
        assert r.returncode == 0, r
        assert open(os.path.join(pm, "spm")).read() == "spmfw 1\n"
        assert open(os.path.join(pm, "dvfsrc")).read() == "start\n"
        assert open(os.path.join(pm, "mcdi")).read() == "ready\n"
        assert disabled(cpu) == ["0"] * 8 and disabled(cpu, 0) == ["0"] * 8
        assert "core-off idle on on 8 CPUs" in r.stdout, r.stdout
        assert disabled(cpu, 2) == ["0"] * 8   # cluster off by default (CLUSTER=no keeps it off)
        assert cfstart(t) == "start 0\n" and "cpufreq started (top OPP 0)" in r.stdout, r.stdout
        assert memsleep(t) == "deep\n" and "system sleep: deep" in r.stdout, r.stdout
        assert r.stdout.index("SPM firmware started") < r.stdout.index("system sleep: deep") < r.stdout.index("idle on")
        n += 1
        r = run(t, pm, cpu, "cluster", "on")
        assert r.returncode == 0 and disabled(cpu, 2) == ["0"] * 8, r
        r = run(t, pm, cpu, "idle", "off")   # idle off also turns cluster off off
        assert r.returncode == 0 and disabled(cpu, 2) == ["1"] * 8 and disabled(cpu) == ["1"] * 8, r
        run(t, pm, cpu, "idle", "on")
        n += 1
        r = run(t, pm, cpu, "idle", "off")
        assert r.returncode == 0 and disabled(cpu) == ["1"] * 8 and disabled(cpu, 0) == ["0"] * 8
        n += 1
        assert run(t, pm, cpu, "idle", "maybe").returncode == 2 and run(t, pm, cpu, "bogus").returncode == 2
        n += 1
    with tempfile.TemporaryDirectory() as t:   # IDLE=no
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("IDLE=no\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert r.returncode == 0 and disabled(cpu) == ["1"] * 8 and "IDLE=no" in r.stdout, r
        assert memsleep(t) == "deep\n"   # independent of the idle states
        n += 1
    with tempfile.TemporaryDirectory() as t:   # SLEEP=s2idle, SLEEP unknown
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("SLEEP=s2idle\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert r.returncode == 0 and memsleep(t) == "s2idle\n", r
        open(os.path.join(t, "power", "mem_sleep"), "w").write("[s2idle] deep\n")
        open(conf, "w").write("SLEEP=mem\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert memsleep(t) == "[s2idle] deep\n" and "SLEEP=mem unknown" in r.stdout, r
        n += 1
    with tempfile.TemporaryDirectory() as t:   # CLUSTER=no
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("IDLE=yes\nCLUSTER=no\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert r.returncode == 0 and disabled(cpu) == ["0"] * 8 and disabled(cpu, 2) == ["1"] * 8, r
        n += 1
    with tempfile.TemporaryDirectory() as t:   # no b6pm
        pm, cpu = tree(t)
        r = run(t, os.path.join(t, "missing"), cpu, "up")
        assert r.returncode == 1 and disabled(cpu) == ["1"] * 8 and disabled(cpu, 2) == ["1"] * 8, r
        assert memsleep(t) == "[s2idle] deep\n", r   # no SPM firmware: deep would be refused
        assert cfstart(t) == "start 0\n", r   # cpufreq does not depend on the SPM setup
        n += 1
    with tempfile.TemporaryDirectory() as t:   # CPUFREQ=no, CPUFREQ_TOP
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("CPUFREQ=no\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert r.returncode == 0 and cfstart(t) == "" and "CPUFREQ=no" in r.stdout, r
        open(conf, "w").write("CPUFREQ_TOP=10\n")
        r = run(t, pm, cpu, "up", conf=conf)
        assert r.returncode == 0 and cfstart(t) == "start 10\n", r
        n += 1
    with tempfile.TemporaryDirectory() as t:   # already started: not written again; manual "cpufreq on"
        pm, cpu = tree(t)
        open(os.path.join(t, "b6cpufreq", "state"), "w").write("started 1 registered 1 top 8\n")
        r = run(t, pm, cpu, "cpufreq", "on")
        assert r.returncode == 0 and cfstart(t) == "" and "already started" in r.stdout, r
        assert run(t, pm, cpu, "cpufreq", "off").returncode == 2
        n += 1
    with tempfile.TemporaryDirectory() as t:   # no b6cpufreq: up fails, idle still set up
        pm, cpu = tree(t)
        import shutil
        shutil.rmtree(os.path.join(t, "b6cpufreq"))
        r = run(t, pm, cpu, "up")
        assert r.returncode == 1 and disabled(cpu) == ["0"] * 8 and "kernel without b6-cpufreq" in r.stdout, r
        n += 1
    if os.geteuid() != 0:   # read-only files fail the write (root ignores the mode)
        for f in ("spm", "mcdi"):
            with tempfile.TemporaryDirectory() as t:
                pm, cpu = tree(t)
                os.chmod(os.path.join(pm, f), stat.S_IRUSR)
                r = run(t, pm, cpu, "up")
                assert r.returncode == 1 and disabled(cpu) == ["1"] * 8, (f, r)
                n += 1
        with tempfile.TemporaryDirectory() as t:   # dvfsrc refused and not started before: fail
            pm, cpu = tree(t)
            open(os.path.join(pm, "dvfsrc"), "w").write("opp_type 0/0\nfw_type 0/1\nstarted 1\nfw_type 0/1 init 1\n")
            os.chmod(os.path.join(pm, "dvfsrc"), stat.S_IRUSR)
            r = run(t, pm, cpu, "up")
            assert r.returncode == 1 and disabled(cpu) == ["1"] * 8 and "dvfsrc start failed" in r.stdout, r
            n += 1
        with tempfile.TemporaryDirectory() as t:   # second "up": dvfsrc already started successfully
            pm, cpu = tree(t)
            open(os.path.join(pm, "dvfsrc"), "w").write(
                "opp_type 0/0\nfw_type 0/1\nstarted 1\nfw_type 0/1 init 0 opp_type 0/0 kick 0\n000 0000017b\n")
            os.chmod(os.path.join(pm, "dvfsrc"), stat.S_IRUSR)
            r = run(t, pm, cpu, "up")
            assert r.returncode == 0 and disabled(cpu) == ["0"] * 8, r
            n += 1
    with tempfile.TemporaryDirectory() as t:   # per-chip voltages + margin before the start (synthetic values)
        pm, cpu = tree(t)
        volt = os.path.join(t, "b6cpufreq", "volt")
        open(volt, "w").close()
        vf = os.path.join(t, "volt.txt")
        open(vf, "w").write("# comment\nL " + " ".join(str(60 - i) for i in range(16)) + "\nCCI 1 2\n"
                            "LL " + " ".join(str(50 - i) for i in range(16)) + "\n")
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("CPUFREQ_VOLT=%s\nCPUFREQ_VOLT_MARGIN=3\n" % vf)
        r = run(t, pm, cpu, "cpufreq", "on", conf=conf)
        assert r.returncode == 0 and cfstart(t) == "start 0\n", r
        assert open(volt).read() == "LL " + " ".join(str(53 - i) for i in range(16)) + "\n", open(volt).read()
        assert "cpufreq volt L: per-chip + 3 steps" in r.stdout and "cpufreq volt LL: per-chip" in r.stdout, r
        assert "CCI" not in r.stdout, r
        n += 1
        open(os.path.join(t, "b6cpufreq", "start"), "w").close()
        open(conf, "w").write("CPUFREQ_VOLT=%s\n" % os.path.join(t, "missing"))
        r = run(t, pm, cpu, "cpufreq", "on", conf=conf)
        assert r.returncode == 0 and cfstart(t) == "start 0\n" and "signoff voltages" in r.stdout, r
        n += 1
        if os.geteuid() != 0:   # refused by the kernel (here: unwritable) -> still started, signoff
            open(os.path.join(t, "b6cpufreq", "start"), "w").close()
            os.chmod(volt, stat.S_IRUSR)
            open(conf, "w").write("CPUFREQ_VOLT=%s\n" % vf)
            r = run(t, pm, cpu, "cpufreq", "on", conf=conf)
            assert r.returncode == 0 and cfstart(t) == "start 0\n" and "LL refused: signoff" in r.stdout, r
            n += 1
    with tempfile.TemporaryDirectory() as t:   # voltage tracking: started before the DVFS start, modes
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("CPUFREQ_VOLT=%s\n" % os.path.join(t, "missing"))
        r = run(t, pm, cpu, "cpufreq", "on", conf=conf)   # kernel without b6-eem
        assert r.returncode == 0 and cfstart(t) == "start 0\n" and "kernel without b6-eem" in r.stdout, r
        n += 1
        em = os.path.join(t, "b6eem")
        os.makedirs(em)
        ctl = os.path.join(em, "ctl")
        open(os.path.join(em, "status"), "w").write("state running, apply 1, margin 2, efuse ok, error 0\nL: x\n")
        for cfg, want, last in (("", "voltage tracking started (applied, + 2 steps)", "start\n"),
                                ("EEM_MARGIN=0\n", "voltage tracking started (applied, + 0 steps)", "start\n"),
                                ("EEM=dry\nEEM_MARGIN=5\n", "voltage tracking started (dry run)", "start\n"),
                                ("EEM=off\n", None, ""),
                                ("EEM=maybe\n", "EEM=maybe invalid: fixed voltages", ""),
                                ("EEM_MARGIN=x\n", "EEM_MARGIN invalid: fixed voltages", "")):
            open(ctl, "w").close()
            open(os.path.join(t, "b6cpufreq", "start"), "w").close()
            open(conf, "w").write("CPUFREQ_VOLT=%s\n%s" % (os.path.join(t, "missing"), cfg))
            r = run(t, pm, cpu, "cpufreq", "on", conf=conf)
            assert r.returncode == 0 and cfstart(t) == "start 0\n" and open(ctl).read() == last, (cfg, r)
            if want:
                assert want in r.stdout and r.stdout.index(want) < r.stdout.index("cpufreq started"), (cfg, r)
            else:
                assert "voltage tracking" not in r.stdout, (cfg, r)
            n += 1
        if os.geteuid() != 0:   # the kernel refuses (here: unwritable): DVFS still starts, fixed table
            open(os.path.join(t, "b6cpufreq", "start"), "w").close()
            os.chmod(ctl, stat.S_IRUSR)
            open(conf, "w").write("CPUFREQ_VOLT=%s\n" % os.path.join(t, "missing"))
            r = run(t, pm, cpu, "cpufreq", "on", conf=conf)
            assert r.returncode == 0 and cfstart(t) == "start 0\n" and "refused: fixed voltages" in r.stdout, r
            os.chmod(ctl, stat.S_IRUSR | stat.S_IWUSR)
            n += 1
        r = run(t, pm, cpu, "status")
        assert "voltage tracking: state running, apply 1, margin 2" in r.stdout, r
        n += 1
        src = open(SCRIPT).read()   # order in the script: table, tracking, start
        body = src[src.index("cpufreq_on() {"):]
        assert body.index("cpufreq_volt\n") < body.index("eem_start\n") < body.index('echo "start $CPUFREQ_TOP"'), body[:400]
        n += 1
    with tempfile.TemporaryDirectory() as t:   # speed modes: up = normal (OPP 8), runtime switch, show
        pm, cpu = tree(t)
        r = run(t, pm, cpu, "up")
        assert maxf(cpu) == ["1750000", "1050000"] and "cpufreq mode normal" in r.stdout, (maxf(cpu), r)
        r = run(t, pm, cpu, "cpufreq", "mode")
        assert r.returncode == 0 and r.stdout.strip() == "normal", r
        r = run(t, pm, cpu, "cpufreq", "mode", "performance")
        assert r.returncode == 0 and maxf(cpu) == ["2200000", "1600000"], r
        assert run(t, pm, cpu, "cpufreq", "mode").stdout.strip() == "performance"
        r = run(t, pm, cpu, "cpufreq", "mode", "normal")
        assert r.returncode == 0 and maxf(cpu) == ["1750000", "1050000"], r
        assert run(t, pm, cpu, "cpufreq", "mode", "turbo").returncode == 2
        n += 1
    with tempfile.TemporaryDirectory() as t:   # CPUFREQ_MODE=performance at boot, CPUFREQ_NORMAL_OPP
        pm, cpu = tree(t)
        conf = os.path.join(t, "b6-pm.conf")
        open(conf, "w").write("CPUFREQ_MODE=performance\n")
        run(t, pm, cpu, "up", conf=conf)
        assert maxf(cpu) == ["2200000", "1600000"], maxf(cpu)
        open(conf, "w").write("CPUFREQ_NORMAL_OPP=12\n")
        run(t, pm, cpu, "cpufreq", "mode", "normal", conf=conf)
        assert maxf(cpu) == ["1218000", "643000"], maxf(cpu)
        n += 1
    with tempfile.TemporaryDirectory() as t:   # status
        pm, cpu = tree(t, cpus=2)
        open(os.path.join(pm, "dvfsrc"), "w").write("started 0\n000 00000008\n")
        open(os.path.join(pm, "spm"), "w").write("firmware_status 1 (0 0 0)\n")
        open(os.path.join(pm, "mcdi"), "w").write(" 7 000000ff\nready 0\n")
        r = run(t, pm, cpu, "status")
        assert r.returncode == 0 and "cpu1: cpu-sleep disable 1" in r.stdout and "000 00000008" not in r.stdout, r
        assert "started 0 registered 0 top 0" in r.stdout, r
        n += 1
    print("b6-pm service self-test OK (%d cases)" % n)


if __name__ == "__main__":
    main()
