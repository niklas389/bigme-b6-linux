#!/usr/bin/env python3
"""Self-test for rootfs/overlay/usr/local/sbin/b6-factory-reset with stand-ins for mount, mkfs and reboot (a "partition"
is a file DEV with its content in DEV.d; mounting = a symlink):
   - check: ok with the release line; no image / no rescue system: refused;
   - on the rescue root (its home screen): check and request work on its own image, "run" starts without a restart;
   - switched off while "run" checks: no request left, nothing erased later;
   - request: refused on a low battery without a charger and with a damaged image, nothing armed then; else script, unit
     and request on the rescue root, b6root.once = rescue, restart; the main root's data untouched;
   - run: only on the rescue root with a request; the old data is gone, the image unpacked, device files (host keys,
     WiFi MAC, CPU voltages, panel data) taken over, no WiFi network left on either root, request removed;
   - a damaged image before the erase: old system untouched, request dropped; an interrupted unpacking: no
     /etc/b6-mainline on the new root (the init then starts the rescue root), request kept, the next run completes."""
import hashlib
import os
import shutil
import subprocess
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "rootfs", "overlay", "usr", "local", "sbin", "b6-factory-reset")
UNIT = os.path.join(REPO, "debian", "overlay", "etc", "systemd", "system", "b6-factory-reset.service")


def put(p, s, mode=0o644):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as f:
        f.write(s)
    os.chmod(p, mode)


def rd(p):
    return open(p).read()


class Dev:
    def __init__(self, t):
        self.t = t
        self.main, self.resc = os.path.join(t, "p50"), os.path.join(t, "p42")
        self.bin = os.path.join(t, "bin")
        for d in (self.main, self.resc):
            put(d, "")
            os.makedirs(d + ".d")
        put(self.bin + "/mount", '#!/bin/sh\necho "mount $*" >> %s/calls\nrmdir "$4" && ln -s "$3.d" "$4"\n' % t, 0o755)
        put(self.bin + "/umount", '#!/bin/sh\n[ -L "$1" ] || exit 1\nrm "$1" && mkdir "$1"\n', 0o755)
        put(self.bin + "/mkfs.ext4", '#!/bin/sh\nfor d; do :; done\necho "mkfs $d" >> %s/calls\nrm -rf "$d.d"; mkdir "$d.d"\n' % t, 0o755)
        put(self.bin + "/findmnt", "#!/bin/sh\necho /dev/root\n", 0o755)
        put(self.bin + "/sync", "#!/bin/sh\n", 0o755)
        m, r = self.main + ".d", self.resc + ".d"
        for root in (m, r):
            put(root + "/etc/b6-mainline", "x\n")
            put(root + "/sbin/init", "#!/bin/sh\n", 0o755)
            put(root + "/etc/wpa_supplicant/wpa_supplicant-wlan0.conf", "network={\n ssid=\"home\"\n}\n", 0o600)
        put(m + "/home/b6/Books/a.epub", "book")
        put(m + "/usr/local/sbin/b6-factory-reset", rd(SCRIPT), 0o755)
        put(m + "/etc/systemd/system/b6-factory-reset.service", rd(UNIT))
        put(m + "/sys/class/power_supply/battery/capacity", "80\n")
        put(m + "/sys/class/power_supply/battery/status", "Discharging\n")
        put(r + "/etc/b6-rescue", "rescue\n")
        put(r + "/etc/dropbear/dropbear_ed25519_host_key", "key")
        put(r + "/var/lib/b6-wifi/mac", "mac")
        put(r + "/etc/b6-cpufreq-volt", "volt")
        put(r + "/usr/lib/firmware/b6/waveform.bin", "wf")
        src = os.path.join(t, "src")
        put(src + "/etc/b6-mainline", "new\n")
        put(src + "/etc/fresh", "fresh\n")
        put(src + "/sbin/init", "#!/bin/sh\n", 0o755)
        os.makedirs(src + "/home/b6/Books")
        self.img = r + "/b6factory/image.tar.gz"
        os.makedirs(os.path.dirname(self.img))
        with tarfile.open(self.img, "w:gz") as f:
            f.add(src, ".")
        put(r + "/b6factory/image.sha256", hashlib.sha256(open(self.img, "rb").read()).hexdigest() + "\n")
        put(r + "/b6factory/image.release", "2026-12-26 v9 debian\n")

    def run(self, verb, rescue=False, script=SCRIPT, **env):
        root = (self.resc if rescue else self.main) + ".d"
        e = dict(os.environ, PATH=self.bin + ":" + os.environ["PATH"], B6_FR_ROOT=root, B6_FR_RESCUE=self.resc,
                 B6_FR_MAIN=self.main, B6_FR_MNT=self.t + "/mnt", B6_FR_REBOOT="touch %s/rebooted" % self.t,
                 B6_FR_SCREEN="no", B6_FR_WAIT="0", B6_FR_START="touch %s/started" % self.t, **env)
        if os.path.exists(self.t + "/rebooted"):
            os.unlink(self.t + "/rebooted")
        p = subprocess.run(["sh", script, verb], env=e, capture_output=True, text=True, timeout=30)
        self.rebooted = os.path.exists(self.t + "/rebooted")
        return p


def case(fn):
    t = tempfile.mkdtemp()
    try:
        fn(Dev(t))
    finally:
        shutil.rmtree(t)


def t_check(d):
    r = d.run("check")
    assert r.returncode == 0 and r.stdout == "ok 2026-12-26 v9 debian\n", (r.stdout, r.stderr)
    assert not os.path.islink(d.t + "/mnt"), "left mounted"
    r = d.run("check", rescue=True)
    assert r.returncode == 0 and r.stdout == "ok 2026-12-26 v9 debian\n", r.stderr
    os.unlink(d.resc + ".d/b6factory/image.sha256")
    r = d.run("check")
    assert r.returncode == 1 and "no factory image" in r.stderr
    os.unlink(d.resc + ".d/etc/b6-rescue")
    assert d.run("check").returncode == 1


def armed(d):
    return os.path.exists(d.main + ".d/b6root.once") or os.path.exists(d.resc + ".d/b6factory/request")


def t_refuse(d):
    bat = d.main + ".d/sys/class/power_supply/battery/"
    put(bat + "capacity", "12\n")
    r = d.run("request")
    assert r.returncode == 1 and "battery" in r.stderr and not armed(d) and not d.rebooted
    put(bat + "status", "Charging\n")
    with open(d.img, "ab") as f:
        f.write(b"x")
    r = d.run("request")
    assert r.returncode == 1 and "damaged" in r.stderr and not armed(d) and not d.rebooted
    r = d.run("run", rescue=True)
    assert r.returncode == 1 and "no reset requested" in r.stderr
    assert "mkfs" not in rd(d.t + "/calls")


def t_reset(d):
    m, r = d.main + ".d", d.resc + ".d"
    p = d.run("request")
    assert p.returncode == 0 and d.rebooted, p.stderr
    assert rd(m + "/b6root.once") == "rescue\n" and os.path.exists(m + "/home/b6/Books/a.epub")
    assert os.path.islink(r + "/etc/systemd/system/multi-user.target.wants/b6-factory-reset.service")
    assert "ConditionPathExists=!/b6factory/request" in rd(r + "/etc/systemd/system/b6-launcher.service.d/factory.conf")
    assert d.run("run").returncode == 1                          # never on the main root
    p = d.run("run", rescue=True, script=r + "/usr/local/sbin/b6-factory-reset")
    assert p.returncode == 0 and d.rebooted, (p.stdout, p.stderr)
    assert not os.path.exists(m + "/home/b6/Books/a.epub") and rd(m + "/etc/fresh") == "fresh\n"
    assert os.path.exists(m + "/etc/b6-mainline") and not armed(d)
    assert rd(m + "/etc/dropbear/dropbear_ed25519_host_key") == "key" and rd(m + "/var/lib/b6-wifi/mac") == "mac"
    assert rd(m + "/etc/b6-cpufreq-volt") == "volt" and rd(m + "/usr/lib/firmware/b6/waveform.bin") == "wf"
    for root in (m, r):
        w = root + "/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"
        assert "network" not in rd(w) and os.stat(w).st_mode & 0o777 == 0o600, root


def t_damaged(d):
    m, r = d.main + ".d", d.resc + ".d"
    assert d.run("request").returncode == 0
    with open(d.img, "ab") as f:
        f.write(b"x")
    p = d.run("run", rescue=True)
    assert p.returncode == 1 and "Nothing was erased" in p.stdout and d.rebooted
    assert os.path.exists(m + "/home/b6/Books/a.epub") and not os.path.exists(r + "/b6factory/request")


def t_interrupted(d):
    m, r = d.main + ".d", d.resc + ".d"
    assert d.run("request").returncode == 0
    put(d.bin + "/tar", '#!/bin/sh\n%s "$@"\nexit 1\n' % shutil.which("tar"), 0o755)
    p = d.run("run", rescue=True)
    assert p.returncode == 1 and not d.rebooted and "try again" in p.stdout
    assert not os.path.exists(m + "/etc/b6-mainline") and os.path.exists(r + "/b6factory/request")
    os.unlink(d.bin + "/tar")
    p = d.run("run", rescue=True)
    assert p.returncode == 0 and os.path.exists(m + "/etc/b6-mainline") and not os.path.exists(r + "/b6factory/request")


def t_from_rescue(d):
    m, r = d.main + ".d", d.resc + ".d"
    bat = r + "/sys/class/power_supply/battery/"
    put(bat + "capacity", "12\n")
    put(bat + "status", "Discharging\n")
    p = d.run("request", rescue=True)
    assert p.returncode == 1 and "battery" in p.stderr and not armed(d) and not os.path.exists(d.t + "/started")
    put(bat + "capacity", "70\n")
    os.unlink(m + "/etc/b6-mainline")                            # a damaged main system: that is what it is for
    p = d.run("request", rescue=True)
    assert p.returncode == 0 and not d.rebooted and os.path.exists(d.t + "/started"), p.stderr
    assert os.path.exists(r + "/b6factory/request") and not os.path.exists(m + "/b6root.once")
    assert os.path.islink(r + "/etc/systemd/system/multi-user.target.wants/b6-factory-reset.service")
    p = d.run("run", rescue=True)
    assert p.returncode == 0 and d.rebooted and rd(m + "/etc/fresh") == "fresh\n" and os.path.exists(m + "/etc/b6-mainline")
    assert not armed(d) and not os.path.exists(r + "/b6factory/request.now")


def t_off_while_checking(d):
    m, r = d.main + ".d", d.resc + ".d"
    assert d.run("request").returncode == 0
    put(d.bin + "/sha256sum", "#!/bin/sh\nkill -9 $(ps -o ppid= -p $PPID)\nkill -9 $PPID\n", 0o755)   # the end of "run" in its check
    d.run("run", rescue=True)
    os.unlink(d.bin + "/sha256sum")
    assert not os.path.exists(r + "/b6factory/request") and os.path.exists(m + "/home/b6/Books/a.epub")
    assert "mkfs" not in rd(d.t + "/calls") and d.run("run", rescue=True).returncode == 1


for f in (t_check, t_refuse, t_reset, t_damaged, t_interrupted, t_from_rescue, t_off_while_checking):
    case(f)
u = rd(UNIT)
assert "ConditionPathExists=/etc/b6-rescue" in u and "ConditionPathExists=/b6factory/request" in u
pkg = rd(os.path.join(REPO, "debian", "pkg.sh"))
assert "b6-factory-reset;" in pkg and "b6-factory-reset.service" not in pkg.split("MASK_base")[0], "never enabled on the main root"
init = rd(os.path.join(REPO, "mainline", "init-test.c"))
assert '"/etc/b6-mainline"' in init or "etc/b6-mainline" in init
print("b6-factory-reset self-test OK")
