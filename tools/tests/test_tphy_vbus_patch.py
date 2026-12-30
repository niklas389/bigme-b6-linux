#!/usr/bin/env python3
"""Self-test for mainline/patches/0034-phy-mtk-tphy-force-vbus.patch: the USB2 PHY's session bits are forced (valid with
the PHY on, session end with it off), only with the DT property, and the B6's device tree sets it. The bit values are
those of a boot with a cable (U2PHYDTM1 0x3f2f: works) against one without (0x226: no computer sees the reader).
With the kernel source in work/src/mainline/linux-*, checks that the patch is applied there or applies cleanly."""
import glob
import os
import re
import subprocess

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
P = os.path.join(REPO, "mainline", "patches", "0034-phy-mtk-tphy-force-vbus.patch")


def check(code):
    bits = {k: 1 << int(v) for k, v in re.findall(r"#define (P2C_\w+)\s+BIT\((\d+)\)", code)}
    f = code[code.index("static void u2_phy_instance_force_vbus("):]
    f = f[:f.index("\n}\n")]
    val = lambda expr: sum(bits[b] for b in re.findall(r"P2C_\w+", expr))
    clear = val(re.search(r"tmp &= ~\(([^)]*)\)", f).group(1))
    on, off = re.search(r"tmp \|= valid \? ([^:]*) : ([^;]*);", f).groups()
    force = val(re.search(r"tmp \|= (P2C_FORCE[^;]*);", f).group(1))
    on, off = val(on), val(off)
    assert force == 0x3c00 and on == 0x2c and off == 0x10 and clear == on | off, (force, on, off, clear)
    # role device on a boot without a cable: every VBUS and ID bit as on a working boot (bits 8 and 0: ID pull-up)
    assert (0x226 & ~clear | on | force) == 0x3f2f & ~0x101, hex(0x226 & ~clear | on | force)
    assert f.index("if (!instance->force_vbus)") < f.index("readl(")
    assert code.count("u2_phy_instance_force_vbus(instance, true);") == 1
    assert code.count("u2_phy_instance_force_vbus(instance, false);") == 1
    assert 'device_property_read_bool(dev, "bigme,force-vbus")' in code


def main():
    patch = open(P).read()
    # context lines too: the check needs the existing bit definitions
    check("\n".join(l[1:] for l in patch.splitlines() if l[:1] in ("+", " ") and not l.startswith("+++")))
    dts = open(os.path.join(REPO, "mainline", "dts", "mt6765-bigme-b6.dts")).read()
    port = dts[dts.index("&u2port0 {"):]
    assert "bigme,force-vbus;" in port[:port.index("};")]
    srcs = [s for s in sorted(glob.glob(os.path.join(REPO, "work", "src", "mainline", "linux-*"))) if os.path.isdir(s)]
    state = "no kernel source"
    if srcs:
        s = open(os.path.join(srcs[-1], "drivers", "phy", "mediatek", "phy-mtk-tphy.c")).read()
        if "u2_phy_instance_force_vbus" in s:
            check(s)
            on = s[s.index("static void u2_phy_instance_power_on("):s.index("static void u2_phy_instance_power_off(")]
            assert "u2_phy_instance_force_vbus(instance, true);" in on
            state = "applied"
        else:
            r = subprocess.run(["patch", "-p1", "--dry-run", "-s"], cwd=srcs[-1], stdin=open(P), capture_output=True)
            assert r.returncode == 0, r.stdout + r.stderr
            state = "applies"
    print("tphy vbus patch self-test OK (%s)" % state)


if __name__ == "__main__":
    main()
