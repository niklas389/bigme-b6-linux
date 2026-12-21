#!/usr/bin/env python3
"""Self-test for the mainline fuel gauge (docs/battery-gauge.md):
1. tools/b6_battery_dt.py on a synthetic MediaTek gauge node: Qmax, OCV table endpoints and monotonicity,
   negative temperatures, resistance table descending; on the real analysis/boot_a-dtb.dts when present.
2. mainline/drivers/mt6357-fg.c (static): the PMIC is only written in the FG latch handshake (FGADC_CON1 bits
   READ_PRE / SW_CLEAR, regmap_update_bits), never with regmap_write; register addresses and LSB constants as in
   MediaTek's GPL driver; FG_ON checked before use; work initialised before the power supply registers;
   capacity not reported before probe completes; 0 % only from the voltage floor; the displayed capacity is
   scaled to the charger's full point (DT "bigme,charge-full-percent", the same value as the driver's default);
   attribute "soc" for the state across boots (tools/tests/test_b6_gauge.py): a written value is taken only near
   the driver's own, and it writes no PMIC register.
3. DT: gauge node, AUXADC node, generated battery include."""
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(REPO, "tools"))
import b6_battery_dt as g  # noqa: E402


def synthetic():
    def tab(qmax, v0, v1, r):
        rows = []
        for i in range(100):
            d = qmax * i // 99
            rows += [d, int(v0 - (v0 - v1) * i / 99), r]
        return " ".join("0x%X" % x for x in rows)
    return """
            mtk_gauge {
                compatible = "mediatek,mt6357-gauge";
                TEMPERATURE_T0 = <0x32>;
                TEMPERATURE_T1 = <0x19>;
                TEMPERATURE_T2 = <0xFFFFFFF6>;
                battery0_profile_t0_col = <0x3>;
                battery0_profile_t0 = <%s>;
                battery0_profile_t1_col = <0x3>;
                battery0_profile_t1 = <%s>;
                battery0_profile_t2_col = <0x3>;
                battery0_profile_t2 = <%s>;
            };
""" % (tab(21000, 43800, 34900, 1000), tab(22000, 43900, 35300, 1500), tab(19000, 43880, 37000, 9000))


def check_dt(out, n_tables):
    assert 'compatible = "simple-battery";' in out
    m = re.search(r"charge-full-design-microamp-hours = <(\d+)>", out)
    assert m and int(m.group(1)) > 1000000, out[:400]
    temps = re.search(r"ocv-capacity-celsius = <([^>]*)>", out).group(1).split()
    assert len(temps) == n_tables
    for i in range(n_tables):
        cells = [int(x) for x in re.search(r"ocv-capacity-table-%d = <([^>]*)>" % i, out).group(1).split()]
        uv, pct = cells[0::2], cells[1::2]
        assert pct[0] == 100 and pct[-1] == 0 and pct == sorted(pct, reverse=True), i
        assert uv == sorted(uv, reverse=True) and 3000000 < uv[-1] < uv[0] < 4500000, i
    rt = re.search(r"resistance-temp-table = <([^>]*)>", out).group(1).replace("(", "").replace(")", "").split()
    ts = [int(x) for x in rt[0::2]]
    assert ts == sorted(ts, reverse=True) and 100 in [int(x) for x in rt[1::2]]
    return temps


def main():
    out = g.convert(synthetic())
    temps = check_dt(out, 3)
    assert temps == ["50", "25", "(-10)"], temps
    assert "charge-full-design-microamp-hours = <2200000>" in out          # 25 C table: 22000 x 0.1 mAh
    real = os.path.join(REPO, "analysis", "boot_a-dtb.dts")
    gen = os.path.join(REPO, "mainline", "dts", "b6-battery.dtsi")
    if os.path.exists(real):
        r = g.convert(open(real).read())
        check_dt(r, 6)
        assert os.path.exists(gen) and open(gen).read() == r, "b6-battery.dtsi is not the generator's output"

    src = open(os.path.join(REPO, "mainline", "drivers", "mt6357-fg.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    assert "regmap_write" not in code and "regmap_bulk_write" not in code
    upd = re.findall(r"regmap_update_bits\(fg->regmap, (\w+), ([^,]+), ([^)]+)\)", code)
    # FGADC_CON1: only the latch bits; FGADC_CON0: only FG_SON_SLP_EN (cleared at probe as MediaTek's
    # fgauge_initial does; test switch son_slp)
    assert upd and all(r in ("FGADC_CON1", "FGADC_CON0") for r, _, _ in upd), upd
    allowed = {"FGADC_CON1": {"FG_SW_READ_PRE", "FG_SW_CLEAR"}, "FGADC_CON0": {"FG_SON_SLP_EN"}}
    assert all(set(re.findall(r"FG_\w+", m + " " + v)) <= allowed[r] for r, m, v in upd), upd
    assert all(m.strip() == "FG_SON_SLP_EN" for r, m, _ in upd if r == "FGADC_CON0"), upd
    assert re.search(r"#define FG_SON_SLP_EN\s+BIT\(8\)", code)
    pr0 = code[code.index("static int mt6357_fg_probe"):]
    assert "regmap_update_bits(fg->regmap, FGADC_CON0, FG_SON_SLP_EN, 0)" in pr0
    assert pr0.index("platform_set_drvdata(pdev, fg)") < pr0.index("FG_ON") < pr0.index("FG_SON_SLP_EN, 0)") \
        < pr0.index("devm_power_supply_register")
    assert "DEVICE_ATTR_ADMIN_RW(son_slp)" in code and ".dev_groups = mt6357_fg_groups" in code
    for reg, val in (("FGADC_CON0", "0xd08"), ("FGADC_CON1", "0xd0a"), ("FGADC_CAR_CON0", "0xd12"),
                     ("FGADC_CAR_CON1", "0xd14"), ("FGADC_CUR_CON0", "0xd8a")):
        assert re.search(r"#define %s\s+%s\b" % (reg, val), code), reg
    assert re.search(r"#define FG_LATCHDATA_ST\s+BIT\(15\)", code) and re.search(r"#define FG_SW_CLEAR\s+BIT\(3\)", code)
    assert re.search(r"#define UNIT_FGCURRENT_NUA\s+314331\b", code)
    assert re.search(r"#define UNIT_FGCAR_NUAH\s+11176\b", code)
    assert "(s32)((hi << 16 | lo) & 0xffffffffu) >> 11" in code
    assert "VBAT_MV(raw)\t\t((raw) * 3 * 1800 / 32768)" in code and "TEMP_MV(raw)\t\t((raw) * 1800 / 4096)" in code
    pr = code[code.index("static int mt6357_fg_probe"):]
    assert pr.index("FG_ON") < pr.index("devm_delayed_work_autocancel") < pr.index("devm_power_supply_register")
    assert pr.index("WRITE_ONCE(fg->ready, true)") < pr.index("queue_delayed_work(system_freezable_wq, &fg->work, 0)")
    # charge_counter: the raw counter read live (not the clamped SOC), nAh -> uAh
    cc = src[src.index("case POWER_SUPPLY_PROP_CHARGE_COUNTER:"):]
    cc = cc[:cc.index("break;")]
    assert "fg_read(fg, NULL, &car)" in cc and "div_s64(car, 1000)" in cc and "fg->soc" not in cc
    assert "POWER_SUPPLY_PROP_CHARGE_COUNTER," in src
    # suspend: the poll reads the charger over I2C, so it must be frozen with the tasks (#113 "Transfer while suspended")
    assert "schedule_delayed_work" not in src and "system_wq" not in src and src.count("system_freezable_wq") == 4
    assert "if (!READ_ONCE(fg->ready))" in code and "return -ENODATA;" in code
    up = code[code.index("static void fg_update"):code.index("static void fg_work")]
    assert "if (cap == 0 && fg->low < LOW_POLLS)\n\t\tcap = 1;" in up

    # full point: displayed 100 % = where the charger stops; the SOC keeps the battery tables' scale
    full = int(re.search(r"#define FULL_SOC_DEFAULT\s+(\d+)", src).group(1))
    tol = int(re.search(r"#define RESTORE_TOL\s+(\d+)", src).group(1))
    assert 8000 <= full <= 9500 and 500 <= tol <= 2000
    assert "return clamp(DIV_ROUND_CLOSEST(soc * 100, full_soc), 0, 100);" in code
    assert "fg_set_start(fg, fg->full_soc, car);" in up and "cap = fg_cap_of(fg->soc, fg->full_soc);" in up
    assert "fg_set_start(fg, 10000, car)" not in code and "DIV_ROUND_CLOSEST(fg->soc, 100)" not in code
    assert 'device_property_read_u32(dev, "bigme,charge-full-percent", &full)' in code
    assert "POWER_SUPPLY_PROP_CHARGE_FULL," in src

    def cap_of(soc, full_soc):
        return max(0, min(100, (soc * 100 + full_soc // 2) // full_soc))
    assert cap_of(full, full) == 100 and cap_of(10000, full) == 100 and cap_of(0, full) == 0
    assert cap_of(full // 2, full) == 50 and cap_of(full - 100, full) == 99
    # the state across boots: only through fg_restore_ok, against the SOC computed at that moment
    st = code[code.index("static ssize_t soc_store"):code.index("static DEVICE_ATTR_ADMIN_RW(soc)")]
    assert "return stored >= 0 && stored <= 10000 && abs(stored - soc) <= RESTORE_TOL;" in code
    assert "if (!fg_restore_ok(v, old)) {" in st and "return -ERANGE;" in st and "fg_set_start(fg, v, car);" in st
    assert st.index("fg_restore_ok") < st.index("fg_set_start") and "regmap" not in st
    assert "if (!READ_ONCE(fg->ready))\n\t\treturn -ENODATA;" in st
    assert "&dev_attr_soc.attr," in src and "&dev_attr_full_soc.attr," in src
    fs = code[code.index("static ssize_t full_soc_store"):code.index("static DEVICE_ATTR_ADMIN_RW(full_soc)")]
    assert "if (v < FULL_SOC_MIN || v > 10000)\n\t\treturn -ERANGE;" in fs and "regmap" not in fs

    # the latch/conversion arithmetic, mirrored in Python
    def car_nuah(hi, lo):
        v = ((hi << 16) | lo) & 0xffffffff
        if v & 0x80000000:
            v -= 1 << 32
        return (v >> 11) * 11176
    assert car_nuah(0x0000, 0x0800) == 11176
    assert car_nuah(0xffff, 0xf800) == -11176
    assert car_nuah(0xfffe, 0xf1bf) < 0                              # device reading 2026-12-09: discharging

    dts = open(os.path.join(REPO, "mainline", "dts", "mt6765-bigme-b6.dts")).read()
    fgn = dts[dts.index("fuel-gauge {"):]
    fgn = fgn[:fgn.index("};")]
    assert 'compatible = "bigme,b6-mt6357-fuel-gauge";' in fgn and "monitored-battery = <&b6_battery>;" in fgn
    assert "power-supplies = <&mt6370_charger>;" in fgn and "MT6357_AUXADC_BATADC" in fgn and "BAT_TEMP" in fgn
    assert int(re.search(r"bigme,charge-full-percent = <(\d+)>;", fgn).group(1)) * 100 == full
    assert '#include "b6-battery.dtsi"' in dts and 'compatible = "mediatek,mt6357-auxadc";' in dts

    if subprocess.run(["which", "cc"], capture_output=True).returncode == 0:
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, "x.dts")
            open(p, "w").write(synthetic())
            r = subprocess.run([sys.executable, os.path.join(REPO, "tools", "b6_battery_dt.py"), p],
                               capture_output=True, text=True)
            assert r.returncode == 0 and r.stdout == out
    print("mt6357-fg self-test OK")


if __name__ == "__main__":
    main()
