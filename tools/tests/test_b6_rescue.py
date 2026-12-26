#!/usr/bin/env python3
"""Self-test for debian/overlay/usr/local/sbin/b6-rescue with stand-ins for mount, chroot and reboot (a "partition" is a
file DEV with its content in DEV.d; mounting = a symlink):
   - once only on the main root; status, main, start only on the rescue root;
   - status: main ok / broken, why requested / failed / broken; start clears the boot counter and restarts, and
     refuses a damaged main root;
   - update: only the minimal rescue system (never one with b6-kernel: its postinst writes a kernel slot), not while a
     factory reset is pending; WiFi networks taken over (0600); apt runs inside the rescue root with services kept
     off; everything cleaned up, also after a failed apt (exit code not 0 then)."""
import os
import shutil
import subprocess
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
SCRIPT = os.path.join(REPO, "debian", "overlay", "usr", "local", "sbin", "b6-rescue")
WPA = "/etc/wpa_supplicant/wpa_supplicant-wlan0.conf"


def put(p, s, mode=0o644):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w") as f:
        f.write(s)
    os.chmod(p, mode)


def rd(p):
    return open(p).read()


class Dev:
    def __init__(self, t):
        self.t, self.bin = t, t + "/bin"
        self.main, self.resc = t + "/p50", t + "/p42"
        for d in (self.main, self.resc):
            put(d, "")
            put(d + ".d/etc/b6-mainline", "x\n")
            put(d + ".d/sbin/init", "#!/bin/sh\n", 0o755)
        put(self.bin + "/mount", '#!/bin/sh\necho "mount $*" >> %s/calls\n[ "$1" = -o ] || exit 0\n'
            'rmdir "$4" && ln -s "$3.d" "$4"\n' % t, 0o755)
        put(self.bin + "/umount", '#!/bin/sh\necho "umount $1" >> %s/calls\n[ -L "$1" ] || exit 0\nrm "$1" && mkdir "$1"\n' % t, 0o755)
        put(self.bin + "/dmesg", "#!/bin/sh\ncat %s/dmesg 2>/dev/null\n" % t, 0o755)
        put(self.bin + "/sync", "#!/bin/sh\n", 0o755)
        put(self.bin + "/chroot", '#!/bin/sh\nr=$1; shift\necho "chroot $*" >> %s/calls\n'
            '[ -x "$r/usr/sbin/policy-rc.d" ] && [ -s "$r/run/systemd/resolve/stub-resolv.conf" ] || exit 9\n'
            '[ ! -e "$r/run/systemd/system" ] || exit 8\n'
            'case "$*" in *upgrade*) [ ! -e %s/apt.fail ] || exit 100 ;; esac\n' % (t, t), 0o755)
        put(self.main + ".d/etc/resolv.conf", "nameserver 127.0.0.53\n")
        put(self.main + ".d" + WPA, "update_config=1\nnetwork={\n ssid=\"home\"\n}\n", 0o600)
        r = self.resc + ".d"
        put(r + "/etc/b6-rescue", "minimal\nrescue system\n")
        put(r + WPA, "update_config=1\n", 0o600)
        for d in ("/usr/sbin", "/var/lib/dpkg/info", "/b6factory"):
            os.makedirs(r + d)

    def run(self, verb, rescue=False):
        for f in ("rebooted", "calls"):
            if os.path.exists(self.t + "/" + f):
                os.unlink(self.t + "/" + f)
        e = dict(os.environ, PATH=self.bin + ":" + os.environ["PATH"], B6_RS_NS="1",
                 B6_RS_ROOT=(self.resc if rescue else self.main) + ".d", B6_RS_SUPER=self.resc, B6_RS_LINUX=self.main,
                 B6_RS_MNT=self.t + "/mnt", B6_RS_REBOOT="touch %s/rebooted" % self.t)
        p = subprocess.run(["sh", SCRIPT, verb], env=e, capture_output=True, text=True, timeout=30)
        self.rebooted = os.path.exists(self.t + "/rebooted")
        self.calls = rd(self.t + "/calls") if os.path.exists(self.t + "/calls") else ""
        assert not os.path.islink(self.t + "/mnt"), "left mounted: " + verb
        return p


def t_main_root(d):
    assert d.run("once").returncode == 0 and rd(d.main + ".d/b6root.once") == "rescue\n"
    for v in ("status", "main", "start"):
        assert d.run(v).returncode == 1 and not d.rebooted and not d.calls, v
    for v in ("once", "update"):
        assert d.run(v, rescue=True).returncode == 1 and not d.calls, v
    assert d.run("nonsense").returncode == 1


def t_status(d):
    put(d.t + "/dmesg", "[2.7] b6-m1: mainroot: rescue requested (b6root.once)\n")
    assert d.run("status", rescue=True).stdout == "main ok\nwhy requested\n"
    put(d.t + "/dmesg", "[2.7] b6-m1: mainroot: 2 boots of /dev/mmcblk0p50 without success: rescue\n")
    assert d.run("status", rescue=True).stdout == "main ok\nwhy failed\n"
    put(d.main + ".d/b6boot.count", "2\n")
    put(d.main + ".d/b6root.once", "rescue\n")
    p = d.run("start", rescue=True)
    assert p.returncode == 0 and d.rebooted, p.stderr
    assert not os.path.exists(d.main + ".d/b6boot.count") and not os.path.exists(d.main + ".d/b6root.once")
    os.rename(d.main, d.main + ".later")                         # the device link comes later in the boot
    put(d.bin + "/sleep", "#!/bin/sh\nmv %s.later %s\n" % (d.main, d.main), 0o755)
    assert d.run("status", rescue=True).stdout == "main ok\nwhy failed\n"
    os.unlink(d.main + ".d/etc/b6-mainline")
    assert d.run("status", rescue=True).stdout == "main broken\nwhy broken\n"
    p = d.run("start", rescue=True)
    assert p.returncode == 1 and not d.rebooted and "damaged" in p.stderr


def clean(d):
    r = d.resc + ".d"
    return not os.path.exists(r + "/usr/sbin/policy-rc.d") and not os.path.exists(r + "/run/systemd/resolve/stub-resolv.conf")


def t_update(d):
    r = d.resc + ".d"
    p = d.run("update")
    assert p.returncode == 0 and "up to date" in p.stdout and clean(d), (p.stdout, p.stderr)
    c = [x for x in d.calls.splitlines() if x.startswith("chroot")]
    assert "--configure -a" in c[0] and c[1].endswith(" update") and c[2].endswith(" upgrade") and "--force-confold" in c[2], c
    assert 'ssid="home"' in rd(r + WPA) and os.stat(r + WPA).st_mode & 0o777 == 0o600
    # no network on the main root (after a factory reset): the rescue root keeps its own
    put(d.main + ".d" + WPA, "update_config=1\n", 0o600)
    assert d.run("update").returncode == 0 and 'ssid="home"' in rd(r + WPA)
    put(d.t + "/apt.fail", "")
    p = d.run("update")
    assert p.returncode != 0 and "up to date" not in p.stdout and clean(d)
    os.unlink(d.t + "/apt.fail")
    put(r + "/b6factory/request", "x")
    assert d.run("update").returncode == 1 and "chroot" not in d.calls
    os.unlink(r + "/b6factory/request")
    put(r + "/var/lib/dpkg/info/b6-kernel.list", "")
    p = d.run("update")
    assert p.returncode == 0 and "left as it is" in p.stdout and "chroot" not in d.calls
    os.unlink(r + "/var/lib/dpkg/info/b6-kernel.list")
    put(r + "/etc/b6-rescue", "rescue root (old, full copy)\n")
    assert d.run("update").returncode == 0 and "chroot" not in d.calls


for f in (t_main_root, t_status, t_update):
    t = tempfile.mkdtemp()
    try:
        f(Dev(t))
    finally:
        shutil.rmtree(t)
s = rd(SCRIPT)
assert "unshare --mount --propagation private" in s
init = rd(os.path.join(REPO, "mainline", "init-test.c"))       # the messages "status" looks for
assert "mainroot: %d boots of %s without success: rescue" in init and "mainroot: rescue requested" in init
print("b6-rescue self-test OK")
