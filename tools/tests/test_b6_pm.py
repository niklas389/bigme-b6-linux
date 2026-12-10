#!/usr/bin/env python3
"""Static self-test for mainline/drivers/b6-pm.c (SPM/MCDI bring-up, docs/power-mainline.md).

1. Allowlist: exactly two SiP calls (SPM_FIRMWARE_STATUS 0xC2000221, SPM_ARGS 0xC200022A), one arm_smccc_smc site.
2. SPM_ARGS only with SPMFW_IDX (0) and an index bounded to the four stock variants.
3. P2 clock off: only allowlisted PLLs (MFGPLL, MMPLL).
4. debugfs root-only (0600); Kconfig/Makefile entries (patch 0021), build.sh copies the driver, b6.config enables it."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    src = open(os.path.join(REPO, "mainline", "drivers", "b6-pm.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    assert sorted(set(re.findall(r"0x[0-9A-Fa-f]{8}", code))) == ["0xC2000221", "0xC200022A"], code
    assert code.count("arm_smccc_smc(") == 1
    calls = re.findall(r"b6pm_smc\((B6_SIP_[A-Z_]+), ([^,]+),", code)
    assert sorted(calls) == [("B6_SIP_SPM_ARGS", "B6_SPM_ARGS_SPMFW_IDX"), ("B6_SIP_SPM_FIRMWARE_STATUS", "0")], calls
    assert "#define B6_SPM_ARGS_SPMFW_IDX\t\t0" in src and "#define B6_SPMFW_IDX_MAX\t\t3" in src
    assert "idx > B6_SPMFW_IDX_MAX" in code and 'strncmp(cmd, "spmfw ", 6)' in code
    assert re.search(r'debugfs_create_file\("spm", 0600,', code)
    # P2: clock off only for the allowlisted, unused PLLs
    assert 'b6pm_clk_allow[] = { "mfgpll", "mmpll" };' in code
    assert code.count("__clk_lookup(") == 2 and "__clk_lookup(b6pm_clk_allow[i])" in code
    assert re.search(r'debugfs_create_file\("clkoff", 0600,', code)
    patch = open(os.path.join(REPO, "mainline", "patches", "0021-misc-b6-pm-kconfig.patch")).read()
    assert "+config B6_PM" in patch and "+obj-$(CONFIG_B6_PM)\t\t+= b6-pm.o" in patch
    assert 'cp "$REPO/mainline/drivers/b6-pm.c" "$KSRC/drivers/misc/"' in open(os.path.join(REPO, "mainline", "build.sh")).read()
    assert "CONFIG_B6_PM=y" in open(os.path.join(REPO, "mainline", "b6.config")).read().splitlines()
    print("b6-pm self-test OK")


if __name__ == "__main__":
    main()
