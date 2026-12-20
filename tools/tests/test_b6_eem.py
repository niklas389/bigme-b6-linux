#!/usr/bin/env python3
"""Static self-test for mainline/drivers/b6-eem.c (CPU voltage tracking with the EEM block,
docs/power-mainline.md "Live voltage tracking").

Checks the register offsets and constants against the stock sources (work/src/moto, when present), the
frequency percentages against the lists V1 printed, the guards that keep the voltages safe (dry run by default,
start conditions, limits in b6-cpufreq, fallbacks), the interface to b6-cpufreq and the build wiring (patch 0023,
build.sh, DT). No per-chip data in here.
"""
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(REPO, "mainline/drivers/b6-eem.c")
STOCK = os.path.join(REPO, "work/src/moto/kernel-mtk-mt6765/drivers/misc/mediatek/base/power/eem_v2/mt6765/inc")
# the frequency percentages V1 printed for its low banks (/proc/eem/EEM_DET_{L,2L}/eem_status; from the OPP table)
V1_PCT = {"L": [126, 122, 119, 116, 113, 110, 107, 104, 100, 93, 85, 78, 70, 62, 56, 52],
          "LL": [153, 145, 138, 131, 125, 119, 113, 107, 100, 91, 81, 71, 62, 52, 48, 39]}
REGS = {"DESCHAR": "EEM_DESCHAR", "TEMPCHAR": "EEM_TEMPCHAR", "DETCHAR": "EEM_DETCHAR", "DCCONFIG": "EEM_DCCONFIG",
        "AGECONFIG": "EEM_AGECONFIG", "FREQPCT30": "EEM_FREQPCT30", "FREQPCT74": "EEM_FREQPCT74",
        "LIMITVALS": "EEM_LIMITVALS", "VBOOT": "EEM_VBOOT", "DETWINDOW": "EEM_DETWINDOW", "CONFIG": "EEMCONFIG",
        "TSCALCS": "EEM_TSCALCS", "RUNCONFIG": "EEM_RUNCONFIG", "EN": "EEMEN", "INIT2VALS": "EEM_INIT2VALS",
        "DCVALUES": "EEM_DCVALUES", "AGEVALUES": "EEM_AGEVALUES", "VOP30": "EEM_VOP30", "VOP74": "EEM_VOP74",
        "TEMP": "TEMP", "INTSTS": "EEMINTSTS", "INTEN": "EEMINTEN", "CHKSHIFT": "EEM_CHKSHIFT",
        "CTL0": "EEM_CTL0", "CORESEL": "EEMCORESEL", "ODINTST": "EEMODINTST"}
CONSTS = {"VBOOT_VAL": "VBOOT_VAL", "VMAX_VAL": "VMAX_VAL", "VMIN_VAL": "VMIN_VAL", "VCO_VAL": "VCO_VAL",
          "DVTFIXED_VAL": "DVTFIXED_VAL", "DVTFIXED_M_VAL": "DVTFIXED_M_VAL", "DTHI_VAL": "DTHI_VAL",
          "DTLO_VAL": "DTLO_VAL", "DETMAX_VAL": "DETMAX_VAL", "DETWINDOW_VAL": "DETWINDOW_VAL",
          "AGECONFIG_VAL": "AGECONFIG_VAL", "DCCONFIG_VAL": "DCCONFIG_VAL", "CORESEL_VAL": "CORESEL_VAL",
          "CORESEL_INIT2_VAL": "CORESEL_INIT2_VAL", "INVERT_TEMP": "INVERT_TEMP_VAL",
          "OVER_INV_TEMP": "OVER_INV_TEM_VAL"}


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def define(code, name):
    m = re.search(r"(?m)^#define %s\s+\(?(?:EEM_BASEADDR \+ )?(0x[0-9a-fA-F]+|\d+)\)?" % re.escape(name), code)
    assert m, name
    return int(m.group(1), 0)


def main():
    c = open(SRC).read()
    n = 0
    # registers of the block: inside the thermal controller's page, above the thermal driver's registers
    for k in REGS:
        v = define(c, "EEM_" + k)
        assert 0xc00 <= v <= 0xf08 and v % 4 == 0, (k, hex(v))
    assert define(c, "EEM_CORESEL") == 0xf00 and define(c, "EEM_ODINTST") == 0xf08
    n += 1
    if os.path.isdir(STOCK):   # offsets and constants as the stock headers
        sh = open(os.path.join(STOCK, "mtk_defeem.h")).read()
        sc = open(os.path.join(STOCK, "mtk_eem_config.h")).read()
        for k, s in REGS.items():
            assert define(c, "EEM_" + k) == define(sh, s), (k, s)
        for k, s in CONSTS.items():
            assert define(c, k) == define(sc, s), (k, s)
        for name, val in (("EEM_CTL0_L", 0x1), ("EEM_CTL0_2L", 0x10001)):
            assert define(sc, name) == val, name
        assert define(sc, "EEM_V_BASE") == 50000 and define(sc, "CPU_PMIC_BASE_6357") == 51875
        assert define(sc, "EEM_STEP") == 625 == define(sc, "CPU_PMIC_STEP")
        sm = open(os.path.join(os.path.dirname(STOCK), "mtk_eem.c")).read()
        assert define(c, "MARGIN_ADD_OFF") == define(sm, "MARGIN_ADD_OFF") == 10
        n += 1
    else:
        print("note: no stock sources at work/src/moto (tools/vendor_src.sh): header comparison skipped")
    # EEM step n = 500 mV + 6.25 mV * n, PMIC step = 518.75 mV + 6.25 mV * n: 3 steps apart; VBOOT = 800 mV
    assert define(c, "EEM_TO_PMIC") == 3 and 50000 + 625 * define(c, "VBOOT_VAL") == 80000
    h = rd("mainline", "drivers", "b6-cpufreq.h")
    assert "#define B6CF_EEM_STEP_UV(s)	(518750 + 6250 * (s))" in h and "#define B6CF_EEM_NR_OPP		16" in h
    n += 1
    # the four banks of stock's two-line layout (ENABLE_LOO); the CCI bank (2) has no detector
    dets = re.findall(r'\[DET_(\w+)\]\s+= \{ "(\w+)",\s+(\d), (\d), DET_(\w+),\s+(true|false),\s+(\d+), (0x[0-9a-f]+), (\w+) \}', c)
    assert [(d[0], d[1], int(d[2]), int(d[3]), d[4], d[5], int(d[6]), int(d[7], 16), d[8]) for d in dets] == [
        ("L", "L", 0, 0, "L", "false", 1750000, 0x1, "DVTFIXED_M_VAL"),
        ("2L", "LL", 1, 1, "2L", "false", 1050000, 0x10001, "DVTFIXED_M_VAL"),
        ("L_HI", "L_HI", 3, 0, "L", "true", 2301000, 0x1, "DVTFIXED_VAL"),
        ("2L_HI", "LL_HI", 4, 1, "2L", "true", 1800000, 0x10001, "DVTFIXED_VAL")], dets
    n += 1
    # frequency percentages: stock PERCENT() rounds up; with b6-cpufreq's table they give V1's lists
    assert "DIV_ROUND_UP(b6cf_opp_mhz(d->cluster, j) * 100000U, d->max_khz)" in c
    rows = re.findall(r"\{\s*(\d+), (0x[0-9a-f]+), (\d), (\d) \}", rd("mainline", "drivers", "b6-cpufreq.c"))
    mhz = [int(r[0]) for r in rows]
    assert len(mhz) == 48
    for cl, (name, mx) in enumerate((("L", 1750000), ("LL", 1050000))):
        pct = [-(-m * 100000 // mx) for m in mhz[cl * 16:cl * 16 + 16]]
        assert pct == V1_PCT[name], (name, pct)
        assert max(pct) <= 255 and max(-(-m * 100000 // hi) for m in mhz[cl * 16:cl * 16 + 16]
                                       for hi in ((2301000, 1800000)[cl],)) <= 100
    n += 1
    # set_phase: a low bank programs the percentages of OPP 8-15, a high bank those of OPP 0-7; same for VOP
    assert "const u8 *f = d->freq + (d->hi ? 0 : NR_OPP / 2);" in c
    assert "u8 *v = d->volt + (d->hi ? 0 : NR_OPP / 2);" in c
    for s in ("wr(e, EEM_DESCHAR, (u32)d->bdes << 8 | d->mdes);",
              "wr(e, EEM_TEMPCHAR, VCO_VAL << 16 | (u32)d->mtdes << 8 | d->dvtfixed);",
              "wr(e, EEM_LIMITVALS, VMAX_VAL << 24 | VMIN_VAL << 16 | DTHI_VAL << 8 | DTLO_VAL);",
              "wr(e, EEM_INTEN, 0x00005f01);", "wr(e, EEM_EN, 0x1);", "wr(e, EEM_EN, 0x5);",
              "wr(e, EEM_INTEN, 0x00ff0000);", "wr(e, EEM_EN, 0x2);", "wr(e, EEM_CHKSHIFT, 0x77);"):
        assert s in c, s
    assert c.count("b6eem_set_phase(e, &e->det[DET_L], 1);") == 1 and "b6eem_set_phase(e, &e->det[i], 5);" in c
    n += 1
    # INIT01 only in the boot state: no DVFS, VPROC at VBOOT; forced PWM set and cleared again; timeouts
    i01 = c[c.index("static int b6eem_init01("):c.index("static int b6eem_start(")]
    assert i01.index("b6cf_started()") < i01.index("MT6357_BUCK_VPROC_DBG0") < i01.index("b6eem_set_phase")
    assert "(vosel & 0x7f) != VBOOT_VAL - EEM_TO_PMIC" in i01
    assert i01.count("regmap_update_bits(e->pmic, MT6357_VCORE_VPROC_ANA_CON0, MT6357_VPROC_FPWM") == 2
    assert i01.index("MT6357_VPROC_FPWM, MT6357_VPROC_FPWM);") < i01.index("wait_event_timeout") < \
        i01.index("MT6357_VPROC_FPWM, 0);")
    assert "cpu_latency_qos_add_request(&qos, 0);" in i01 and "cpu_latency_qos_remove_request(&qos);" in i01
    assert define(c, "MT6357_BUCK_VPROC_DBG0") == 0x14a2 and define(c, "MT6357_VCORE_VPROC_ANA_CON0") == 0x170e
    assert c.count("regmap_update_bits") == 2 and "regmap_write" not in c   # nothing else written on the PMIC
    n += 1
    # voltages: dry run unless asked, both halves needed, clamps, signoff cap, INIT02 table when cold or unknown
    sv = c[c.index("static void b6eem_set_volt("):c.index("static void b6eem_fail(")]
    assert "e->apply = " not in c.replace("e->apply = v;", "") and "devm_kzalloc(dev, sizeof(*e)" in c
    assert sv.index("if (!d->both)") < sv.index("b6cf_update_volt(d->cluster, p)")
    assert "if (!e->apply || e->suspended)\n		return;" in sv
    assert "b6eem_pmic_clamp(b6cf_signoff_step(d->cluster, i) + MARGIN_ADD_OFF)" in sv
    assert "return clamp(step, VMIN_VAL - EEM_TO_PMIC, VMAX_VAL - EEM_TO_PMIC);" in c
    assert "if (!e->tz || thermal_zone_get_temp(e->tz, &temp)) {" in sv and "if (temp <= INVERT_TEMP)" in sv
    assert "else if (d->inv && temp > OVER_INV_TEMP)" in sv and "memcpy(d->volt, d->volt_init2, NR_OPP);" in sv
    assert 'sscanf(buf, "margin %u", &v) == 1 && v <= MARGIN_ADD_OFF' in c
    n += 1
    # model of the step rule: never below the 600 mV step, never above signoff + 10, falling with the OPP index
    def steps(volt, signoff, hi, margin=0):
        p = []
        for i in range(16):
            v = min(max(13, min(97, volt[i] - 3 + margin)), max(13, min(97, signoff[i] + 10)))
            p.append(v)
            if i and p[i] > p[i - 1]:
                if hi:
                    p[i] = p[i - 1]
                else:
                    p[i - 1] = p[i]
                    if i > 1 and p[i] > p[i - 2]:
                        p[i - 2] = p[i]
        return p
    so = [int(r[1], 16) for r in rows[:16]]
    for volt in ([80 - 4 * i for i in range(16)], [200] * 16, [0] * 16, [60] * 8 + [70] * 8, list(range(40, 56))):
        for hi in (False, True):
            for m in (0, 2, 10):
                p = steps(volt, so, hi, m)
                assert all(13 <= p[i] <= min(97, so[i] + 10) for i in range(16)), (volt, p)
                if volt[0] >= volt[-1]:
                    assert all(p[i] <= p[i - 1] for i in range(1, 16)), (volt, hi, p)
    n += 1
    # interrupt: every bank looked at, the unused CCI bank switched off; unknown status = error = INIT02 table
    irq = c[c.index("static irqreturn_t b6eem_irq("):c.index("static bool b6eem_all(")]
    assert "for (i = 0; i < NR_BANK; i++)" in irq and "if (rd(e, EEM_ODINTST) & BIT(i))" in irq
    assert "b6eem_off(e, i);" in irq and define(c, "NR_BANK") == 5
    assert "IRQF_ONESHOT" in c and "devm_request_threaded_irq(dev, irq, NULL, b6eem_irq" in c
    fail = c[c.index("static void b6eem_fail("):c.index("static void b6eem_handle(")]
    assert "wr(e, EEM_EN, 0);" in fail and "memcpy(lo->volt, lo->volt_init2, NR_OPP);" in fail
    hd = c[c.index("static void b6eem_handle("):c.index("static irqreturn_t b6eem_irq(")]
    assert "d->dcvoffset = ~(rd(e, EEM_DCVALUES) & 0xffff) + 1;" in hd and "if (d->dcvoffset & 0x8000)" in hd
    assert "(d->last_temp_reg & 0xff) > 0x64 && (d->last_temp_reg & 0xff) < 0xb2" in hd
    n += 1
    # system sleep as stock: INIT02 table while asleep, INIT02 again after the wake
    sus = c[c.index("static int b6eem_suspend("):c.index("static int b6eem_resume(")]
    assert "b6eem_stop_locked(e);" in sus and "e->suspended = true;" in sus and "volt_init2" in sus
    assert "if (run && b6eem_init02(e))" in c and "DEFINE_SIMPLE_DEV_PM_OPS(b6eem_pm_ops" in c
    n += 1
    # eFuse: the words stock reads (indices 50-58, 61-63) through the nvmem cell; the page mapped, not claimed
    assert "static const u8 word[NR_WORDS - 2] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13 };" in c
    assert "[DET_L] = { 1, 2, 16 }, [DET_2L] = { 3, 2, 0 }, [DET_L_HI] = { 4, 5, 16 }, [DET_2L_HI] = { 6, 5, 0 }" in c
    assert "devm_ioremap(dev, res->start, resource_size(res));" in c and "devm_platform_ioremap_resource" not in c
    for bad in ("0x68", "tps65185", "i2c_"):   # nothing near the panel supply
        assert bad not in c.lower(), bad
    n += 1
    # b6-cpufreq side: every table checked again, the SSPM told through the cluster's flag
    cf = rd("mainline", "drivers", "b6-cpufreq.c")
    up = cf[cf.index("int b6cf_update_volt("):cf.index("/* \"L s0 .. s15\"")]
    assert "if (b6cf_volt_bad(cluster, v) >= 0)\n		return -ERANGE;" in up
    assert up.index("b6cf_volt_bad") < up.index("writel(") and "writel(1, c->csram + CS_EEM + 4 * cluster);" in up
    assert "(readl(c->csram + 4 * (w + i)) & 0xffff)" in up and re.search(r"#define CS_EEM\s+0x0300\b", cf)
    bad = cf[cf.index("static int b6cf_volt_bad("):cf.index("bool b6cf_started(")]
    for s in ("v[i] > b6cf_tbl[cl][i].pmic + B6CF_PMIC_EEM_CAP", "v[i] > B6CF_PMIC_MAX", "v[i] < B6CF_PMIC_MIN",
              "(i && v[i] > v[i - 1])"):
        assert s in bad, s
    n += 1
    # build wiring
    assert "+obj-$(CONFIG_ARM_B6_CPUFREQ)		+= b6-cpufreq.o b6-eem.o" in \
        rd("mainline", "patches", "0023-cpufreq-b6-cpufreq-kconfig.patch")
    b = rd("mainline", "build.sh")
    assert 'cp "$REPO/mainline/drivers/b6-eem.c" "$KSRC/drivers/cpufreq/"' in b and "b6-cpufreq.h" in b
    dt = rd("mainline", "dts", "mt6765.dtsi")
    assert re.search(r"eem_calibration: eem@c8 \{\s*reg = <0xc8 0x38>;", dt)
    node = dt[dt.index("eem: eem@1100b000 {"):]
    node = node[:node.index("};")]
    for s in ('compatible = "b6,mt6765-eem";', "reg = <0 0x1100b000 0 0x1000>;",
              "interrupts = <GIC_SPI 125 IRQ_TYPE_LEVEL_LOW>;", "clocks = <&infracfg CLK_IFR_THERM>;",
              "nvmem-cells = <&eem_calibration>, <&thermal_calibration>;",
              'nvmem-cell-names = "eem-data", "thermal-data";'):
        assert s in node, s
    # after the thermal sensor: resumed after it (the monitor mode reads its temperature)
    assert dt.index("thermal: thermal-sensor@1100b000") < dt.index("eem: eem@1100b000 {")
    assert re.search(r"&eem \{\s*b6,pmic = <&pmic>;", rd("mainline", "dts", "mt6765-bigme-b6.dts"))
    assert '{ .compatible = "b6,mt6765-eem" },' in c
    n += 1
    print("b6_eem self-test OK (%d checks)" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
