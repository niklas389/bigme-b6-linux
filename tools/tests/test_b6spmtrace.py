#!/usr/bin/env python3
"""Static self-test for kmod/b6spmtrace/b6spmtrace.c: read-only trace of the stock SPM suspend (V1).

Checks: no register writes and no SMC, no probe on __arm_smccc_smc (4.19 arm64 kprobes single-step in hardware;
the PSCI CPU_SUSPEND SMC runs inside cpu_suspend with debug exceptions masked), only the SPM_SUSPEND IPI is
recorded, timestamps safe while timekeeping is suspended, only the three known blocks are mapped.
"""
import os
import re

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "kmod", "b6spmtrace", "b6spmtrace.c")


def main():
    src = open(SRC).read()
    code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    for bad in ("writel", "iowrite", "__raw_write", "arm_smccc", "mt_secure_call", "regmap"):
        assert bad not in code, bad
    probes = re.findall(r'\{ \.symbol_name = "(\w+)", \.pre_handler = (\w+) \}', code)
    assert [p for p, _ in probes] == ["sspm_ipi_send_sync", "spm_go_to_sleep", "mtk_spm_irq_backup",
                                      "mtk_enter_idle_state", "arm_cpuidle_suspend", "psci_cpu_suspend_enter",
                                      "__spm_get_wakeup_status"], probes
    # IPI_ID_SPM_SUSPEND = 6 (stock sspm_ipi_pin.h), at most 16 words copied with probe_kernel_read
    assert "if (X(0) == 6)" in code and "min_t(u64, X(3), 16) * 4, true" in code
    assert "probe_kernel_read(e->data, buf, len)" in code
    assert "ktime_get_mono_fast_ns()" in code and "ktime_get_ns" not in code
    maps = re.findall(r"ioremap\(([^,]+), ([^)]+)\)", code)
    assert maps == [("TOPRGU_BASE", "4 * TOPRGU_WORDS"), ("0x10460000", "0x40"), ("0x10461000", "0x8")], maps
    assert "#define TOPRGU_BASE\t0x10007000" in code and "#define TOPRGU_WORDS\t16" in code
    assert code.count("0400, dir") == 2 and code.count("0600, dir") == 1	# events, regs read-only; ctl
    assert open(os.path.join(os.path.dirname(SRC), "Kbuild")).read().strip() == "obj-m := b6spmtrace.o"
    print("b6spmtrace self-test OK")


if __name__ == "__main__":
    main()
