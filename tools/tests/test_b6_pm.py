#!/usr/bin/env python3
"""Static self-test for mainline/drivers/b6-pm.c (SPM/MCDI bring-up, docs/power-mainline.md).

1. Allowlist: exactly two SiP calls (SPM_FIRMWARE_STATUS 0xC2000221, SPM_ARGS 0xC200022A), one arm_smccc_smc site.
2. SPM_ARGS only with SPMFW_IDX (0) and an index bounded to the four stock variants.
3. P2 clock off: only allowlisted PLLs (MFGPLL, MMPLL).
4. P4 dvfsrc: only VCOREFS_CONTROL sub-commands 0-3, register writes only from the stock init tables (checked
   against the stock Image's of_device_id match data when work/boot/Image exists).
5. P5 hotplug power-down: POWER_DOWN_CORE, then POWER_DOWN_CLUSTER only for an empty cluster.
6. debugfs root-only (0600); Kconfig/Makefile entries (patch 0021), build.sh copies the driver, b6.config enables it."""
import os
import re
import struct

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def main():
    src = open(os.path.join(REPO, "mainline", "drivers", "b6-pm.c")).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    notab = re.sub(r"b6pm_dvfsrc_(common|type2)\[\] = \{.*?\};", "", code, flags=re.S)
    notab = re.sub(r"b6pm_wake_regs\[\] = \{.*?\};", "", notab, flags=re.S)
    # P7 adds SPM (read), SSPM mailbox 1, TOPRGU, GICD, the suspend SiP calls and PSCI's suspend state
    assert sorted(set(re.findall(r"0x[0-9A-Fa-f]{8}", notab))) == ["0x00000066", "0x000ffff0", "0x001e0000", "0x01010005", "0x0c000000", "0x0c100000", "0x0ff00ff0", "0x10005000", "0x10006000",
                                                                   "0x10007000", "0x10012000", "0x10460000",
                                                                   "0x10461000", "0x10480000", "0x22000000",
                                                                   "0xC2000210", "0xC2000212", "0xC2000220",
                                                                   "0xC2000221", "0xC200022A", "0xC200022B",
                                                                   "0xC20002A0", "0xC2000506", "0xffffffff"]
    assert sorted(set(re.findall(r"0x[cC][0-9A-Fa-f]{7}", code))) == ["0xC2000210", "0xC2000212", "0xC2000220",
                                                                      "0xC2000221", "0xC200022A", "0xC200022B",
                                                                      "0xC20002A0", "0xC2000506"]
    assert code.count("arm_smccc_smc(") == 3
    assert "arm_smccc_smc(B6_SIP_SPM_SUSPEND_ARGS, B6_SPM_SUSPEND_FLAGS, 0, timer, 0, 0, 0, 0, &res);" in code
    calls = re.findall(r"b6pm_smc\((B6_SIP_[A-Z_]+), ([^,]+), ([^,]+), ([^,]+),", code)
    vc = [c for c in calls if c[0] == "B6_SIP_VCOREFS_CONTROL"]
    # P5: hotplug power-down as the stock cpu_hotplug_cb_notifier (CPU_DEAD): core, then the empty cluster
    hp = [c for c in calls if c[0].startswith("B6_SIP_POWER_DOWN")]
    assert hp == [("B6_SIP_POWER_DOWN_CORE", "cpu", "0", "0"), ("B6_SIP_POWER_DOWN_CLUSTER", "c", "0", "0")], hp
    dead = code[code.index("static int b6pm_cpu_dead"):code.index("static int __init b6pm_init")]
    assert dead.index("POWER_DOWN_CORE") < dead.index("cpu_online(i)") < dead.index("if (empty)") < dead.index("POWER_DOWN_CLUSTER")
    assert "#define B6_CPUS_PER_CLUSTER\t\t4" in code
    assert 'cpuhp_setup_state_nocalls(CPUHP_BP_PREPARE_DYN, "b6pm/cpu:dead", NULL, b6pm_cpu_dead)' in code
    calls = [c for c in calls if c not in hp]
    p7 = [c for c in calls if c[0] == "B6_SIP_SPM_GET_PWR_CTRL_ARGS" or c[1] == "B6_SPM_ARGS_PCM_WDT"]
    assert p7 == [("B6_SIP_SPM_GET_PWR_CTRL_ARGS", "B6_SPM_PWR_CTRL_SUSPEND", "B6_PW_WAKE_SRC", "0"),
                  ("B6_SIP_SPM_ARGS", "B6_SPM_ARGS_PCM_WDT", "1", "B6_PCM_WDT_SEC"),
                  ("B6_SIP_SPM_ARGS", "B6_SPM_ARGS_PCM_WDT", "0", "0")], p7
    calls = [c for c in calls if c not in p7]
    assert sorted(c for c in calls if c not in vc) == [("B6_SIP_SPM_ARGS", "B6_SPM_ARGS_SPMFW_IDX", "idx", "0"),
                                                       ("B6_SIP_SPM_FIRMWARE_STATUS", "0", "0", "0")], calls
    # P4: every VCOREFS call has zero arguments; sub-commands INIT 0, KICK 1, OPP_TYPE 2, FW_TYPE 3 only
    assert all(c[2:] == ("0", "0") for c in vc), vc
    assert sorted(set(c[1] for c in vc)) == ["B6_DVFSRC_FW_TYPE", "B6_DVFSRC_INIT", "B6_DVFSRC_KICK", "B6_DVFSRC_OPP_TYPE"]
    for name, v in (("INIT", 0), ("KICK", 1), ("OPP_TYPE", 2), ("FW_TYPE", 3)):
        assert re.search(r"#define B6_DVFSRC_%s\s+%d\n" % (name, v), code), name
    start = code[code.index("static int b6pm_dvfsrc_start"):code.index("static ssize_t b6pm_dvfsrc_write")]
    order = re.findall(r"B6_DVFSRC_(FW_TYPE|INIT|OPP_TYPE|KICK), 0, 0", start)
    assert order == ["FW_TYPE", "INIT", "OPP_TYPE", "FW_TYPE", "KICK"], order
    assert start.index("writel_relaxed(") > start.index("B6_DVFSRC_INIT") and start.index("writel_relaxed(") < start.index("B6_DVFSRC_OPP_TYPE")
    assert code.count("writel_relaxed(") == 1 and "writel_relaxed(t[i].val, b6pm_dvfsrc + t[i].off);" in code
    assert "b6pm_dvfsrc_started = true;" in code and "return -EALREADY;" in code
    tables = {}
    for name in ("common", "type2"):
        body = re.search(r"b6pm_dvfsrc_%s\[\] = \{(.*?)\};" % name, code, re.S).group(1)
        tables[name] = [(int(o, 16), int(v, 16)) for o, v in re.findall(r"\{ (0x[0-9a-f]+), (0x[0-9a-f]+) \}", body)]
    assert len(tables["common"]) == 28 and len(tables["type2"]) == 26
    assert all(o < 0x700 and o % 4 == 0 for t in tables.values() for o, _ in t)
    image = os.path.join(REPO, "work", "boot", "Image")
    if os.path.exists(image):
        d = open(image, "rb").read()
        link = 0xffffff8008080000
        o = d.index(b"mediatek,mt6765-dvfsrc\0") - 64
        dvd = struct.unpack("<Q", d[o + 192:o + 200])[0]
        cfg = struct.unpack("<Q", d[dvd - link + 32:dvd - link + 40])[0]
        for k in range(5):
            ptr, cnt = struct.unpack("<QI", d[cfg - link + 16 * k:cfg - link + 16 * k + 12])
            regs = [struct.unpack("<II", d[ptr - link + 8 * i:ptr - link + 8 * i + 8]) for i in range(cnt)]
            assert regs == tables["type2" if k == 2 else "common"], k
        print("  dvfsrc tables match the stock Image")
    assert "#define B6_SPM_ARGS_SPMFW_IDX\t\t0" in src and "#define B6_SPMFW_IDX_MAX\t\t3" in src
    assert "idx > B6_SPMFW_IDX_MAX" in code and 'strncmp(cmd, "spmfw ", 6)' in code
    assert re.search(r'debugfs_create_file\("spm", 0600,', code)
    # P3: MCDI mailbox: only slots 7 (AVAIL_CPU_MASK) and 17 (AP_READY) are written, mailbox 3 only
    assert "#define B6_MCDI_MBOX\t\t0x10480000" in code
    writes = re.findall(r"writel\(([^;]*)\);", code)
    # P7 writes: SSPM mailbox 1 (SPM_SUSPEND slots and IRQ bit), GICD enable bits, TOPRGU restart/mode with keys;
    # the SPM registers are only read
    p7w = ["B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl + 4", "buf[i], b6pm_mbox1 + 4 * (B6_SSPM_SLOT_SPM + i)",
           "B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl", "B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl + 4",
           "b6pm_gic_saved[i] & ~keep[i], b6pm_gicd + B6_GICD_ICENABLER + 4 * i",
           "keep[i], b6pm_gicd + B6_GICD_ISENABLER + 4 * i",
           "~b6pm_gic_saved[i], b6pm_gicd + B6_GICD_ICENABLER + 4 * i",
           "b6pm_gic_saved[i], b6pm_gicd + B6_GICD_ISENABLER + 4 * i",
           "B6_TOPRGU_RST_KEY, b6pm_toprgu + B6_TOPRGU_RST",
           "b6pm_susp_wdt_mode | B6_TOPRGU_MODE_EN | B6_TOPRGU_MODE_KEY, b6pm_toprgu",
           "(b6pm_susp_wdt_mode & ~B6_TOPRGU_MODE_EN) | B6_TOPRGU_MODE_KEY, b6pm_toprgu",
           "B6_TOPRGU_RST_KEY, b6pm_toprgu + B6_TOPRGU_RST",
           "b6pm_susp_wdt_mode | B6_TOPRGU_MODE_KEY, b6pm_toprgu",
           "b6pm_pins_saved[2] & ~B6_GPIO_BITS_81_84, b6pm_gpio + B6_GPIO_DOUT_64_95",
           "b6pm_pins_saved[1] | B6_GPIO_BITS_81_84, b6pm_gpio + B6_GPIO_DIR_64_95",
           "b6pm_pins_saved[0] & ~B6_GPIO_MODE_81_84_MASK, b6pm_gpio + B6_GPIO_MODE_81_84",
           "b6pm_pins_saved[0], b6pm_gpio + B6_GPIO_MODE_81_84",
           "b6pm_pins_saved[1], b6pm_gpio + B6_GPIO_DIR_64_95",
           "b6pm_pins_saved[2], b6pm_gpio + B6_GPIO_DOUT_64_95",
           "readl(w + B6_GPIO_DOUT) & ~BIT(pin % 32), w + B6_GPIO_DOUT",
           "readl(w + B6_GPIO_DOUT) | BIT(pin % 32), w + B6_GPIO_DOUT",
           "b6pm_spi5_saved[2] & ~B6_GPIO_BITS_SPI5, b6pm_gpio + B6_GPIO_DOUT_96_127",
           "b6pm_spi5_saved[1] | B6_GPIO_BITS_SPI5, b6pm_gpio + B6_GPIO_DIR_96_127",
           "b6pm_spi5_saved[0] & ~B6_GPIO_MODE_SPI5_MASK, b6pm_gpio + B6_GPIO_MODE_96_103",
           "b6pm_spi5_saved[0], b6pm_gpio + B6_GPIO_MODE_96_103",
           "b6pm_spi5_saved[1], b6pm_gpio + B6_GPIO_DIR_96_127",
           "b6pm_spi5_saved[2], b6pm_gpio + B6_GPIO_DOUT_96_127"]
    assert not any("b6pm_spm," in w or "b6pm_spm +" in w for w in writes)
    assert sorted(writes) == sorted(["mask, b6pm_mbox + 4 * B6_MCDI_AVAIL_CPU_MASK", "1, b6pm_mbox + 4 * B6_MCDI_AP_READY",
                                     "1, b6pm_mbox + 4 * (B6_MCDI_CLUSTER0_CAN_POWER_OFF + c)"] + p7w), writes
    # P6: CLUSTER_x_CAN_POWER_OFF (slots 0/1) only after ready, from the last idle core of the cluster
    assert "#define B6_MCDI_CLUSTER0_CAN_POWER_OFF\t0" in code and "#define B6_MCDI_CLUSTERS\t2" in code
    pmn = code[code.index("static int b6pm_cpu_pm("):code.index("static struct notifier_block b6pm_cpu_pm_nb")]
    assert "if (c >= B6_MCDI_CLUSTERS)" in pmn and ">= b6pm_cl_online(c) && READ_ONCE(b6pm_mcdi_ready)" in pmn
    assert "!atomic_read(&b6pm_cl_busy[c])" in pmn
    # cpuidle paused from bring-up prepare until online (stock MCDI pause), not in suspend/resume
    prep = code[code.index("static int b6pm_hp_prepare("):code.index("static int b6pm_hp_update(")]
    assert "if (!cpuhp_tasks_frozen && !b6pm_idle_paused) {\n\t\tcpuidle_pause();" in prep
    upd2 = code[code.index("static int b6pm_hp_update("):]
    upd2 = upd2[:upd2.index("\n}\n")]
    assert "cpuidle_resume();" in upd2 and code.count("cpuidle_pause();") == 1 and code.count("cpuidle_resume();") == 1
    assert '"b6pm/mcdi:dead", b6pm_hp_prepare,' in code
    upd = code[code.index("static int b6pm_hp_update("):]
    assert upd.index("b6pm_hp_done(cpu);") < upd.index("b6pm_mcdi_mask();")
    assert "case CPU_PM_ENTER_FAILED:" in pmn and "case CPU_PM_EXIT:" in pmn
    assert "cpu_pm_register_notifier(&b6pm_cpu_pm_nb);" in code
    assert "#define B6_MCDI_AVAIL_CPU_MASK\t7" in code and "#define B6_MCDI_AP_READY\t17" in code
    assert code.count("ioremap(") == 9 and "ioremap(B6_MCDI_MBOX, 4 * B6_MCDI_SLOTS)" in code
    assert "ioremap(B6_DVFSRC_BASE, B6_DVFSRC_SIZE)" in code and "#define B6_DVFSRC_SIZE\t\t0x700" in code
    assert re.search(r'debugfs_create_file\("dvfsrc", 0600,', code)
    # P2: clock off only for the allowlisted, unused PLLs
    assert 'b6pm_clk_allow[] = { "mfgpll", "mmpll" };' in code
    assert code.count("__clk_lookup(") == 3 and "__clk_lookup(b6pm_clk_allow[i])" in code
    assert "__clk_lookup(b6pm_i2c_clk_names[i])" in code	# P7: prepare/enable only, never switched off
    assert re.search(r'debugfs_create_file\("clkoff", 0600,', code)
    patch = open(os.path.join(REPO, "mainline", "patches", "0021-misc-b6-pm-kconfig.patch")).read()
    assert "+config B6_PM" in patch and "+obj-$(CONFIG_B6_PM)\t\t+= b6-pm.o" in patch
    assert 'cp "$REPO/mainline/drivers/b6-pm.c" "$KSRC/drivers/misc/"' in open(os.path.join(REPO, "mainline", "build.sh")).read()
    assert "CONFIG_B6_PM=y" in open(os.path.join(REPO, "mainline", "b6.config")).read().splitlines()
    # Idle: MCDI core-off state in the DT, disabled at boot (patch 0022), no cluster/SODI state yet
    dts = open(os.path.join(REPO, "mainline", "dts", "mt6765.dtsi")).read()
    assert dts.count("cpu-idle-states = <&CPU_SLEEP &CLUSTER_SLEEP>;") == 8
    for label, param in (("CPU_SLEEP: cpu-sleep {", "<0x00010001>"), ("CLUSTER_SLEEP: cluster-sleep {", "<0x01010001>")):
        st = dts[dts.index(label):]
        st = st[:st.index("};")]
        assert "arm,psci-suspend-param = %s;" % param in st and "local-timer-stop;" in st and "b6,default-off;" in st
    assert not re.search(r"psci-suspend-param = <0x0101000[2-5]>", dts)
    # cpuidle_find_deepest_state (s2idle) needs a strictly larger exit latency for the deeper state
    lat = {n: int(re.search(r"exit-latency-us = <(\d+)>", dts[dts.index(n):]).group(1))
           for n in ("CPU_SLEEP: cpu-sleep {", "CLUSTER_SLEEP: cluster-sleep {")}
    assert lat["CLUSTER_SLEEP: cluster-sleep {"] > lat["CPU_SLEEP: cpu-sleep {"], lat
    assert 'compatible = "mediatek,mt6765-timer";' in dts
    p22 = open(os.path.join(REPO, "mainline", "patches", "0022-cpuidle-dt-default-off.patch")).read()
    assert '+\tif (of_property_read_bool(state_node, "b6,default-off"))' in p22
    assert "+\t\tidle_state->flags |= CPUIDLE_FLAG_OFF;" in p22
    # P7: SPM suspend as "deep", stock values (V1 trace kmod/b6spmtrace, stock mtk_spm_suspend.c / sspm pin table)
    for define, val in (("B6_SIP_SPM_SUSPEND_ARGS", "0xC2000220"), ("B6_SIP_SPM_GET_PWR_CTRL_ARGS", "0xC200022B"),
                        ("B6_SPM_ARGS_PCM_WDT", "8"), ("B6_SPM_PWR_CTRL_SUSPEND", "17"), ("B6_PW_WAKE_SRC", "12"),
                        ("B6_SPM_SUSPEND_FLAGS", "0x80098"), ("B6_PSCI_STATE_SUSPEND", "0x01010005"),
                        ("B6_SSPM_MBOX1", "0x10460000"), ("B6_SSPM_MBOX1_CTRL", "0x10461000"),
                        ("B6_SSPM_SLOT_SPM", "2"), ("B6_SSPM_BIT_SPM", "BIT(1)"), ("B6_SSPM_SPM_WORDS", "8"),
                        ("B6_GIC_SPI_EINT", "171"), ("B6_GIC_SPI_SPM", "181"), ("B6_TOPRGU_MODE_KEY", "0x22000000"),
                        ("B6_TOPRGU_RST_KEY", "0x1971")):
        assert re.search(r"#define %s\s+%s(?!\w)" % (define, re.escape(val)), code), define
    assert (0x8 | 0x10 | 0x80 | 0x80000) == 0x80098	# DIS_VCORE_DVS|DIS_VCORE_DFS|DIS_ATF_ABORT|SUSPEND_OPTION
    enter = code[code.index("static int b6pm_spm_enter("):code.index("static const struct platform_suspend_ops")]
    order = ["B6_SIP_SPM_GET_PWR_CTRL_ARGS", "B6_SPM_ARGS_PCM_WDT, 1,", "b6pm_gic_mask()",
             "b6pm_sspm_spm(B6_SSPM_SPM_SUSPEND", "B6_SIP_SPM_SUSPEND_ARGS", "cpu_suspend(0, b6pm_spm_finisher)",
             "b6pm_wake_regs[i].off", "b6pm_sspm_spm(B6_SSPM_SPM_RESUME", "b6pm_gic_restore()",
             "B6_SPM_ARGS_PCM_WDT, 0, 0"]
    pos = [enter.index(o) for o in order]
    assert pos == sorted(pos), order
    # no sleep when the SSPM did not take the suspend command
    assert "if (b6pm_susp_ipi[0]) {" in enter and enter.index("if (b6pm_susp_ipi[0]) {") < enter.index("cpu_suspend(")
    # the watchdog is stopped unless "wdt keep", and restored with its old mode
    assert "if (b6pm_susp_wdt_keep)\n\t\twritel(b6pm_susp_wdt_mode | B6_TOPRGU_MODE_EN | B6_TOPRGU_MODE_KEY," in enter
    assert "else if (b6pm_susp_wdt_mode & B6_TOPRGU_MODE_EN)" in enter
    assert enter.count("writel(b6pm_susp_wdt_mode | B6_TOPRGU_MODE_KEY, b6pm_toprgu);") == 1
    # I2C2 multi-channel DMA mode restored after the wake (stock mt_i2c_resume_noirq), clocks on around the SiP call
    for define, val in (("B6_SIP_I2C_SEC_WRITE", "0xC20002A0"), ("B6_I2C2_ID", "2"),
                        ("B6_I2C_V2_OFFSET_MULTI_DMA", "0xf8c"), ("B6_I2C_SHADOW_REG_MODE", "0x2")):
        assert re.search(r"#define %s\s+%s(?!\w)" % (define, re.escape(val)), code), define
    assert "arm_smccc_smc(B6_SIP_I2C_SEC_WRITE, B6_I2C2_ID, B6_I2C_V2_OFFSET_MULTI_DMA, B6_I2C_SHADOW_REG_MODE, 0, 0, 0," in code
    rest = code[code.index("static void b6pm_i2c2_restore("):code.index("static int b6pm_spm_finisher(")]
    assert rest.index("clk_enable(") < rest.index("arm_smccc_smc(") < rest.index("clk_disable(")
    assert 'b6pm_i2c_clk_names[] = { "ifr_i2c_ap", "ifr_ap_dma" };' in code
    assert enter.index("b6pm_sspm_spm(B6_SSPM_SPM_RESUME") < enter.index("b6pm_i2c2_restore();")
    # pin parking as the stock mt_i2c_pll_suspend: pins 81-84 (mainline pinctrl-mt6765: MODE 0x300 + 0x10 per 8 pins,
    # 4 bits; DIR 0x0 / DOUT 0x100 + 0x10 per 32 pins, 1 bit)
    for define, val in (("B6_GPIO_BASE", "0x10005000"), ("B6_GPIO_MODE_81_84", "0x3a0"),
                        ("B6_GPIO_MODE_81_84_MASK", "0x000ffff0"), ("B6_GPIO_DIR_64_95", "0x020"),
                        ("B6_GPIO_DOUT_64_95", "0x120"), ("B6_GPIO_BITS_81_84", "0x001e0000")):
        assert re.search(r"#define %s\s+%s(?!\w)" % (define, re.escape(val)), code), define
    pins = range(81, 85)
    assert 0x300 + 0x10 * (81 // 8) == 0x3a0 and sum(0xf << (4 * (p % 8)) for p in pins) == 0x000ffff0
    assert 0x10 * (81 // 32) == 0x20 and sum(1 << (p % 32) for p in pins) == 0x001e0000
    park = code[code.index("static void b6pm_pins_park("):code.index("static void b6pm_pins_restore(")]
    pw = re.findall(r"writel\([^;]*(B6_GPIO_\w+)\);", park)	# output low first, then direction, then GPIO mode
    assert pw == ["B6_GPIO_DOUT_64_95", "B6_GPIO_DIR_64_95", "B6_GPIO_MODE_81_84"], pw
    assert enter.index("b6pm_gic_mask()") < enter.index("b6pm_pins_park();") < enter.index("b6pm_sspm_spm(B6_SSPM_SPM_SUSPEND")
    assert enter.index("b6pm_i2c2_restore();") < enter.index("b6pm_pins_restore();") < enter.index("b6pm_gic_restore()")
    # test switch "low": only GPIO20 (frontlight enable) and GPIO72 (touch/ICN6211 supply), never the EPD PMIC's
    # pins (19, 43, 45); only outputs that are high; inside the parking; the snapshot only reads
    assert "static const u8 b6pm_low_pins[] = { 20, 72, 28, 87, 172, 174 };" in code
    # SPI5 test switch: mode register of pins 96-103 (4 bits each), bits of 97, 98, 101, 102; output low before GPIO mode
    assert 0x300 + 0x10 * (96 // 8) == 0x3c0 and sum(0xf << 4 * (p - 96) for p in (97, 98, 101, 102)) == 0x0ff00ff0
    assert sum(1 << (p - 96) for p in (97, 98, 101, 102)) == 0x66
    for define, val in (("B6_GPIO_MODE_96_103", "0x3c0"), ("B6_GPIO_MODE_SPI5_MASK", "0x0ff00ff0"),
                        ("B6_GPIO_DIR_96_127", "0x030"), ("B6_GPIO_DOUT_96_127", "0x130"), ("B6_GPIO_BITS_SPI5", "0x00000066")):
        assert re.search(r"#define %s\s+%s(?!\w)" % (define, re.escape(val)), code), define
    spi = code[code.index("static void b6pm_spi5_apply("):code.index("static void b6pm_spi5_restore(")]
    assert re.findall(r"writel\([^;]*(B6_GPIO_\w+)\);", spi) == ["B6_GPIO_DOUT_96_127", "B6_GPIO_DIR_96_127", "B6_GPIO_MODE_96_103"]
    assert "static bool b6pm_spi5_park, b6pm_spi5_parked;" in code	# default: keep
    # rails test file: only these LDOs (OP_EN addresses from MediaTek's upmu_hw.h), never SoC, DRAM or crystal rails
    rails = dict(re.findall(r'\{ "(\w+)", (0x[0-9a-f]+) \}', code[code.index("} b6pm_rails[] = {"):code.index("static struct regmap *b6pm_pmic(")]))
    assert rails == {"vaux18": "0x191e", "vaud28": "0x1932", "vio28": "0x1946", "vemc": "0x198a", "vusb33": "0x199e",
                     "vmodem": "0x1590"}, rails
    assert "#define B6_PMIC_OP_CFG\t\t\t6" in code
    # user SRCLKEN0 = bit 1 of OP_EN / OP_CFG (upmu_hw.h: *_HW0_OP_EN_SHIFT 1; bit 0 is the software user)
    assert re.search(r"#define B6_PMIC_HW0\s+BIT\(1\)", code)
    rw = code[code.index("static ssize_t b6pm_rails_write("):code.index("static const struct file_operations b6pm_rails_fops")]
    assert len(re.findall(r"regmap_update_bits\(map, [^;]*B6_PMIC_HW0", rw)) == 3 and not re.search(r"regmap_update_bits\(map, [^;]*, 1, ", rw)
    # MT6371 backlight block: only BL_EN bit 6 (mainline mt6370-backlight.c: MT6370_REG_BL_EN 0x1A0, MT6370_BL_EN_MASK)
    assert re.search(r"#define B6_MT6370_BL_EN\s+0x1a0", code) and re.search(r"#define B6_MT6370_BL_EN_MASK\s+BIT\(6\)", code)
    assert len(re.findall(r"regmap_update_bits\(b6pm_subpmic\(\)", code)) == 1
    for define, val in (("B6_GPIO_DIR", "0x000"), ("B6_GPIO_DOUT", "0x100"), ("B6_GPIO_DIN", "0x200")):
        assert re.search(r"#define %s\s+%s(?!\w)" % (define, re.escape(val)), code), define
    low = code[code.index("static void b6pm_low_apply("):code.index("static void b6pm_low_restore(")]
    assert "!(readl(w + B6_GPIO_DIR) & BIT(pin % 32))" in low and "!(readl(w + B6_GPIO_DOUT) & BIT(pin % 32))" in low
    assert low.index("continue;") < low.index("writel(") < low.index("b6pm_low_done |= BIT(i);")
    snap = code[code.index("static void b6pm_gpio_snapshot("):code.index("static int b6pm_spm_finisher(")]
    assert "writel" not in snap
    assert (enter.index("b6pm_pins_park();") < enter.index("b6pm_low_apply();") < enter.index("b6pm_gpio_snapshot();")
            < enter.index("b6pm_sspm_spm(B6_SSPM_SPM_SUSPEND"))
    assert enter.index("b6pm_i2c2_restore();") < enter.index("b6pm_low_restore();") < enter.index("b6pm_pins_restore();")
    wr = code[code.index("static ssize_t b6pm_susp_write("):]
    assert re.findall(r'"low (\w+)"', wr) == ["none"] and "b6pm_low_pins[i] != v" in wr	# only listed pins
    # the SPM interrupt stays masked (no polarity set on mainline: pending all the time, #131)
    mask_fn = code[code.index("static void b6pm_gic_mask("):code.index("static void b6pm_gic_restore(")]
    assert "keep[1 + B6_GIC_SPI_EINT / 32]" in mask_fn and "B6_GIC_SPI_SPM" not in mask_fn
    assert "psci_ops.cpu_suspend(B6_PSCI_STATE_SUSPEND, __pa_symbol(cpu_resume))" in code
    assert "readl_poll_timeout_atomic(b6pm_mbox1_ctrl + 4," in code
    assert ".valid = suspend_valid_only_mem," in code and "suspend_set_ops(&b6pm_spm_ops);" in code
    assert "if (!READ_ONCE(b6pm_dvfsrc_started))" in code
    # MCDI cluster-off notices stay off during the SPM suspend
    assert "!atomic_read(&b6pm_cl_busy[c]) && !READ_ONCE(b6pm_spm_suspending)" in code
    # s2idle stays the default: "deep" is opt-in
    assert "mem_sleep_default=s2idle" in open(os.path.join(REPO, "mainline", "build.sh")).read()
    # wake status registers as stock __spm_get_wakeup_status, R12 names as stock wakesrc_str
    for name, off in (("r12", "0x608"), ("timer_out", "0x420"), ("req_sta", "0x17c"), ("event_reg", "0x424")):
        assert '{ "%s", %s }' % (name, off) in code, name
    assert '[6] = "EINT_EVENT_B"' in code and '[0] = "PCM_TIMER"' in code and '[13] = "PCM_WDT_WAKEUP_B"' in code
    print("b6-pm self-test OK")


if __name__ == "__main__":
    main()
