#!/usr/bin/env python3
"""Static self-test for WiFi step W1 (docs/wifi-mainline.md): mainline/drivers/b6-consys.c, the CONN power-domain
patch (0017), the TOPRGU reset patch (0018) and the device tree.
- driver: no MMIO writes of its own (readl only); power-on order as the stock driver (VCN18, VCN33, VCN28, MCU reset,
  power domain); CONNSYS registers read only after the power domain is on; off in reverse;
- supplies: stock fixed voltages, min == max;
- power domain: stock CONN values; bus-protection steps as clk-mt6765-pg.c;
- DT: the CONNSYS node carries no "consys" label (the stock dtbo_a overlay targets that label)."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def main():
    src = rd("mainline", "drivers", "b6-consys.c")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    for bad in ("iowrite", "regmap_write", "regulator_set_voltage", "reset_control_reset"):
        assert bad not in code, bad
    # MMIO writes: only the two MCU config writes of W3a (ROM delsel, EMI control bits), MCU still in reset
    writes = re.findall(r"writel\(([^;]*)\);", code)
    assert len(writes) == 2 and all(w.endswith("c->mcu + MCU_ROM_DELSEL") or w.endswith("c->mcu + MCU_SW_IRQ")
                                    for w in writes), writes
    # infracfg: only the CONN-to-AP remap fields
    rmw = re.findall(r"regmap_update_bits\(infra, (\w+), (\w+),", code)
    assert rmw == [("INFRA_CONN2AP_REMAP", "0xfff"), ("INFRA_CONN2AP_PERI", "0x0fff0000")], rmw
    assert re.search(r"#define INFRA_CONN2AP_REMAP\s+0x380\b", code) and re.search(r"#define INFRA_CONN2AP_PERI\s+0x388\b", code)
    on = code[code.index("static int consys_on"):code.index("static ssize_t power_write")]
    order = ["regulator_enable(c->vcn18)", "regulator_enable(c->vcn33)", "udelay(150)",
             "regulator_enable(c->vcn28)", "reset_control_assert(c->rst)", "pm_runtime_resume_and_get(c->dev)",
             "readl(c->misc + TOP_MISC_IP_VER)", "if (mode < 2)", "load_rom_patches(c)",
             "writel((v & 0xffff0000) | MCU_ROM_DELSEL_VAL", "MCU_EMI_CTRL_BITS, c->mcu + MCU_SW_IRQ",
             "reset_control_deassert(c->rst);\n\tc->on = 2;", "readl(c->mcu + MCU_BOOT_STATE)"]
    pos = [on.index(x) for x in order]
    assert pos == sorted(pos), list(zip(order, pos))
    first_read = on.index("readl(")
    assert on.index("goto err_rst") < first_read          # a failed power-on never reaches a register read
    off = code[code.index("static void consys_off"):code.index("static int consys_on")]
    order = ["pm_runtime_put_sync", "reset_control_deassert", "regulator_disable(c->vcn28)", "pins(c, false)",
             "regulator_disable(c->vcn33)", "regulator_disable(c->vcn18)"]
    pos = [off.index(x) for x in order]
    assert pos == sorted(pos), list(zip(order, pos))
    assert re.search(r"#define IP_VER_MT6765\s+0x10020300\b", code)
    assert "readl(" not in code[code.index("static ssize_t ids_read"):]   # debugfs reads only cached values
    lp = code[code.index("static int load_rom_patches"):code.index("static int consys_on")]
    assert "off + len > EMI_SIZE" in lp and "PATCH_HDR_LEN" in lp and '"ALPS"' in lp
    assert re.search(r"#define MCU_BOOT_DONE\s+0x1d1e\b", code) and re.search(r"#define EMI_SIZE\s+SZ_4M\b", code)
    es = code[code.index("static int emi_setup"):code.index("static int b6_consys_probe")]
    assert "rmem->base & (SZ_16M - 1)" in es and "rmem->base >> 24 > 0xfff" in es

    dts = rd("mainline", "dts", "mt6765-bigme-b6.dts")
    regs = dts[dts.index("\t\tregulators {"):]
    regs = regs[:regs.index("\n\t\t};\n")]
    want = {"ldo-vcn18": 1800000, "ldo-vcn28": 2800000, "ldo-vcn33-bt": 3300000}
    found = re.findall(r"(ldo-[\w-]+) \{[^}]*?min-microvolt = <(\d+)>;[^}]*?max-microvolt = <(\d+)>;", regs, re.S)
    assert {n: (int(a), int(b)) for n, a, b in found} == {k: (v, v) for k, v in want.items()}, found
    assert "regulator-always-on" not in regs and "regulator-boot-on" not in regs
    node = dts[dts.index("wifi-consys@18002000 {") - 40:]
    assert not re.search(r"\bconsys:\s*wifi-consys", node[:80])
    node = node[node.index("wifi-consys@18002000 {"):]
    node = node[:node.index("};")]
    for x in ('compatible = "bigme,b6-consys";', "memory-region = <&consys_mem>;", 'pinctrl-names = "on", "off";', "power-domains = <&spm MT6765_POWER_DOMAIN_CONN>;",
              "resets = <&watchdog 12>;", "vcn33-supply = <&mt6357_vcn33_bt_reg>;"):
        assert x in node, x

    pd = rd("mainline", "patches", "0017-pmdomain-mediatek-add-mt6765-conn.patch")
    for x in (".ctl_offs = 0x032c,", ".pwr_sta_offs = 0x0180,", ".pwr_sta2nd_offs = 0x0184,", ".sta_mask = BIT(1),",
              "MT6765_TOP_AXI_PROT_EN_SET		0x02a0", "MT6765_TOP_AXI_PROT_EN_CLR		0x02a4",
              "MT6765_TOP_AXI_PROT_EN_1_SET		0x02a8", "MT6765_TOP_AXI_PROT_EN_1_CLR		0x02ac",
              "MT6765_TOP_AXI_PROT_EN_CONN_STEP1	BIT(13)", "MT6765_TOP_AXI_PROT_EN_1_CONN_STEP1	BIT(18)",
              "MT6765_TOP_AXI_PROT_EN_CONN_STEP2	(BIT(14) | BIT(16))", "MTK_SCPD_KEEP_DEFAULT_OFF",
              '"mediatek,mt6765-power-controller"'):
        assert x in pd, x
    steps = re.findall(r"BUS_PROT_WR_IGN\(INFRA, (\w+)", pd)
    assert steps == ["MT6765_TOP_AXI_PROT_EN_CONN_STEP1", "MT6765_TOP_AXI_PROT_EN_1_CONN_STEP1",
                     "MT6765_TOP_AXI_PROT_EN_CONN_STEP2"], steps
    wd = rd("mainline", "patches", "0018-watchdog-mtk_wdt-mt6765-reset.patch")
    assert ".toprgu_sw_rst_num = 16," in wd and '"mediatek,mt6765-wdt", .data = &mt6765_data' in wd
    mem = dts[dts.index("consys_mem: consys-memory {"):]
    mem = mem[:mem.index("};")]
    assert "no-map;" in mem and "size = <0 0x400000>;" in mem and "alignment = <0 0x1000000>;" in mem
    assert "alloc-ranges = <0 0x40000000 0 0x80000000>;" in mem      # ends at 0xc0000000: remap field fits
    pins_on = dts[dts.index("consys_pins_on: consys-on-pins {"):dts.index("consys_pins_off:")]
    assert sorted(int(n) for n in re.findall(r"MTK_PIN_NO\((\d+)\) \| 1\)", pins_on)) == list(range(113, 122))
    dtsi = rd("mainline", "dts", "mt6765.dtsi")
    assert "mediatek,infracfg = <&infracfg>;" in dtsi and "power-domain@MT6765_POWER_DOMAIN_CONN" in dtsi
    assert dtsi.count("power-domain@") == 1                 # only CONN is described
    print("b6-consys self-test OK")


if __name__ == "__main__":
    main()
