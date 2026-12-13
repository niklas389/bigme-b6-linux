#!/usr/bin/env python3
"""Static self-test for kmod/b6idxsnap/b6idxsnap.c: the module must stay read-only towards the e-ink driver and the
hardware (no MMIO, I2C, GPIO, regulator, clock or regmap access; no writes through the driver/job pointers), check
every pointer and bound every copy, and keep the snapshot format tools/eink_stock.py read_snaps parses. A kernel
module cannot run on the host; kmod/build.sh checks the build."""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import eink_stock as E  # noqa: E402

SRC = os.path.join(HERE, "..", "..", "kmod", "b6idxsnap", "b6idxsnap.c")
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
check("no call into the e-ink driver", not re.search(r"\b(set_\w+|eink_\w+|sw_\w+)\s*\(", code))
check("no store through drv / job / jd", not re.search(r"\*\s*\([^)]*\)\s*\(?(drv|job|jd)\b[^;=]*\)?\s*=[^=]", code)
      and not re.search(r"\b(drv|job|jd)\s*\[[^]]*\]\s*=[^=]", code))
check("only a kretprobe on sw_calc_index", re.findall(r'symbol_name\s*=\s*"(\w+)"', code) == ["sw_calc_index"]
      and "register_kretprobe" in code and "register_kprobe(" not in code)
check("pointers checked before use", code.count("ok_ptr(") >= 4 and "is_vmalloc_addr(p) || virt_addr_valid(p)" in code)
check("copies bounded (pixel count, per-part maximum, buffer size)",
      "pix > MAX_PIX" in code and "h.size[i] > part_max[i]" in code and "used + need >" in code)
check("snaps read-only, ctl root-only", 'debugfs_create_file("snaps", 0400' in code
      and 'debugfs_create_file("ctl", 0600' in code)
check("header = magic + 16 u32 (68 bytes), as read_snaps", "B6IX" in code and "68-byte" in s
      and E.SNAP_PARTS == ("idx", "last", "new", "s16", "s4"))
hdr = re.search(r"struct hdr \{(.*?)\};", code, re.S).group(1)
fields = re.findall(r"\b(?:u32|char)\s+([^;]+);", hdr)
n32 = sum(len(f.split(",")) if "[" not in f else int(re.search(r"\[(\w+)\]", f).group(1).replace("NPART", "5"))
          for f in fields if not f.startswith("magic"))
check("struct hdr has 16 u32 after the magic", n32 == 16)
sys.exit(1 if fails else 0)
