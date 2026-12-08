#!/usr/bin/env python3
"""Self-test: the ICN6211 init table in the mainline board DTS (chipone,init-table) equals the stock lcm_init
table documented in docs/eink-driver.md, in the same order (M4 safety requirement 6); the TPS65185 node, if any, uses
the own B6 driver (never ti,tps65185) and the rails-on interface stays off in b6.config (requirement 8)."""
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def stock_table():
    doc = open(os.path.join(ROOT, "docs", "eink-driver.md")).read()
    row = next(line for line in doc.splitlines() if line.startswith("| ICN6211 init"))
    cell = row.split("|")[2]
    pairs = []
    for m in re.finditer(r"(0x[0-9a-f]{2})=(0x[0-9a-f]{2})|0x23\.\.0x29 = ([\d,]+)|\((\d+)/(\d+)\)", cell):
        if m.group(1):
            pairs.append((int(m.group(1), 16), int(m.group(2), 16)))
        elif m.group(3):
            for i, v in enumerate(m.group(3).split(",")):
                pairs.append((0x23 + i, int(v)))
    # "0x20=0xb0 0x21=0x41 0x22=0x41 (432/1089)": the parenthesis is only a note
    return pairs


def dts_table():
    dts = open(os.path.join(ROOT, "mainline", "dts", "mt6765-bigme-b6.dts")).read()
    m = re.search(r"chipone,init-table = /bits/ 8 <([^>]*)>;", dts)
    assert m, "no chipone,init-table"
    vals = [int(v, 16) for v in m.group(1).split()]
    assert len(vals) % 2 == 0
    return list(zip(vals[0::2], vals[1::2])), dts


def main():
    stock = stock_table()
    dts, text = dts_table()
    ok = True
    if len(stock) != 24:
        print("FAIL stock table parse: %d pairs" % len(stock))
        ok = False
    if dts != stock:
        print("FAIL DTS table differs from stock:")
        for i in range(max(len(dts), len(stock))):
            a = dts[i] if i < len(dts) else None
            b = stock[i] if i < len(stock) else None
            if a != b:
                print("  #%d dts %s stock %s" % (i, a, b))
        ok = False
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
    if "ti,tps65185" in code:
        print("FAIL board DTS uses the upstream TPS65185 driver")
        ok = False
    m = re.search(r"@68\s*\{([^}]*)\}", code)
    if m and 'compatible = "bigme,b6-tps65185"' not in m.group(1):
        print("FAIL node at 0x68 is not the own B6 driver")
        ok = False
    cfg = open(os.path.join(ROOT, "mainline", "b6.config")).read()
    if re.search(r"^CONFIG_B6_EPD_PMIC_POWER=y", cfg, re.M) or "# CONFIG_B6_EPD_PMIC_POWER is not set" not in cfg:
        print("FAIL rails-on interface (CONFIG_B6_EPD_PMIC_POWER) not explicitly off")
        ok = False
    print("icn6211 table self-test %s (%d pairs)" % ("OK" if ok else "FAILED", len(dts)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
