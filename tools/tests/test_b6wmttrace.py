#!/usr/bin/env python3
"""Static self-test for kmod/b6wmttrace (docs/wifi-mainline.md W2): the module only observes.
- no device access: no MMIO, regmap, PMIC, regulator, clock or BTIF calls of its own (only kprobes on them);
- buffers copied only with probe_kernel_read;
- probes on functions every driver calls (PMIC, regulator, clock) record only while armed;
- every probe is a pre-handler (no post/fault handlers that could change execution)."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    src = open(os.path.join(REPO, "kmod", "b6wmttrace", "b6wmttrace.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    code_nostr = re.sub(r'"[^"\n]*"', '""', code)
    for bad in ("writel", "readl", "iowrite", "ioread", "ioremap", "regmap_", "pwrap_", "regulator_",
                "clk_prepare", "clk_unprepare", "clk_enable", "clk_buf_ctrl", "mtk_wcn_", "pmic_", "memcpy",
                "copy_to_user", "post_handler", "fault_handler", "regs->regs[0] =", "regs->pc", "instruction_pointer_set"):
        assert bad not in code_nostr, bad
    assert "probe_kernel_read(e->data, buf" in code
    probes = re.findall(r'\{ \.symbol_name = "(\w+)", \.pre_handler = (\w+) \}', code)
    assert len(probes) == 12, probes
    gated = {"regmap_write", "regmap_update_bits_base", "regulator_enable", "regulator_disable", "regulator_set_voltage",
             "clk_prepare", "clk_unprepare"}
    for sym, h in probes:
        body = code[code.index("static int %s(" % h):]
        body = body[:body.index("\n}\n")]
        assert ("READ_ONCE(armed)" in body) == (sym in gated), (sym, h)
        assert "return 0;" in body
    # filtered types are those after E_CPSET in the enum
    enum = re.search(r"enum \{ ([^}]*) \}", code).group(1).replace(" ", "").split(",")
    assert enum.index("E_CPSET") < min(enum.index(x) for x in ("E_RW", "E_RMW", "E_REGEN", "E_REGV", "E_CLK"))
    assert "e->type <= E_CPSET || e->type == E_NOTE" in code
    assert "type > E_CPSET && type != E_NOTE && !in_ranges(e->fr)" in code   # filtered at record time too
    print("b6wmttrace self-test OK")


if __name__ == "__main__":
    main()
