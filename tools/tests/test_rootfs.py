#!/usr/bin/env python3
"""Self-test for rootfs/ (Alpine root filesystem build).

1. Shell syntax of build.sh, populate.sh, the overlay scripts and initramfs/init.
2. Every OpenRC script is an openrc-run script; every service of ours that populate.sh enables
   exists in the overlay; inittab entry script exists; build.sh installs the UI fonts (Tabler, Noto link).
3. If an image was built (work/alpine-rootfs.img): ext4 without features the 4.19 kernel lacks,
   /sbin/init, our binaries, services and runlevel links present (debugfs, read-only).
"""
import os
import re
import shutil
import subprocess
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
RF = os.path.join(REPO, "rootfs")
OURS = {"b6-usb", "b6net", "b6-time", "fuelgauged", "b6-wifi", "einkd", "einkterm", "b6keys", "b6slot", "b6-resize",
        "b6-statusbar", "b6-launcher", "b6-overlay", "b6-battlog", "b6-ntp", "b6light", "b6-pm"}
# in the overlay but not enabled: koreader (started from the launcher)
NOT_ENABLED = {"koreader"}
UNSUPPORTED_419 = {"orphan_file", "fast_commit", "casefold", "verity", "stable_inodes"}


def main():
    subprocess.run(["bash", "-n", os.path.join(RF, "build.sh")], check=True)
    for f in [os.path.join(RF, "populate.sh"), os.path.join(REPO, "initramfs", "init")]:
        subprocess.run(["sh", "-n", f], check=True)
    initd = os.path.join(RF, "overlay", "etc", "init.d")
    for s in os.listdir(initd):
        path = os.path.join(initd, s)
        text = open(path).read()
        assert text.startswith("#!/sbin/openrc-run\n"), s
        assert os.access(path, os.X_OK), s
        subprocess.run(["sh", "-n", path], check=True)
    for s in os.listdir(os.path.join(RF, "overlay", "usr", "local", "sbin")):
        p = os.path.join(RF, "overlay", "usr", "local", "sbin", s)
        assert os.access(p, os.X_OK), s
        subprocess.run(["sh", "-n", p], check=True)
    pop = open(os.path.join(RF, "populate.sh")).read()
    enabled = set()
    for line in re.findall(r"^\s*add (\w+) (.+)$", pop, re.M):
        enabled |= set(line[1].split())
    assert OURS <= enabled, OURS - enabled
    # mainline profile (E3b): slot A stays a trial boot (no b6slot), no stock-only services
    ml = pop[pop.index('if [ "${PROFILE:-v1}" = mainline ]; then'):pop.index("else", pop.index('"${PROFILE:-v1}" = mainline'))]
    mls = " ".join(re.findall(r"^\s*add (.+)$", ml, re.M)).split()
    for bad in ("b6slot", "b6-usb", "fuelgauged"):
        assert bad not in mls, bad
    # power key -> b6-suspend (s2idle) and the battery history also on mainline
    assert re.search(r"add boot [^\n]*\bb6keys\b", ml) and re.search(r"add default [^\n]*\bb6-battlog\b", ml), ml
    # WiFi on mainline through b6-consys + mt76 (no Android chroot), NTP after it
    assert "b6-wifi" in mls and "b6-ntp" in mls, mls
    # power setup (b6-pm driver) only on mainline, in the boot runlevel
    v1 = pop[pop.index("else", pop.index('"${PROFILE:-v1}" = mainline')):pop.index("fi", pop.index("else", pop.index('"${PROFILE:-v1}" = mainline')))]
    assert "b6-pm" in mls and "b6-pm" not in v1
    assert re.search(r"add boot .*\bb6-pm\b", ml)
    assert OURS | NOT_ENABLED == set(os.listdir(initd)), set(os.listdir(initd)) ^ (OURS | NOT_ENABLED)
    assert not NOT_ENABLED & enabled
    assert "/usr/local/sbin/b6-serial" in pop
    build = open(os.path.join(RF, "build.sh")).read()
    assert "usr/share/fonts/tabler" in build and "lib/koreader/fonts/noto" in build, "UI fonts not installed"
    pkgs = re.search(r'^PKGS="([^"]*)"', build, re.M).group(1).split()
    assert "wireless-regdb" in pkgs and "iw" in pkgs, "WiFi country (b6-wifi country) needs regulatory.db and iw"

    img = os.path.join(REPO, "work", "alpine-rootfs.img")
    if os.path.exists(img) and shutil.which("dumpe2fs") and shutil.which("debugfs"):
        h = subprocess.run(["dumpe2fs", "-h", img], capture_output=True, text=True, check=True).stdout
        feats = set(re.search(r"Filesystem features:\s+(.*)", h).group(1).split())
        assert not feats & UNSUPPORTED_419, feats & UNSUPPORTED_419

        def ls(path):
            r = subprocess.run(["debugfs", "-R", "ls -l " + path, img], capture_output=True, text=True)
            return r.stdout

        assert "init" in ls("/sbin")
        bins = ls("/usr/local/bin")
        for b in ("einkd", "einkctl", "einkterm", "b6keys", "b6slot", "b6net", "b6light", "reboot-bootloader"):
            assert b in bins, b
        for lvl, svcs in (("default", ("b6-usb", "b6net", "b6-time", "dropbear", "einkd", "einkterm",
                                       "fuelgauged", "b6-wifi", "b6slot")),
                          ("sysinit", ("mdevd", "mdevd-init")), ("boot", ("b6keys", "b6-resize"))):
            out = ls("/etc/runlevels/" + lvl)
            for s in svcs:
                assert s in out, (lvl, s)
        inittab = subprocess.run(["debugfs", "-R", "cat /etc/inittab", img], capture_output=True,
                                 text=True).stdout
        tz = subprocess.run(["debugfs", "-R", "stat /etc/localtime", img], capture_output=True, text=True).stdout
        assert "zoneinfo/" in tz, tz
        sbin = ls("/usr/local/sbin")
        assert "b6-suspend" in sbin and "b6-power-key" in sbin and "b6-wifi" in sbin, sbin
        assert "b6-power.conf" in ls("/etc")
        assert "einkd" in ls("/etc/conf.d") and "einkkbd" not in ls("/usr/local/bin")
        if os.path.exists(os.path.join(REPO, "work", "super", "vendor", "bin", "fuelgauged")):
            assert "fuelgauged" in ls("/opt/android/vendor/bin") and "linker" in ls("/opt/android/system/bin")
        assert "b6-serial" in inittab and not re.search(r"^tty\d", inittab, re.M), inittab
        print("rootfs self-test OK (scripts + image)")
    else:
        print("rootfs self-test OK (scripts; no image built)")


if __name__ == "__main__":
    sys.exit(main())
