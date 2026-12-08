#!/usr/bin/env python3
"""Static self-test for kmod/b6regdump/b6regdump.c: the module must stay read-only and keep its power/clock guards.
(A kernel module cannot run on the host; the build itself is checked by kmod/build.sh.)"""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kmod", "b6regdump", "b6regdump.c")


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    check("no register writes (writel/iowrite/__raw_write/regmap)",
          not re.search(r"\b(writel|writel_relaxed|writeb|writew|writeq|iowrite\d*|__raw_write\w*|regmap_\w+)\s*\(",
                        code))
    check("no i2c / gpio / pinctrl / regulator / clk calls",
          not re.search(r"\b(i2c_\w+|gpiod?_\w+|pinctrl_\w+|regulator_\w+|clk_\w+)\s*\(", code))
    check("DIS power check before any mmsys read", re.search(
        r"snap_sta\s*&\s*DIS_BIT\).*snap_sta2\s*&\s*DIS_BIT\)\)\s*return;.*readl\(blks\[0\]\.va", code, re.S)
        is not None)
    check("per-block clock-gate check", "if (!(snap_cg & blks[i].cg_mask))" in code)
    blocks = re.findall(r'\{ "(\w+)", (0x[0-9a-f]+), (0x[0-9a-f]+), ([^}]*)\}', code)
    names = {b[0]: (int(b[1], 16), int(b[2], 16), b[3].strip()) for b in blocks}
    check("blocks as expected", set(names) == {"mmsys_config", "disp_mutex", "disp_ovl0", "disp_rdma0", "dsi0",
                                               "disp_rsz0", "mipi_tx0", "smi_common", "smi_larb0",
                                               "smi_larb0_f00"})
    check("gated blocks carry their CG bits", names.get("disp_rdma0", (0, 0, ""))[2] == "BIT(10)"
          and names.get("dsi0", (0, 0, ""))[2] == "BIT(17) | BIT(28)"
          and names.get("smi_common", (0, 0, ""))[2] == "BIT(19)"
          and names.get("smi_larb0", (0, 0, ""))[2] == "BIT(19) | BIT(20)"
          and names.get("smi_larb0_f00", (0, 0, ""))[2] == "BIT(19) | BIT(20)")
    check("no block touches the EPD I2C controller 0x11008000",
          all(not (b[0] <= 0x11008000 < b[0] + b[1]) for b in names.values()))
    check("snapshot taken once", "atomic_cmpxchg(&taken, 0, 1)" in code)
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
