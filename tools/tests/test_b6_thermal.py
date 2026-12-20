#!/usr/bin/env python3
"""Static self-test for the mainline MT6765 thermal support:
mainline/patches/0024-thermal-mediatek-auxadc-mt6765.patch (auxadc_thermal MT6765 entry, stock formula),
mainline/drivers/b6-devinfo.c + patch 0025 (LK eFuse copy as nvmem), the DT nodes and the CPU thermal zone
in mainline/dts/mt6765.dtsi. The stock MT6765 formula is reimplemented here and checked against a reading
taken on the device with default calibration (#118: raw 0xe59 -> 11700 m°C) and against the stock code's
arithmetic (C truncation). No per-chip calibration values are stored here.
"""
import os
import re
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    with open(os.path.join(REPO, *p)) as f:
        return f.read()


def cdiv(a, b):
    """C integer division (truncates toward zero)."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


def stock_mcelsius(raw, vts, ge, oe, degc, o_slope=0):
    """raw_to_mcelsius_mt6765 from patch 0024 (= stock mtk_tc.c raw_to_temperature_roomt)."""
    if raw == 0:
        return 0
    raw &= 0xfff
    gain = 10000 + cdiv((ge - 512) * 10000, 4096)
    x_roomt = cdiv(cdiv((vts + 3350 - (oe - 512)) * 10000, 4096) * 10000, gain)
    y = cdiv(((raw - (oe - 512)) * 10000) >> 12, 1) * 10000
    y = cdiv(y, gain) - x_roomt
    y = cdiv(y * 15, 18)
    t = cdiv(y * 1000, 1534 + o_slope * 10)
    return ((degc * 10) >> 1) * 100 - t * 100


def main():
    n = 0
    # formula: mainline v1 defaults (ge/oe 512, degc 40, vts 260) gave 11700 on #118 for raw ~0xe59
    assert stock_mcelsius(0x8e59, 260, 512, 512, 40) == 11700
    n += 1
    # monotonic: hotter sensor = larger raw? No: stock sensors read lower raw when hotter
    assert stock_mcelsius(0xe00, 300, 600, 500, 50) > stock_mcelsius(0xe80, 300, 600, 500, 50)
    n += 1
    assert stock_mcelsius(0, 300, 600, 500, 50) == 0
    n += 1

    p = rd("mainline", "patches", "0024-thermal-mediatek-auxadc-mt6765.patch")
    # system sleep: the controller loses its registers; stock sequence (pause, off, buffer off / setup of probe)
    for t in ("+static int mtk_thermal_suspend(struct device *dev)", "+static int mtk_thermal_resume(struct device *dev)",
              "+static DEFINE_SIMPLE_DEV_PM_OPS(mtk_thermal_pm_ops, mtk_thermal_suspend, mtk_thermal_resume);",
              "+		.pm = pm_sleep_ptr(&mtk_thermal_pm_ops),", "+	platform_set_drvdata(pdev, mt);",
              "+		writel(readl(base + TEMP_MSRCTL1) | 0x10e, base + TEMP_MSRCTL1);",
              "+		writel(0, mt->thermal_base + conf->controller_offset[i] + TEMP_MONCTL0);",
              "+	writel(readl(mt->apmixed_base + conf->apmixed_buffer_ctl_reg) | ~conf->apmixed_buffer_ctl_mask,",
              "+		writel(readl(base + TEMP_MSRCTL1) & ~0x10e, base + TEMP_MSRCTL1);"):
        assert t in p, t
    res = p[p.index("+static int mtk_thermal_resume("):p.index("+static DEFINE_SIMPLE_DEV_PM_OPS(mtk_thermal_pm_ops")]
    assert "+	mtk_thermal_hw_init(mt);" in res and p.count("mtk_thermal_hw_init(mt);") == 2   # probe and resume
    assert p.count("+	if (!conf->stock_mt6765_formula)\n+		return 0;") == 2                   # MT6765 only
    n += 1
    add = "\n".join(l[1:] for l in p.splitlines() if l.startswith("+") and not l.startswith("+++"))
    for s in ('.compatible = "mediatek,mt6765-thermal"', "TEMP_MSR0, TEMP_MSR1, TEMP_MSR2, TEMP_MSR0_1, TEMP_MSR1_1",
              "TEMP_ADCPNP0, TEMP_ADCPNP1, TEMP_ADCPNP2, TEMP_ADCPNP0_1, TEMP_ADCPNP1_1",
              "mt6765_mux_values[MT6765_NUM_SENSORS] = { 0, 1, 2, 3, 4 }",
              "mt6765_tc_offset[MT6765_NUM_CONTROLLER] = { 0x0, 0x100 }",
              "mt6765_monctl0[MT6765_NUM_CONTROLLER] = { 0x7, 0x3 }",
              ".apmixed_buffer_ctl_reg = APMIXED_SYS_TS_CON0", ".apmixed_buffer_ctl_mask = (u32) ~GENMASK(29, 28)",
              "#define MT6765_TEMP_AUXADC_CHANNEL\t11", "gain = 10000 + ((mt->adc_ge - 512) * 10000) / 4096;",
              "y = y * 15 / 18;", "t = (y * 1000) / (1534 + mt->o_slope * 10);",
              "mt->raw_to_mcelsius = raw_to_mcelsius_mt6765;"):
        assert s in add, s
        n += 1
    # the stock calibration block runs after the upstream o_slope assignment (else it would be overwritten)
    assert add.index("mt->adc_oe = (buf[1] >> 12) & 0x3ff;") > 0
    i_stock = p.index("+	if (mt->conf->stock_mt6765_formula) {\n+		mt->adc_oe")
    assert p.rfind(" 		mt->o_slope = CALIB_BUF0_O_SLOPE_V1(buf[0]);", 0, i_stock) > p.rfind("@@", 0, i_stock)
    n += 1

    d = rd("mainline", "drivers", "b6-devinfo.c")
    for s in ('"atag,devinfo"', "cfg.read_only = true;", "cfg.root_only = true;", "cfg.add_legacy_fixed_of_cells = true;",
              '"b6,lk-devinfo"', "le32_to_cpu(prop[0])"):
        assert s in d, s
        n += 1
    assert "reg_write" not in d
    p25 = rd("mainline", "patches", "0025-nvmem-b6-devinfo-kconfig.patch")
    assert "+config NVMEM_B6_DEVINFO" in p25 and "+obj-$(CONFIG_NVMEM_B6_DEVINFO)\t+= b6-devinfo.o" in p25
    n += 1

    dt = rd("mainline", "dts", "mt6765.dtsi")
    m = re.search(r"thermal_calibration: calib@190 \{\s*reg = <0x190 0xc>;", dt)
    assert m and dt.rfind('compatible = "b6,lk-devinfo"', 0, m.start()) > dt.rfind("{", 0, dt.rfind("devinfo: devinfo"))
    assert "efuse@11c50000" not in dt      # the eFuse block reads as zeros from Linux
    th = dt[dt.index("thermal: thermal-sensor@1100b000"):]
    th = th[:th.index("};")]
    for s in ('compatible = "mediatek,mt6765-thermal"', "clocks = <&infracfg CLK_IFR_THERM>, <&infracfg CLK_IFR_AUXADC>",
              'clock-names = "therm", "auxadc"', "mediatek,auxadc = <&ap_auxadc>",
              "mediatek,apmixedsys = <&apmixedsys>", "nvmem-cells = <&thermal_calibration>",
              'nvmem-cell-names = "calibration-data"'):
        assert s in th, s
        n += 1
    assert 'compatible = "mediatek,mt6765-auxadc"' in dt
    z = dt[dt.index("cpu-thermal {"):]
    assert "thermal-sensors = <&thermal 0>;" in z
    trips = re.findall(r"temperature = <(\d+)>;\s*hysteresis = <\d+>;\s*type = \"(\w+)\";", z)
    assert trips == [("85000", "passive"), ("117000", "critical")], trips
    assert "trip = <&cpu_target>;" in z and "<&cpu0 THERMAL_NO_LIMIT THERMAL_NO_LIMIT>" in z \
        and "<&cpu4 THERMAL_NO_LIMIT THERMAL_NO_LIMIT>" in z
    assert dt.count("#cooling-cells = <2>;") == 8
    n += 4

    cfg = rd("mainline", "b6.config")
    assert "CONFIG_MTK_SOC_THERMAL=y" in cfg and "CONFIG_NVMEM_B6_DEVINFO=y" in cfg
    b = rd("mainline", "build.sh")
    assert "drivers/b6-devinfo.c" in b
    n += 2
    print("b6_thermal self-test OK (%d checks)" % n)
    return 0


if __name__ == "__main__":
    sys.exit(main())
