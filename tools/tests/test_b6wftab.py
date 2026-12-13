#!/usr/bin/env python3
"""Static self-test for kmod/b6wftab/b6wftab.c: the module must stay read-only (no register, I2C, GPIO, regulator or
clock access; no writes into the e-ink driver). A kernel module cannot run on the host; kmod/build.sh checks the
build."""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kmod", "b6wftab", "b6wftab.c")
s = open(SRC).read()
code = re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
fails = 0


def check(name, cond):
    global fails
    print(("ok   " if cond else "FAIL ") + name)
    fails += not cond


check("no MMIO access", not re.search(r"\b(readl|writel\w*|ioread\d*|iowrite\d*|ioremap\w*|__raw_\w+)\s*\(", code))
check("no i2c / gpio / pinctrl / regulator / clk / regmap calls",
      not re.search(r"\b(i2c_\w+|gpiod?_\w+|pinctrl_\w+|regulator_\w+|clk_\w+|regmap_\w+)\s*\(", code))
check("no driver setter or debugfs write of the e-ink driver", not re.search(r"\bset_\w+\s*\(|eink_debug", code))
check("calls only the driver's two getters", set(re.findall(r'lookup\("(\w+)"\)', code)) ==
      {"get_mode_virt_address", "get_mode_data_size"})
check("pointer and size checked before the copy", "is_vmalloc_addr(p.virt) || virt_addr_valid(p.virt)" in code
      and "n > MAX_BLOCK" in code)
check("debugfs file read-only", 'debugfs_create_blob("tables", 0400' in code)
sys.exit(1 if fails else 0)
