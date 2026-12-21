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
3. DT: gauge node, AUXADC node, generated battery include.
4. Stock charging profile: the generator takes battery_cv / ieoc from the stock DT (refused when out of range);
   the driver gives the charger only clamped values, through the charger's power-supply properties (no register of
   its own), stops charging outside 0..50 C with the stock hysteresis (rule mirrored in Python), and its test
   temperature never reaches the reported temperature; kernel patch 0033 maps charge_behaviour to CHG_EN;
   charging is stopped in the suspend callback and allowed again at the resume only when the temperature rule
   agrees; input limit and charge current by charger type with the stock DT's numbers (the kernel node's, not
   LK's)."""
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
    # charging profile: only from the stock DT, and only plausible values
    assert "constant-charge-voltage-max-microvolt" not in out and "charge-term-current-microamp" not in out
    stock = ('        battery_cv = <0x432380>;\n        dual_polling_ieoc = <0x6DDD0>;\n        ieoc = <0x249F0>;\n'
             '    lk_charger {\n        compatible = "mediatek,lk_charger";\n        ac_charger_current = <0x1E8480>;\n    };\n'
             '    charger {\n        compatible = "mediatek,charger";\n        ac_charger_current = <0x16E360>;\n    };\n')
    out2 = g.convert(synthetic() + stock)
    check_dt(out2, 3)
    assert "constant-charge-voltage-max-microvolt = <4400000>;" in out2
    assert "charge-term-current-microamp = <150000>;" in out2            # not dual_polling_ieoc (450 mA)
    assert "constant-charge-current-max-microamp = <1500000>;" in out2   # the kernel's node, not LK's 2 A
    try:                                                                 # 2 A is above 0.75 C of the 2200 mAh profile
        g.convert(synthetic() + '    charger {\n        compatible = "mediatek,charger";\n'
                  '        ac_charger_current = <0x1E8480>;\n    };\n')
        raise SystemExit("accepted 2 A")
    except AssertionError:
        pass
    for bad in ("battery_cv = <0x4630C0>;", "battery_cv = <4420000>;", "ieoc = <50000>;"):   # 4.6 V, above the profile, 50 mA
        try:
            g.convert(synthetic() + "        %s\n" % bad)
            raise SystemExit("accepted " + bad)
        except AssertionError:
            pass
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
    assert "schedule_delayed_work" not in src and "system_wq" not in src and src.count("system_freezable_wq") == 7
    assert "if (!READ_ONCE(fg->ready))" in code and "return -ENODATA;" in code
    up = code[code.index("static void fg_update"):code.index("static void fg_work")]
    assert "if (cap == 0 && fg->low < LOW_POLLS)\n\t\tcap = 1;" in up

    # full point: displayed 100 % = where the charger stops; the SOC keeps the battery tables' scale
    full = int(re.search(r"#define FULL_SOC_DEFAULT\s+(\d+)", src).group(1))
    tol = int(re.search(r"#define RESTORE_TOL\s+(\d+)", src).group(1))
    assert 8000 <= full <= 9900 and 500 <= tol <= 2000
    assert "return clamp(DIV_ROUND_CLOSEST(soc * 100, full_soc), 0, 100);" in code
    assert "fg_set_start(fg, fg->full_soc, car);" in up and "cap = fg_cap_of(fg->soc, fg->full_soc);" in up
    # 100 % of a full battery stays shown until the SOC is 1 % of the full point below it (unplugged: no 99 at once)
    assert "#define FULL_HOLD\t\t1\t" in code
    assert "return hold && soc * 100 >= full_soc * (100 - FULL_HOLD);" in code
    assert ("fg->full_hold = st == POWER_SUPPLY_STATUS_FULL || fg_full_holds(fg->full_hold, fg->soc, fg->full_soc);\n"
            "\tif (fg->full_hold)\n\t\tcap = 100;\n\telse if (st == POWER_SUPPLY_STATUS_CHARGING)") in up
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

    # stock charging profile
    D = {k: int(v) for k, v in re.findall(r"#define (CHG_\w+)\s+(-?\d+)\b", src)}
    assert (D["CHG_TEMP_MIN"], D["CHG_TEMP_MIN_RESUME"], D["CHG_TEMP_MAX"], D["CHG_TEMP_MAX_RESUME"]) == (0, 60, 500, 470)
    assert D["CHG_CV_MAX_UV"] == 4400000 and D["CHG_CV_MIN_UV"] == 4000000 and D["CHG_IEOC_MIN_UA"] == 100000
    if os.path.exists(real):                 # the stock DT's own numbers
        sd = open(real).read()
        for name, val in (("min_charge_temp", 0), ("min_charge_temp_plus_x_degree", 6), ("max_charge_temp", 50),
                          ("max_charge_temp_minus_x_degree", 47), ("battery_cv", 4400000)):
            assert int(re.search(r"\b%s = <(0x[0-9A-Fa-f]+)>;" % name, sd).group(1), 16) == val, name
        assert "enable_min_charge_temp;" in sd and "enable_sw_jeita" not in sd
    hl = code[code.index("static int fg_chg_health"):code.index("static bool fg_chg_set")]
    assert "if (dc < CHG_TEMP_MIN)\n\t\treturn POWER_SUPPLY_HEALTH_COLD;" in hl
    assert "if (dc >= CHG_TEMP_MAX)\n\t\treturn POWER_SUPPLY_HEALTH_OVERHEAT;" in hl
    assert "health == POWER_SUPPLY_HEALTH_COLD && dc < CHG_TEMP_MIN_RESUME" in hl
    assert "health == POWER_SUPPLY_HEALTH_OVERHEAT && dc >= CHG_TEMP_MAX_RESUME" in hl   # back below 47 C, as stock

    def health(h, dc):
        if dc < 0:
            return "cold"
        if dc >= 500:
            return "hot"
        if (h == "cold" and dc < 60) or (h == "hot" and dc >= 470):
            return h
        return "good"
    seq, h = [], "good"
    for dc in (250, 0, -1, 30, 59, 60, 499, 500, 480, 470, 469, 250):
        h = health(h, dc)
        seq.append(h)
    assert seq == ["good", "good", "cold", "cold", "cold", "good", "good", "hot", "hot", "hot", "good", "good"], seq
    # MediaTek's rule itself, when the source is there (tools/vendor_src.sh tree, sparse path added by hand)
    mtk = os.path.join(REPO, "work", "src", "moto", "kernel-mtk-mt6765", "drivers", "power", "supply", "mediatek",
                       "charger", "mtk_charger.c")
    if os.path.exists(mtk):
        ms = re.sub(r"\s+", " ", open(mtk).read())
        for frag in ("if (temperature < thermal->min_charge_temp) {", "temperature >= thermal->min_charge_temp_plus_x_degree",
                     "if (temperature >= thermal->max_charge_temp) {",
                     "temperature < thermal->max_charge_temp_minus_x_degree"):
            assert frag in ms, frag
    pol = code[code.index("static bool fg_chg_policy"):code.index("static void fg_set_start")]
    assert "if (!fg->chg)\n\t\treturn false;" in pol and "if (have_temp)\n\t\thealth = fg_chg_health(health, dc);" in pol
    assert "POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE" in pol and "POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE" in pol
    # new voltage / termination current: the charger is switched off and on (next poll) so that a "done" of the
    # old settings cannot stay and be taken for the full point (#202)
    w = pol[pol.index("if (wrote) {"):pol.index("online = fg_chg_currents(fg);")]
    assert "v.intval = POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE;" in w and "return true;" in w
    assert "if (fg->chg_settling || soon)\n\t\tmod_delayed_work(system_freezable_wq, &fg->work, msecs_to_jiffies(CHG_SETTLE_POLL_MS));" in up
    assert up.count("soon = true;") == 2            # after the restart write (#203: 30 s late) and at a new rest
    assert "POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT" in pol
    cs = code[code.index("static bool fg_chg_set"):code.index("static bool fg_chg_policy")]
    assert "if (*want <= 0 ||" in cs and "v.intval == *want" in cs
    assert "fg->info->constant_charge_voltage_max_uv <= CHG_CV_MAX_UV" in pr0
    assert "fg->info->constant_charge_voltage_max_uv >= CHG_CV_MIN_UV" in pr0
    assert "fg->info->charge_term_current_ua >= CHG_IEOC_MIN_UA" in pr0
    assert 'devm_power_supply_get_by_reference(dev, "power-supplies")' in pr0
    # the test temperature is for the window rule only: fg_temp (reported temperature, e-ink driver) never sees it
    ft = code[code.index("static int fg_temp"):code.index("static int fg_status")]
    assert "chg_temp_test" not in ft and code.count("fg->chg_temp_test") == 4
    assert "if (fg_chg_policy(fg, dc, have_temp, soc)) {" in up and up.index("have_temp = !fg_temp(fg, &dc);") < \
        up.index("soc = clamp(fg->soc_start") < up.index("fg_chg_policy(fg, dc, have_temp, soc)")
    # a "full" read right after a change of the charger's voltage or termination current is not the full point
    # (#196/#197: the boot loader's full was taken as ours): ignored until the charger has left it, 30 s at most
    assert "if (raw != POWER_SUPPLY_STATUS_FULL ||" in up and "else\n\t\t\traw = POWER_SUPPLY_STATUS_CHARGING;" in up
    assert up.index("fg->chg_settling = true;") < up.index("raw = fg_status_raw(fg);") < up.index("if (fg->chg_settling) {") \
        < up.index("fg_set_start(fg, fg->full_soc, car);")
    assert D["CHG_SETTLE_MS"] >= 10000 and D["CHG_SETTLE_POLL_MS"] <= 5000
    assert "POWER_SUPPLY_PROP_HEALTH" in src
    p33 = open(os.path.join(REPO, "mainline", "patches", "0033-power-mt6370-charger-charge-behaviour.patch")).read()
    assert "+\tcase POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR:" in p33 and "priv->rmap_fields[F_CHG_EN]" in p33
    assert "+\t\t    val->intval != POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE)\n+\t\t\treturn -EINVAL;" in p33
    added = [l for l in p33.splitlines() if l.startswith("+") and not l.startswith("+++")]
    assert not any("regmap_write(" in l or "regmap_update_bits(" in l for l in added)      # only the CHG_EN field
    bat = open(os.path.join(REPO, "mainline", "dts", "b6-battery.dtsi")).read()
    assert "constant-charge-voltage-max-microvolt = <4400000>;" in bat and "charge-term-current-microamp = <150000>;" in bat
    assert "constant-charge-current-max-microamp = <1500000>;" in bat
    # charge currents by charger type: the stock kernel node's numbers
    assert (D["CHG_IN_DCP_UA"], D["CHG_IN_CDP_UA"], D["CHG_IN_USB_UA"], D["CHG_ICHG_MAX_UA"], D["CHG_ICHG_USB_UA"]) == \
        (1800000, 1500000, 500000, 1500000, 900000)
    if os.path.exists(real):
        kn = g.node(open(real).read(), "mediatek,charger")
        for name, val in (("ac_charger_input_current", 1800000), ("ac_charger_current", 1500000),
                          ("charging_host_charger_current", 1500000), ("usb_charger_current", 500000)):
            assert int(re.search(r"(?<![\w-])%s = <(0x[0-9A-Fa-f]+)>;" % name, kn).group(1), 16) == val, name
    cur = code[code.index("static bool fg_chg_currents"):code.index("static bool fg_chg_rests")]
    assert "int in = CHG_IN_USB_UA, ichg = CHG_ICHG_USB_UA, type = POWER_SUPPLY_USB_TYPE_UNKNOWN;" in cur
    assert "online = !power_supply_get_property(fg->chg, POWER_SUPPLY_PROP_ONLINE, &v) && v.intval;" in cur
    assert "if (online && !power_supply_get_property(fg->chg, POWER_SUPPLY_PROP_USB_TYPE, &v))" in cur   # nothing attached: USB values
    assert "fg->chg_fast_ua > 0 && (type == POWER_SUPPLY_USB_TYPE_DCP || type == POWER_SUPPLY_USB_TYPE_CDP)" in cur
    assert "in = type == POWER_SUPPLY_USB_TYPE_DCP ? CHG_IN_DCP_UA : CHG_IN_CDP_UA;" in cur
    assert cur.index("POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT") < cur.index("POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT")
    assert "fg->chg_fast_ua = min(fg->info->constant_charge_current_max_ua, CHG_ICHG_MAX_UA);" in pr0
    assert "online = fg_chg_currents(fg);" in pol
    # no charging while the system sleeps
    sus = code[code.index("static int mt6357_fg_suspend"):code.index("static int mt6357_fg_resume")]
    res = code[code.index("static int mt6357_fg_resume"):code.index("static DEFINE_SIMPLE_DEV_PM_OPS")]
    assert ".intval = POWER_SUPPLY_CHARGE_BEHAVIOUR_INHIBIT_CHARGE" in sus and "POWER_SUPPLY_PROP_CHARGE_BEHAVIOUR" in sus
    assert "return 0;" in sus and "return -" not in sus                      # never refuses the sleep
    assert "READ_ONCE(fg->health) == POWER_SUPPLY_HEALTH_GOOD && !fg->chg_rest &&" in res
    assert "mod_delayed_work(system_freezable_wq" in res
    # a battery that was full before the sleep rests (allowing charging again restarts a charge): until it is
    # CHG_RECHARGE below the full point or unplugged
    assert "if (fg->last_status == POWER_SUPPLY_STATUS_FULL)\n\t\tWRITE_ONCE(fg->chg_rest, true);" in sus
    assert "return rest && online && soc >= full_soc - CHG_RECHARGE;" in code and 100 <= D["CHG_RECHARGE"] <= 500
    assert "WRITE_ONCE(fg->chg_rest, fg_chg_rests(fg->chg_rest, online, soc, READ_ONCE(fg->full_soc)));" in pol
    assert "want = health == POWER_SUPPLY_HEALTH_GOOD && !fg->chg_rest ?" in pol
    # a full battery rests whenever the charger reports full; the status reads Full meanwhile; the full point
    # is anchored on the charger's own "full" only (a rest that ends must not leave the SOC below it for good)
    assert "if (raw == POWER_SUPPLY_STATUS_FULL && !fg->chg_rest) {\n\t\tWRITE_ONCE(fg->chg_rest, true);" in up
    assert "return rest && raw == POWER_SUPPLY_STATUS_NOT_CHARGING ? POWER_SUPPLY_STATUS_FULL : raw;" in code
    assert "if (raw == POWER_SUPPLY_STATUS_FULL && fg->last_raw != POWER_SUPPLY_STATUS_FULL)\n\t\tfg_set_start(fg, fg->full_soc, car);" in up
    assert "fg->last_raw = raw;" in up and "fg->last_raw = -1;" in pr0
    assert up.index("raw = POWER_SUPPLY_STATUS_CHARGING;") < up.index("WRITE_ONCE(fg->chg_rest, true);")   # not a stale full

    def model(events, full=9500):
        """(charger status, soc, online) per poll -> (shown status, behaviour wanted at the next poll)"""
        rest, out = False, []
        for raw, soc, online in events:
            rest = rest and online and soc >= full - D["CHG_RECHARGE"]          # policy, start of the poll
            want = "inhibit" if rest else "auto"
            if raw == "Full" and not rest:
                rest = True
            out.append(("Full" if rest and raw == "Not charging" else raw, want))
        return out
    got = model([("Charging", 9400, 1), ("Full", 9500, 1), ("Not charging", 9500, 1), ("Not charging", 9310, 1),
                 ("Not charging", 9299, 1), ("Charging", 9350, 1), ("Full", 9500, 1), ("Not charging", 9500, 1),
                 ("Discharging", 9490, 0), ("Charging", 9480, 1)])
    assert got == [("Charging", "auto"), ("Full", "auto"), ("Full", "inhibit"), ("Full", "inhibit"),
                   ("Not charging", "auto"), ("Charging", "auto"), ("Full", "auto"), ("Full", "inhibit"),
                   ("Discharging", "auto"), ("Charging", "auto")], got
    assert ".pm = pm_sleep_ptr(&mt6357_fg_pm)," in code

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
