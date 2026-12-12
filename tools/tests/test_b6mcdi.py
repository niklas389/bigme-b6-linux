#!/usr/bin/env python3
"""Static self-test for kmod/b6mcdi/b6mcdi.c: read-only (no writel/SMC), only the four always-on blocks."""
import os
import re

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kmod", "b6mcdi", "b6mcdi.c")


def main():
    src = open(SRC).read()
    code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    for bad in ("writel", "iowrite", "__raw_write", "smc", "mt_secure_call", "sspm_mbox_write", "regmap"):
        assert bad not in code.lower(), bad
    blks = re.findall(r'\{ "(\w+)", (0x[0-9a-f]+), ([^}]+) \}', code)
    assert [(n, a) for n, a, _ in blks] == [("sspm_mbox3", "0x10480000"), ("spm", "0x10006000"),
                                            ("mcucfg", "0x10200000"), ("dvfsrc", "0x10012000"),
                                            ("sspm_mbox0", "0x10450000"), ("sspm_mbox0_ctrl", "0x10451000"),
                                            ("sspm_mbox2", "0x10470000"), ("sspm_mbox2_ctrl", "0x10471000")], blks
    assert [l.strip() for _, _, l in blks] == ["18 * 4", "0x800", "0xc00", "0x700", "32 * 4", "8", "32 * 4", "8"]
    assert code.count("readl(") == 2 and code.count("ioremap(") == 1
    assert code.count('0400, dir') == 2 and not re.search(r'\b0[26]00, dir', code)
    print("b6mcdi self-test OK")


if __name__ == "__main__":
    main()
