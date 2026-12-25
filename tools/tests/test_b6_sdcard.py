#!/usr/bin/env python3
"""Self-test for the SD card slot: device tree (stock MSDC1: pins 29-34 function 1, card detect GPIO12 low,
supplies VMCH 3.0 V / VMC 1.8-3.0 V, eMMC = mmc0, card = mmc1), the partition lookups that must not take a card
for the internal storage, udev rule + unit, and rootfs/overlay/usr/local/sbin/b6-sdcard with fake mount tools."""
import os
import re
import subprocess
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.join(REPO, "rootfs/overlay/usr/local/sbin/b6-sdcard")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def node(text, start):
    i = text.index(start)
    depth = 0
    for k in range(text.index("{", i), len(text)):
        depth += {"{": 1, "}": -1}.get(text[k], 0)
        if depth == 0:
            return text[i:k + 1]
    raise AssertionError(start)


def dts():
    soc = node(rd("mainline/dts/mt6765.dtsi"), "mmc1: mmc@11240000 {")
    assert "<0 0x11240000 0 0x1000>, <0 0x11c90000 0 0x1000>" in soc and "GIC_SPI 80 IRQ_TYPE_LEVEL_LOW" in soc
    assert "<&infracfg CLK_IFR_MSDC1_SRC>, <&infracfg CLK_IFR_MSDC1>" in soc
    b = rd("mainline/dts/mt6765-bigme-b6.dts")
    al = node(b, "aliases {")
    assert "mmc0 = &mmc0;" in al and "mmc1 = &mmc1;" in al
    n = node(b, "&mmc1 {")
    for p in ("bus-width = <4>;", "no-mmc;", "no-sdio;", "cd-gpios = <&pio 12 GPIO_ACTIVE_HIGH>;",
              "vmmc-supply = <&mt6357_vmch_reg>;", "vqmmc-supply = <&mt6357_vmc_reg>;", 'status = "okay";'):
        assert p in n, p
    assert "non-removable" not in n and "regulator-always-on" not in node(b, "mt6357_vmch_reg: ldo-vmch {")
    v = node(b, "mt6357_vmch_reg: ldo-vmch {")
    assert v.count("<3000000>") == 2
    v = node(b, "mt6357_vmc_reg: ldo-vmc {")
    assert "min-microvolt = <1800000>" in v and "max-microvolt = <3000000>" in v
    pins = node(b, "mmc1_pins: mmc1-pins {")
    cmd, clk, cd = (node(pins, x) for x in ("pins-cmd-dat {", "pins-clk {", "pins-cd {"))
    assert re.findall(r"MTK_PIN_NO\((\d+)\) \| 1", cmd) == ["30", "31", "32", "33", "34"] and "bias-pull-up" in cmd
    assert re.findall(r"MTK_PIN_NO\((\d+)\) \| 1", clk) == ["29"] and "bias-pull-down" in clk
    assert "MTK_PIN_NO(12) | 0" in cd and "bias-pull-up;" in cd
    cfg = rd("mainline/b6.config")
    assert "CONFIG_EXFAT_FS=y" in cfg and "CONFIG_NLS_UTF8=y" in cfg


def names():
    """a card's partition names never stand for the internal ones"""
    i = rd("mainline/init-test.c")
    f = i[i.index("static int find_part("):]
    assert 'strncmp(e->d_name, "mmcblk0p", 8)' in f[:f.index("\n}")]
    r = rd("debian/overlay/etc/udev/rules.d/60-b6-sdcard.rules")
    assert 'KERNEL=="mmcblk0p[0-9]*", OPTIONS+="link_priority=100"' in r
    assert 'ENV{SYSTEMD_WANTS}+="b6-sdcard@%k.service"' in r and 'KERNEL=="mmcblk1|mmcblk1p[0-9]*"' in r
    u = rd("debian/overlay/etc/systemd/system/b6-sdcard@.service")
    assert "BindsTo=dev-%i.device" in u and "ExecStop=/usr/local/sbin/b6-sdcard umount %i" in u


def script():
    with tempfile.TemporaryDirectory() as t:
        log, state = os.path.join(t, "log"), os.path.join(t, "mounted")
        for n, body in (("mount", 'echo "mount $*" >> %s; touch %s' % (log, state)),
                        ("umount", 'echo "umount $*" >> %s; rm -f %s' % (log, state)),
                        ("mountpoint", "[ -e %s ]" % state), ("blkid", 'cat "$FSTYPE"')):
            open(os.path.join(t, n), "w").write("#!/bin/sh\n%s\n" % body)
            os.chmod(os.path.join(t, n), 0o755)
        os.makedirs(os.path.join(t, "Books"))
        link, mnt, fs = os.path.join(t, "Books", "SD card"), os.path.join(t, "mnt"), os.path.join(t, "fs")
        env = dict(os.environ, B6_SD_MNT=mnt, B6_SD_LINK=link, B6_SD_DEV="/dev", FSTYPE=fs,
                   **{k: os.path.join(t, k.lower()) for k in ("MOUNT", "UMOUNT", "BLKID", "MOUNTPOINT")})

        def run(*a):
            return subprocess.run(["sh", SCRIPT, *a], env=env, capture_output=True, text=True)

        def lines():
            return open(log).read().splitlines() if os.path.exists(log) else []
        # only the card's devices
        for bad in ("mmcblk0p50", "mmcblk0", "sda1", "mmcblk1p1/../mmcblk0", "mmcblk1boot0", ""):
            r = run("mount", bad)
            assert r.returncode == 2 and not lines(), (bad, r)
        for typ, want in (("vfat", "uid=1000,gid=1000,umask=022,utf8=1,flush"), ("exfat", "uid=1000,gid=1000,umask=022"),
                          ("ext4", "nosuid,nodev,noexec,noatime")):
            open(fs, "w").write(typ + "\n")
            r = run("mount", "mmcblk1p1")
            assert r.returncode == 0 and os.readlink(link) == mnt, r
            m = lines()[-1]
            assert m.startswith("mount -t %s -o nosuid,nodev,noexec,noatime" % typ) and want in m
            assert m.endswith("/dev/mmcblk1p1 " + mnt), m
            n = len(lines())
            assert run("mount", "mmcblk1p2").returncode == 0 and len(lines()) == n      # one per card
            assert run("umount", "mmcblk1p1").returncode == 0 and not os.path.lexists(link)
            assert lines()[-1] == "umount -l " + mnt
        open(fs, "w").write("ntfs\n")
        n = len(lines())
        r = run("mount", "mmcblk1p1")
        assert r.returncode == 0 and "not supported" in r.stdout and len(lines()) == n
        # a real folder of that name in the library stays
        os.makedirs(link)
        open(os.path.join(link, "book"), "w").close()
        open(fs, "w").write("vfat\n")
        assert run("mount", "mmcblk1").returncode == 0 and run("umount", "mmcblk1").returncode == 0
        assert os.path.exists(os.path.join(link, "book"))


def main():
    dts()
    names()
    script()
    print("b6-sdcard self-test OK")


if __name__ == "__main__":
    main()
