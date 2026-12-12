#!/usr/bin/env python3
"""Self-test for debian/build.sh, debian/install.sh and debian/overlay (docs/debian.md D1): units reference
existing programs and are enabled; secrets never enter the tarball (no private host keys, WiFi networks, MAC,
per-chip voltages; only the public authorized_keys); root locked; install keeps numeric owners and copies the
device-local files on the device (wpa config 0600); the rc-service shim maps to systemctl."""
import os
import re
import subprocess
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
DEB = os.path.join(ROOT, "debian")
OVL = os.path.join(DEB, "overlay")


def units():
    d = os.path.join(OVL, "etc/systemd/system")
    return {f: open(os.path.join(d, f)).read() for f in os.listdir(d) if f.endswith(".service")}


def main():
    build = open(os.path.join(DEB, "build.sh")).read()
    inst = open(os.path.join(DEB, "install.sh")).read()
    for s in ("build.sh", "install.sh"):
        subprocess.run(["sh", "-n", os.path.join(DEB, s)], check=True)
        assert os.access(os.path.join(DEB, s), os.X_OK), s
    assert "set -eu" in build and "set -eu" in inst

    # units: every ExecStart program exists (overlay, shared rootfs scripts, or a Debian package path), enabled
    shared = {"b6-pm", "b6-wifi", "b6-suspend", "b6-battlog", "b6-serial", "b6-power-key"}
    m = re.search(r"for f in ([\w\- ]+); do\n\tinstall -m 0755 \"\$REPO/rootfs/overlay/usr/local/sbin/\$f\"", build)
    assert m and set(m.group(1).split()) == shared, m and m.group(1)
    helpers = set(re.search(r"for p in ([\w ]+); do\n\t\"\$CC\" -static", build).group(1).split())
    enabled = re.search(r'UNITS="([^"]+)"', build, re.S).group(1).split()
    for name, text in units().items():
        assert name in enabled, "%s not enabled" % name
        for cmd in re.findall(r"^Exec(?:Start|Stop|StartPre|StartPost)=(\S+)", text, re.M):
            if cmd.startswith("/usr/local/sbin/"):
                assert cmd.rsplit("/", 1)[1] in shared or os.path.exists(os.path.join(OVL, cmd[1:])), cmd
            elif cmd.startswith("/usr/local/bin/"):
                assert cmd.rsplit("/", 1)[1] in helpers | {"reboot-bootloader", "umtprd"}, cmd
            elif cmd.startswith("/usr/local/lib/"):
                assert os.access(os.path.join(OVL, cmd[1:]), os.X_OK), cmd
            else:
                assert cmd in ("/bin/sh",), cmd
        assert "[Install]" in text and "WantedBy=multi-user.target" in text, name
    for u in ("systemd-networkd.service", "systemd-resolved.service", "systemd-timesyncd.service"):
        assert u in enabled
    assert "systemd-networkd-wait-online.service" in re.search(r'MASK="([^"]+)"', build).group(1)
    drop = open(os.path.join(OVL, "etc/systemd/system/wpa_supplicant@wlan0.service.d/b6.conf")).read()
    assert "PartOf=b6-wifi.service" in drop and "Wants=wpa_supplicant@wlan0.service" in units()["b6-wifi.service"]
    assert open(os.path.join(OVL, "etc/b6-mainline")).read().strip()
    # umtprd from the APKBUILD's commit, hash-checked before unpacking, with our FunctionFS patch
    assert build.index("sha512sum -c") < build.index('tar -xzf "$U/src.tar.gz"') < build.index("patch -d \"$U/uMTP-Responder-$UC\" -p1")
    # watchdog: pinger found by its process name (pidof matches argv[0] = /init), property set over D-Bus
    wh = open(os.path.join(OVL, "usr/local/lib/b6/watchdog-handover")).read()
    assert "pgrep -x b6wdping" in wh and "pidof" not in "\n".join(l for l in wh.splitlines() if not l.startswith("#"))
    assert wh.index("kill") < wh.index("RuntimeWatchdogUSec t")
    assert "b6-watchdog.service" in build
    # CONNSYS firmware: package from the vendor data (version = vendor build), installed by dpkg in the build;
    # install.sh copies the device's files only when the package is missing
    fw = open(os.path.join(ROOT, "debian", "firmware-deb.sh")).read()
    assert "ro\\.vendor\\.build\\.version\\.incremental" in fw and "dpkg-deb --root-owner-group" in fw
    assert 'case $OUT in "$REPO"/work/*)' in fw                      # stays in work/ (never committed)
    assert 'chroot \\"\\$1\\" dpkg -i' in build and build.index("dpkg -i") < build.index("systemctl enable")
    assert "if [ ! -e $D/usr/share/doc/b6-connsys-firmware/copyright ]; then" in inst
    # logind leaves the power key and the cover to b6keys / b6-suspend
    ld = open(os.path.join(OVL, "etc/systemd/logind.conf.d/b6.conf")).read()
    assert "HandlePowerKey=ignore" in ld and "HandleLidSwitch=ignore" in ld
    assert "-s" in open(os.path.join(OVL, "etc/default/dropbear")).read()       # key login only

    # secrets: nothing device-local in the overlay or the build; private host keys removed; root locked
    for dp, _, fs in os.walk(OVL):
        for f in fs:
            assert not re.search(r"host_key|wpa_supplicant.*\.conf$|^mac$|cpufreq-volt|\.pem$|id_", f), f
    assert 'rm -f \\"\\$1\\"/etc/dropbear/dropbear_*_host_key*' in build
    assert 'passwd -l root' in build
    assert re.search(r"AUTH_KEYS=\$\{AUTH_KEYS:-\$REPO/work/ssh/authorized_keys\}", build)
    assert "b6_claude\"" not in build and "wpa_supplicant.conf" not in build

    # install: numeric owners; device-local copies inside the remote script (A=$P on the device), wpa 0600
    assert "tar --numeric-owner -xpf - -C $P/debian.new" in inst
    # where p42 is: the running Debian is recognised before the Alpine mainline root (both carry b6-mainline);
    # only V1 unmounts
    prep = inst[inst.index("PREP='"):inst.index("echo \"unpacking")]
    assert prep.index("/etc/debian_version") < prep.index("elif [ -e /etc/b6-mainline ]; then P=; V1=no")
    assert "if [ $V1 = yes ]; then umount $P; fi" in inst
    remote = inst[inst.index("A=$P; O=$P/debian; D=$P/debian.new"):]
    for f in ("dropbear_*_host_key*", "wpa_supplicant-wlan0.conf", "var/lib/b6-wifi/mac", "etc/b6-cpufreq-volt"):
        assert f in remote, f
    assert 'sed "/^dik_cipher=/d; /^dik=/d"' in remote          # wpa_supplicant 2.11 lines unknown to 2.10
    assert "umask 077" in remote and "chmod 0600 $W" in remote
    # old Debian first; its user data copied (not moved), .ssh from the build
    assert re.search(r'src\(\) \{ if \[ -n "\$O" \] && \[ -e "\$O/\$1" \]; then echo "\$O/\$1"; elif', remote)
    assert 'U=$O; if [ -z "$U" ]; then U=$A; fi' in remote and "for e in $U/root/* $U/root/.[!.]*; do" in remote
    assert "case $e in */.ssh|" in remote and "cp -a \"$e\" $D/root/" in remote and "mv $O/root" not in remote
    assert remote.index("mv $D $P/debian") > remote.rindex("cp -")                     # swap after the copies
    code = "\n".join(l for l in inst.splitlines() if not l.lstrip().startswith("#"))
    assert "set-active" not in code and "reboot" not in code

    # rc-service shim
    with tempfile.TemporaryDirectory() as t:
        sc = os.path.join(t, "systemctl")
        open(sc, "w").write('#!/bin/sh\necho "$*" >> %s/calls\n[ "$1" = -q ] && [ "$3" = b6-wifi.service ]\n' % t)
        os.chmod(sc, 0o755)
        env = dict(os.environ, PATH=t + ":" + os.environ["PATH"])
        shim = os.path.join(OVL, "usr/local/sbin/rc-service")
        r = [subprocess.run(["sh", shim, *a], env=env).returncode
             for a in (("b6-wifi", "stop"), ("b6-wifi", "status"), ("b6-usb", "status"), ("x", "bogus"))]
        assert r == [1, 0, 1, 2], r     # stop: fake systemctl returns 1 for non -q calls
        assert open(os.path.join(t, "calls")).read().splitlines() == [
            "stop b6-wifi.service", "-q is-active b6-wifi.service", "-q is-active b6-usb.service"]
    print("debian build self-test OK")


if __name__ == "__main__":
    main()
