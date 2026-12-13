#!/usr/bin/env python3
"""Static self-test for kmod/b6pathtrace/b6pathtrace.c: the module must stay read-only (no register, I2C, GPIO, regulator or
clock access; no writes into the e-ink driver). A kernel module cannot run on the host; kmod/build.sh checks the
build."""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kmod", "b6pathtrace", "b6pathtrace.c")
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
names = re.findall(r'^\t"(\w+)",?$', code, re.M)
check("probe list present (%d functions)" % len(names), len(names) > 100)
check("no probe on __arm_smccc_smc or PMIC/panel functions",
      not [n for n in names if re.search(r"smccc|papyrus|tps65185|pmic|i2c|write_rdma|power", n)])
check("handler only reads registers and returns 0",
      re.search(r"static int pre\(.*?\n\}", code, re.S) is not None
      and "r->regs[0]" in code and "return 0;\n}" in re.search(r"static int pre\(.*?\n\}", code, re.S).group(0)
      and not re.search(r"r->regs\[\d\]\s*=", code))
check("per-update log cap", "PER_UPDATE" in code)
sys.exit(1 if fails else 0)
