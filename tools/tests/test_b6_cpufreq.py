#!/usr/bin/env python3
"""Static self-test for mainline/drivers/b6-cpufreq.c (SSPM hybrid CPU DVFS, docs/power-mainline.md).

Checks the OPP table (against the stock Image at work/boot/Image when present), the CSRAM/mailbox constants
taken from the stock sources and V1 read-backs, the start guard and the build wiring (patch 0023, DT, config).
"""
import os
import re
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(REPO, "mainline/drivers/b6-cpufreq.c")
IMAGE = os.path.join(REPO, "work/boot/Image")
IMAGE_TBL = 0x1828da8


def table(code):
    rows = re.findall(r"\{\s*(\d+), (0x[0-9a-f]+), (\d), (\d) \}", code)
    return [(int(a), int(b, 16), int(c), int(d)) for a, b, c, d in rows]


def main():
    code = open(SRC).read()
    t = table(code)
    assert len(t) == 48, len(t)
    for d in range(3):
        mhz = [r[0] for r in t[d * 16:(d + 1) * 16]]
        assert mhz == sorted(mhz, reverse=True), (d, mhz)          # index 0 = fastest
        for r in t[d * 16:(d + 1) * 16]:
            mv = 518.75 + 6.25 * r[1]
            assert 600 <= mv <= 1200, r                              # stock MIN/MAX VPROC of this bin
            assert r[2] in (1, 2, 4) and r[3] in (1, 2), r
    assert t[0][0] == 2200 and t[16][0] == 1600 and t[32][0] == 1048   # V1 /proc/cpufreq tops
    assert t[15][0] == 900 and t[31][0] == 400 and t[47][0] == 300
    # default top OPP 8: 850 mV signoff on both clusters
    assert re.search(r"#define B6CF_TOP_DEFAULT\s+8\b", code)
    assert t[8] == (1750, 0x35, 1, 1) and t[24] == (1050, 0x35, 2, 1)
    if os.path.exists(IMAGE):
        d = open(IMAGE, "rb").read()
        img = [struct.unpack("<4I", d[IMAGE_TBL + 16 * k:IMAGE_TBL + 16 * k + 16]) for k in range(48)]
        assert [tuple(r) for r in img] == t, "table differs from the stock Image"
    # CSRAM layout (stock mtk_cpufreq_hybrid.c; V1 /proc/cpuhvfs/dbg_repo)
    for name, val in [("CS_TBL_S", "0x0010"), ("CS_TBL_E", "0x0250"), ("CS_DATA_S", "0x02a0"),
                      ("CS_SIZE", "0x1400"), ("CS_SCHED_DIS", "0x02bc"), ("CS_PPM_LIMIT", "0x0320"),
                      ("CS_CUR_VPROC", "0x032c"), ("CS_CUR_FREQ", "0x0354"), ("CS_REQ", "0x037c"),
                      ("CS_GUARD0", "0x55aa55aa"), ("CS_GUARD1", "0xaa55aa55"), ("CS_DOMAIN_WORDS", "36"),
                      ("MBOX_SLOT_DVFS", "3"), ("MBOX_IN_IRQ", "0x0"), ("MBOX_OUT_IRQ", "0x4")]:
        assert re.search(r"#define %s\s+%s\b" % (name, re.escape(val)), code), name
    assert re.search(r"#define MBOX_BIT_DVFS\s+BIT\(1\)", code)
    assert "IPI_INIT_PTBL = 0, IPI_INIT = 1, IPI_CLUSTER_ON_OFF = 2" in code
    # V1 CSRAM: cluster 0 starts at word 4, cluster 1 at word 40, CCI at 76; terminator after 32 words
    assert 0x10 // 4 + 1 * 36 == 40 and 0x10 // 4 + 2 * 36 == 76
    # stock order: table, INIT_PTBL, INIT, sched-assist off, then cpufreq registration
    start = code[code.index("static int b6cf_start("):]
    order = [start.index(s) for s in ("b6cf_csram_init(c)", "IPI_INIT_PTBL", "IPI_INIT,", "CS_SCHED_DIS",
                                      "cpufreq_register_driver")]
    assert order == sorted(order), order
    # only on the speed bin the table belongs to, checked before anything is written
    assert start.index("b6cf_check_bin()") < start.index("b6cf_csram_init(c)")
    assert re.search(r"#define B6CF_SPEED_BIN\s+0x24\b", code)
    cb = code[code.index("int b6cf_check_bin(void)"):]
    cb = cb[:cb.index("\n}\n")]
    assert 'nvmem_cell_read_u32(b6cf->dev, "speed-bin", &bin)' in cb and "bin != B6CF_SPEED_BIN" in cb
    eem = open(os.path.join(REPO, "mainline/drivers/b6-eem.c")).read()
    es = eem[eem.index("static int b6eem_start("):]
    assert es.index("b6cf_check_bin()") < es.index("mutex_lock(")
    # requests outside [top, 15] are refused; nothing touches PLLs or regulators
    assert "if (opp < c->top || opp >= B6CF_NR_OPP)" in code
    # compact table without invalid entries (cpufreq_cooling indexes it by cooling state)
    assert "CPUFREQ_ENTRY_INVALID" not in code.replace("no CPUFREQ_ENTRY_INVALID", "")
    assert "c->ftbl[cl][i].driver_data = top + i;" in code
    assert "CPUFREQ_IS_COOLING_DEV" in code
    for bad in ("regulator_", "clk_set", "clk_get", "arm_smccc", "apmixed"):
        assert bad not in code, bad
    # per-chip voltages: only before start, stock EEM cap (signoff + 10 steps), 600 mV floor, monotonic, L/LL only
    assert "#define B6CF_PMIC_EEM_CAP\t10" in code and "#define B6CF_PMIC_MIN\t\t13" in code
    assert "#define B6CF_PMIC_MAX\t\t0x6d" in code
    w = code[code.index("static ssize_t b6cf_volt_write"):]
    w = w[:w.index("\n}\n")]
    for s_ in ("i = b6cf_volt_bad(cl, v);", "return -ERANGE;", "if (c->started) {", "ret = -EBUSY;", '"LL"',
               "n != 1 + B6CF_NR_OPP"):
        assert s_ in w, s_
    # one rule set for the static table and for the tracking driver's updates (b6cf_update_volt)
    vb = code[code.index("static int b6cf_volt_bad("):code.index("bool b6cf_started(")]
    for s_ in ("v[i] > b6cf_tbl[cl][i].pmic + B6CF_PMIC_EEM_CAP", "v[i] < B6CF_PMIC_MIN", "v[i] > B6CF_PMIC_MAX",
               "(i && v[i] > v[i - 1])"):
        assert s_ in vb, s_
    up = code[code.index("int b6cf_update_volt("):]
    up = up[:up.index("\n}\n")]
    assert up.index("b6cf_volt_bad(cluster, v)") < up.index("c->pmic[cluster][i] = v[i];") < up.index("writel(")
    assert "if (c->started) {" in up and "writel(1, c->csram + CS_EEM + 4 * cluster);" in up
    assert "u32 pmic = d < B6CF_CLUSTERS ? c->pmic[d][i] : o->pmic;" in code   # CCI keeps signoff
    assert "c->pmic[i][j] = b6cf_tbl[i][j].pmic;" in code                      # default = signoff
    # mailbox 2 notices are cleared (write 1 to clear)
    assert "writel(v, c->mbox2_ctrl + MBOX_OUT_IRQ)" in code
    # wiring
    patch = open(os.path.join(REPO, "mainline/patches/0023-cpufreq-b6-cpufreq-kconfig.patch")).read()
    assert "+config ARM_B6_CPUFREQ" in patch and "+obj-$(CONFIG_ARM_B6_CPUFREQ)\t\t+= b6-cpufreq.o" in patch
    assert "CONFIG_ARM_B6_CPUFREQ=y" in open(os.path.join(REPO, "mainline/b6.config")).read()
    assert ('cp "$REPO/mainline/drivers/b6-cpufreq.c" "$REPO/mainline/drivers/b6-cpufreq.h" "$KSRC/drivers/cpufreq/"'
            in open(os.path.join(REPO, "mainline/build.sh")).read())
    dts = open(os.path.join(REPO, "mainline/dts/mt6765.dtsi")).read()
    node = dts[dts.index("sspm-dvfs@110c00"):]
    node = node[:node.index("};")]
    assert 'compatible = "b6,mt6765-sspm-dvfs"' in node
    assert "nvmem-cells = <&cpu_segment>;" in node and 'nvmem-cell-names = "speed-bin";' in node
    assert "<0 0x00110c00 0 0x1400>, <0 0x10450000 0 0x100>, <0 0x10451000 0 0x8>" in node
    assert "<0 0x10471000 0 0x8>" in node and "GIC_SPI 207 IRQ_TYPE_LEVEL_HIGH" in node
    assert 'reg-names = "csram", "mbox0", "mbox0_ctrl", "mbox2_ctrl"' in node
    # CPU capacities as the stock DT: the scheduler must know that cpu0-3 (2.2 GHz) are faster than cpu4-7 (1.6 GHz)
    caps = re.findall(r"cpu(\d): cpu@[0-9a-f]+ \{[^}]*?capacity-dmips-mhz = <(\d+)>;", dts)
    assert caps == [(str(i), "1024" if i < 4 else "801") for i in range(8)], caps
    # energy model (energy-aware scheduling): stock's dynamic-power-coefficient in the DT, P = C * V^2 * f in the
    # driver from its own table, registered through cpufreq's register_em
    coef = re.findall(r"cpu(\d): cpu@[0-9a-f]+ \{[^}]*?dynamic-power-coefficient = <(\d+)>;", dts)
    assert coef == [(str(i), "275" if i < 4 else "85") for i in range(8)], coef
    drv = open(os.path.join(REPO, "mainline/drivers/b6-cpufreq.c")).read()
    assert ".register_em\t= b6cf_register_em," in drv and "#include <linux/energy_model.h>" in drv
    em = drv[drv.index("static int b6cf_active_power("):drv.index("static struct cpufreq_driver b6cf_driver")]
    assert 'of_property_read_u32(dev->of_node, "dynamic-power-coefficient", &coeff)' in em
    assert "mv = (518750 + 6250 * c->pmic[cl][i]) / 1000;" in em and "p = (u64)coeff * mv * mv * b6cf_tbl[cl][i].mhz;" in em
    assert "*uw = div_u64(p, 1000000);" in em and "for (i = B6CF_NR_OPP - 1; i > (int)c->top; i--)" in em
    assert "em_dev_register_perf_domain(dev, B6CF_NR_OPP - b6cf->top, &cb, policy->cpus, true);" in em
    # the formula on the signoff table: plausible powers, rising with the OPP, below the kernel's limit
    rows = re.findall(r"\{\s*(\d+), 0x([0-9a-f]+), \d, \d \}", drv[drv.index("static const struct b6cf_opp b6cf_tbl"):])
    assert len(rows) == 48, len(rows)
    for cl, c in ((0, 275), (1, 85)):
        pw = [c * ((518750 + 6250 * int(st, 16)) // 1000) ** 2 * int(mhz) // 1000000 for mhz, st in rows[16 * cl:16 * cl + 16]]
        assert pw == sorted(pw, reverse=True) and 10000 < pw[-1] < pw[0] < 64000000, pw
    print("b6_cpufreq self-test OK" + ("" if os.path.exists(IMAGE) else " (no work/boot/Image: table not compared)"))


if __name__ == "__main__":
    sys.exit(main())
