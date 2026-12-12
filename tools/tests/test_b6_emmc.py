#!/usr/bin/env python3
"""Static test: MT6765 pin register order and the eMMC (MSDC0) HS400 setup in the B6 device tree.

- mainline/dts/mt6765.dtsi: pio "reg" in the order pinctrl-mt6765.c indexes its blocks (iocfg1..7 =
  io_cfg rt, rr, rb, lt, lm, lb, bl at the stock DT addresses). Ascending order put drive/pull fields into
  the wrong block.
- the MSDC0 drive fields at io_cfg_lt (iocfg4) bits 6/9/12/15/18 = clk/cmd/dat/ds/rst as stock
  msdc_set_driving_by_id; checked against the kernel's pin table when the kernel source is present
  (work/src/mainline/linux-*/drivers/pinctrl/mediatek/pinctrl-mt6765.c).
- &mmc0: HS200 + HS400 1.8 V, both pinctrl states = the stock HS values (4 on DAT/CLK/DSL, 3 on CMD/RSTB).
"""
import glob
import os
import re

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
DTSI = os.path.join(ROOT, "mainline", "dts", "mt6765.dtsi")
DTS = os.path.join(ROOT, "mainline", "dts", "mt6765-bigme-b6.dts")

# stock DT (analysis/boot_a-dtb.dts io_cfg_* nodes) in the driver's index order
EXPECT = [0x10005000, 0x10002C00, 0x10002800, 0x10002A00, 0x10002000, 0x10002200, 0x10002400, 0x10002600,
          0x1000B000]
# pin -> (function, stock drive field bit at io_cfg_lt + 0, HS drive value)
MSDC0 = {122: ("CMD", 9, 3), 123: ("DAT0", 12, 4), 124: ("CLK", 6, 4), 125: ("DAT2", 12, 4),
         126: ("DAT4", 12, 4), 127: ("DAT6", 12, 4), 128: ("DAT1", 12, 4), 129: ("DAT5", 12, 4),
         130: ("DAT7", 12, 4), 131: ("DSL", 15, 4), 132: ("DAT3", 12, 4), 133: ("RSTB", 18, 3)}


def node(text, label):
    i = text.index(label)
    j = text.index("{", i)
    depth = 0
    for k in range(j, len(text)):
        depth += {"{": 1, "}": -1}.get(text[k], 0)
        if depth == 0:
            return text[i:k + 1]
    raise AssertionError("unterminated " + label)


def main():
    dtsi = open(DTSI).read()
    pio = node(dtsi, "pio: pinctrl@10005000")
    reg = re.search(r"reg = (.*?);", pio, re.S).group(1)
    bases = [int(m, 16) for m in re.findall(r"<0 (0x[0-9a-fA-F]+) 0 0x[0-9a-fA-F]+>", reg)]
    assert bases == EXPECT, [hex(b) for b in bases]
    names = re.findall(r'"(iocfg\d|eint)"', pio)
    assert names == ["iocfg%d" % i for i in range(8)] + ["eint"], names

    dts = open(DTS).read()
    mmc = node(dts, "&mmc0 {")
    for p in ("mmc-hs200-1_8v;", "mmc-hs400-1_8v;", "mediatek,hs400-ds-dly3 = <20>;", "bus-width = <8>;", 'pinctrl-names = "default", "state_uhs";',
              "pinctrl-0 = <&mmc0_pins_uhs>;", "pinctrl-1 = <&mmc0_pins_uhs>;"):
        assert p in mmc, p
    assert "vqmmc" not in mmc.split("*/")[-1]          # fixed 1.8 V I/O rail: no regulator described
    st = node(dts, "mmc0_pins_uhs: mmc0-uhs-pins")
    seen = {}
    for grp in re.findall(r"pins-[\w-]+ \{(.*?)\};", st, re.S):
        drv = int(re.search(r"drive-strength = <(\d+)>;", grp).group(1))
        for pin, fn in re.findall(r"MTK_PIN_NO\((\d+)\) \| (\d+)", grp):
            assert fn == "1", (pin, fn)
            assert int(pin) not in seen, pin
            seen[int(pin)] = drv
    assert seen == {p: v[2] for p, v in MSDC0.items()}, seen

    # kernel pin table (when present): MSDC0 drive fields in iocfg4 = io_cfg_lt at the stock bits
    srcs = sorted(glob.glob(os.path.join(ROOT, "work", "src", "mainline", "linux-*", "drivers", "pinctrl",
                                         "mediatek", "pinctrl-mt6765.c")))
    checked = 0
    if srcs:
        c = open(srcs[-1]).read()
        drv = c[c.index("mt6765_pin_drv_range[]"):]
        drv = drv[:drv.index("};")]
        for m in re.finditer(r"PINS?_FIELD_BASE\((\d+), (\d+), (\d+), (0x[0-9a-f]+), 0x10, (\d+), 3\)", drv):
            s, e, base, off, bit = int(m[1]), int(m[2]), int(m[3]), int(m[4], 16), int(m[5])
            for p in range(s, e + 1):
                if p in MSDC0:
                    assert (base, off, bit) == (4, 0, MSDC0[p][1]), (p, base, off, bit)
                    checked += 1
        assert checked == len(MSDC0), checked
        h = open(os.path.join(os.path.dirname(srcs[-1]), "pinctrl-mtk-mt6765.h")).read()
        for p, (fn, _, _) in MSDC0.items():
            blk = h[h.index('"GPIO%d"' % p):]
            blk = blk[:blk.index("),\n\tMTK_PIN(") if "),\n\tMTK_PIN(" in blk else len(blk)]
            assert 'MTK_FUNCTION(1, "MSDC0_%s")' % fn in blk, (p, fn)
    print("b6 eMMC self-test OK (%d kernel table entries checked)" % checked)


if __name__ == "__main__":
    main()
