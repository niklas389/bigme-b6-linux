#!/usr/bin/env python3
"""Static self-test for WiFi steps W1/W3a/W3b (docs/wifi-mainline.md): mainline/drivers/b6-consys.c, the CONN power-domain
patch (0017), the TOPRGU reset patch (0018) and the device tree.
- driver: no MMIO writes of its own (readl only); power-on order as the stock driver (VCN18, VCN33, VCN28, MCU reset,
  power domain); CONNSYS registers read only after the power domain is on; off in reverse;
- supplies: stock fixed voltages, min == max;
- power domain: stock CONN values; bus-protection steps as clk-mt6765-pg.c;
- DT: the CONNSYS node carries no "consys" label (the stock dtbo_a overlay targets that label);
- W3b: BTIF writes only to the BTIF block; the WMT command sequence equals the stock cold start (W2 trace);
  STP framing (header checksum, CRC-16 little endian, ack frames) reproduces frames captured from the stock driver."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def crc16(data, crc=0):
    """Linux lib/crc16.c (poly 0x8005 reflected)"""
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def stp(payload, seq, ack):
    """full STP frame as built by stp_send()"""
    h = [0x80 | (seq << 3) | ack, 0x40 | (len(payload) >> 8), len(payload) & 0xff]
    h.append(sum(h) & 0xff)
    return bytes(h) + payload + crc16(payload).to_bytes(2, "little")


# WMT commands of the stock cold start after REG_READ x3 and the PDA patch (W2 trace, work/device/w2c)
W2_CMDS = ["01 07 01 00 04", "01 04 01 00 04", "01 04 05 00 03 db 0e 68 01", "01 04 01 00 04",
           "01 02 05 00 11 65 67 00 00", "01 02 01 00 12", "01 10 02 00 15 01", "01 02 04 00 10 03 c0 0e",
           "01 14 01 00 01", "01 14 01 00 03", "01 10 04 00 1e 00 00 00", "01 10 04 00 1f 00 00 00",
           "01 10 04 00 20 00 00 00", "01 05 02 00 02 02"]
# frames sent by the stock driver in full STP mode (W2 trace): (seq, ack, frame)
W2_FRAMES = [(0, 7, "87 40 05 cc 01 04 01 00 04 6c f3"), (7, 6, "be 40 08 06 01 10 04 00 1e 00 00 00 d7 a1"),
             (0, 7, "87 40 08 cf 01 10 04 00 1f 00 00 00 d6 5d"), (2, 1, "91 40 06 d7 01 05 02 00 02 02 4c c8"),
             (0, 0, "80 40 05 c5 01 03 01 00 01 ad 84")]
W2_RX = ["89 40 05 ce 02 02 01 00 00 29 b8", "87 40 06 cd 02 03 02 00 00 02 c5 9b"]


def check_w3b(code):
    cmds = [" ".join("%02x" % int(x, 16) for x in m.split(","))
            for m in re.findall(r'WMT\("[^"]+", \d+, ([0-9a-fx, ]+)\);', code)]
    assert cmds == W2_CMDS, cmds
    seq = re.findall(r'WMT\("([^"]+)"', code)
    assert seq.index("SET_STP") < seq.index("QUERY_STP full")
    w = code[code.index("static int wmt_bringup"):code.index("static void consys_off")]
    assert w.index("wmt_patch(c, evt)") < w.index('WMT("RESET"') and w.index('"SET_STP"') < w.index("c->stp_full = true")
    assert "0x01, 0x03" not in w                              # no PSM
    for x in ("{ 0x01, 0x08, 0x10, 0x00, 0x02, 0x01, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0 }",
              "0x80000008, 0x80000000, 0x80000004"):
        assert x in w, x
    pt = code[code.index("static int wmt_patch"):code.index("static int wmt_time")]
    assert "0x2f, 0x02, 0x02, 0x00 }" in pt and "size + PDA_HDR_LEN" in pt and "PDA_FRAG" in pt
    assert re.search(r"#define MCU_PATCH_HDR_LEN\s+30\b", code) and re.search(r"#define PDA_FRAG\s+1000\b", code)
    # framing in the driver
    sd = code[code.index("static int stp_send"):code.index("static bool evt_pending")]
    assert "0x80 | (c->tx_seq << 3) | ((c->rx_expect - 1) & 7)" in sd
    # seq advances per full-mode data frame, the ack is checked against the frame just sent
    assert sd.index("c->txl[seq] = 4 + len + 2;") < sd.index("c->tx_seq = (seq + 1) & 7;") < sd.index("btif_tx(c, h, c->txl[seq])")
    assert "c->tx_mode = 2;" in code and "h[1] = (type << 4) | ((len >> 8) & 0x0f);" in sd
    assert "(h[0] + h[1] + h[2]) & 0xff : 0" in sd and "c->stp_full ? crc16(0, p, len) : 0" in sd
    # window and acks: the driver's arithmetic, modelled
    assert "if (((ack - c->tx_una) & 7) < stp_inflight(c)) {\n\t\tc->tx_una = (ack + 1) & 7;" in code
    for una in range(8):
        for n in range(8):
            for ack in range(8):
                hit = ((ack - una) & 7) < n
                open_ = [(una + i) & 7 for i in range(n)]
                assert hit == (ack in open_)
                if hit:
                    assert ((una + n - (ack + 1)) & 7) == len(open_) - open_.index(ack) - 1
    assert re.search(r"#define STP_WINDOW\s+7\b", code)
    lw = code[code.index("static int stp_lock_window"):code.index("static int stp_send(")]
    assert lw.index("mutex_unlock(&c->tx_lock);") < lw.index("wait_event_timeout")     # rx_work needs the lock for acks
    ak = code[code.index("static int stp_send_ack"):code.index("static void stp_deliver")]
    assert "0x80 | ack, 0, 0, 0" in ak and "f[3] = f[0];" in ak
    assert "crc16(0, c->pbuf, len) != get_unaligned_le16(c->pbuf + len)" in code
    # framing model vs frames of the stock driver
    for s_, a, f in W2_FRAMES:
        fb = bytes.fromhex(f)
        assert stp(fb[4:-2], s_, a) == fb, f
    for f in W2_RX:
        fb = bytes.fromhex(f)
        assert crc16(fb[4:-2]) == int.from_bytes(fb[-2:], "little") and sum(fb[:3]) & 0xff == fb[3], f
    # BTIF: PIO only, stock init values
    bs = code[code.index("static int btif_start"):code.index("static void btif_stop")]
    for x in ("writel(0, c->btif + BTIF_FAKELCR)", "BTIF_HANDSHAKE, BIT(0)", "BTIF_TRI_LVL_VAL",
              "btif_clr(c, BTIF_DMA_EN, BTIF_DMA_EN_TX | BTIF_DMA_EN_RX)", "btif_set(c, BTIF_IER, BTIF_IER_RXFEN)"):
        assert x in bs, x
    assert re.search(r"#define BTIF_TRI_LVL\s+0x60\b", code) and re.search(r"#define BTIF_LSR\s+0x14\b", code)


def main():
    src = rd("mainline", "drivers", "b6-consys.c")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    for bad in ("iowrite", "regmap_write", "regulator_set_voltage", "reset_control_reset"):
        assert bad not in code, bad
    # MMIO writes outside the BTIF block: only the two MCU config writes of W3a (ROM delsel, EMI control bits)
    writes = re.findall(r"write[lb]\(([^;]*)\);", code)
    rxd = [w for w in writes if "c->rxd" in w]
    assert rxd and all(re.search(r"c->rxd \+ RXD_\w+$", w) for w in rxd), rxd
    mcu = [w for w in writes if "c->btif" not in w and "c->rxd" not in w]
    assert len(mcu) == 2 and all(w.endswith("c->mcu + MCU_ROM_DELSEL") or w.endswith("c->mcu + MCU_SW_IRQ")
                                 for w in mcu), mcu
    assert all(re.search(r"c->btif \+ (reg|BTIF_\w+)\)?$", w) for w in writes if "c->btif" in w), writes
    check_w3b(code)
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
    # fault record (2026-12-25): a second chip ID failure in a row keeps the power state; the diagnosis only
    # reads, and only SPM power status / CONN power control, infracfg bus protection, TOPRGU software resets
    diag = code[code.index("static void consys_diag"):code.index("static void consys_id_result")]
    assert sorted(set(re.findall(r"readl\(([^)]*)\)", diag))) == sorted(
        ["c->spm + DIAG_SPM_PWR_STA", "c->spm + DIAG_SPM_PWR_STA_2ND", "c->spm + DIAG_SPM_CONN_PWR_CON",
         "c->infra + DIAG_INFRA_PROT", "c->infra + DIAG_INFRA_PROT_STA", "c->infra + DIAG_INFRA_PROT1",
         "c->infra + DIAG_INFRA_PROT1_STA", "c->rgu + DIAG_RGU_SWSYSRST"]), diag
    assert "c->misc" not in diag and "c->mcu" not in diag      # CONNSYS registers only from the cached values
    want = {"DIAG_SPM": 0x10006000, "DIAG_SPM_PWR_STA": 0x180, "DIAG_SPM_PWR_STA_2ND": 0x184,
            "DIAG_SPM_CONN_PWR_CON": 0x32c, "DIAG_INFRA": 0x10001000, "DIAG_INFRA_PROT": 0x220,
            "DIAG_INFRA_PROT_STA": 0x228, "DIAG_INFRA_PROT1": 0x250, "DIAG_INFRA_PROT1_STA": 0x258,
            "DIAG_RGU": 0x10007000, "DIAG_RGU_SWSYSRST": 0x18}
    for k, v in want.items():
        m = re.search(r"#define %s\s+(0x[0-9a-f]+)\b" % k, code)
        assert m and int(m.group(1), 16) == v, k
    pd = rd("mainline", "patches", "0017-pmdomain-mediatek-add-mt6765-conn.patch")
    assert ".ctl_offs = 0x032c" in pd and ".pwr_sta_offs = 0x0180" in pd and "0x0228" in pd and "0x0258" in pd
    assert not re.search(r"write[lb]\([^;]*c->(spm|infra|rgu)", code)
    idr = code[code.index("static void consys_id_result"):code.index("static void consys_off")]
    assert "c->id_fails = 0" in idr and "c->id_fails < 2" in idr and "c->fault_total == 1" in idr
    assert "consys_id_result(c, c->ip_ver == IP_VER_MT6765)" in on
    # user space: sysfs attribute "fault" + change uevent at the fault's begin and end
    assert "DEVICE_ATTR_RO(fault)" in code and "&dev_attr_fault.attr" in code
    assert idr.count("consys_fault_event(c, false)") == 1 and idr.count("consys_fault_event(c, true)") == 1
    assert "kobject_uevent_env(&c->dev->kobj, KOBJ_CHANGE, env)" in code
    assert 'debugfs_create_file("fault", 0400' in code and "module_param(id_fail_test, bool, 0644)" in code
    # the resume path repeats a power-on without the chip ID once; a standing fault gets one attempt per wake
    nt = code[code.index("case PM_POST_SUSPEND"):]
    assert re.search(r"for \(i = 0; i < 2; i\+\+\) \{\s+if \(consys_on\(c, 1\)\)", nt)
    assert "if (!c->id_fails || c->id_fails > 2)\n\t\t\t\t\tbreak;" in nt
    dbg = code[code.index("static ssize_t ids_read"):code.index("static int consys_get")]
    stop = code[code.index("static void wifi_stop_locked"):code.index("static void wifi_work_fn")]
    assert code[code.index("static ssize_t ids_read"):].count("readl(") == stop.count("readl(") == 1
    # WiFi off with Bluetooth on: the firmware's ready bit decides about the power cycle, read only while on
    assert "if (c->on && c->wifi_used && c->conn_on) {" in stop and "c->wifi_used = v & CONN_ON_MISC_N9_RDY;" in stop
    # LE commands the chip has but does not list (Linux's LE event mask depends on them)
    ff = code[code.index("static void bt_fix_features"):]
    ff = ff[:ff.index("\n}\n")]
    assert "case HCI_OP_READ_LOCAL_COMMANDS:" in ff and "rc->commands[27] |= 0xff;" in ff and "len >= sizeof(*rc)" in ff
    # no Bluetooth start without an address; writing one starts what waited for it
    assert "!c->bt_on && bacmp(&c->bdaddr, BDADDR_ANY)" in code
    st = code[code.index("static ssize_t bt_address_store"):]
    assert "queue_work(system_long_wq, &c->bt_work);" in st[:st.index("return len;")]
    assert "readl(" not in dbg   # debugfs reads only cached values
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
    found = [f for f in found if f[0] not in ("ldo-vmch", "ldo-vmc")]      # SD card: test_b6_sdcard.py
    assert {n: (int(a), int(b)) for n, a, b in found} == {k: (v, v) for k, v in want.items()}, found
    assert "regulator-always-on" not in regs and "regulator-boot-on" not in regs
    node = dts[dts.index("wifi-consys@18002000 {") - 40:]
    assert not re.search(r"\bconsys:\s*wifi-consys", node[:80])
    node = node[node.index("wifi-consys@18002000 {"):]
    node = node[:node.index("};")]
    for x in ("<0 0x1100c000 0 0x1000>,", "<0 0x11000900 0 0x80>;", 'reg-names = "mcu", "top-misc", "btif", "btif-rx-dma";',
              "interrupts = <GIC_SPI 71 IRQ_TYPE_LEVEL_LOW>, <GIC_SPI 133 IRQ_TYPE_LEVEL_LOW>;",
              "clocks = <&infracfg CLK_IFR_BTIF>, <&infracfg CLK_IFR_AP_DMA>;",
              'compatible = "bigme,b6-consys";', "memory-region = <&consys_mem>;", 'pinctrl-names = "on", "off";', "power-domains = <&spm MT6765_POWER_DOMAIN_CONN>;",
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
    # firmware log rings (stock connsys debug utility, MT6765 connsys_fw_log_parameter): offsets recomputed here
    mcu, mcu_sz, wifi_sz, bt_sz, gps_sz = 64, 16 * 1024, 64 * 1024, 64 * 1024, 32 * 1024
    wifi = mcu + mcu_sz + 32 + 32
    bt = wifi + wifi_sz + 32 + 32
    gps = bt + bt_sz + 32 + 32
    assert "#define CONNLOG_OFF\t\t0x36500" in src and "#define CONNLOG_TOTAL\t\t(192 * 1024)" in src
    assert "#define CONNLOG_WIFI\t\t(CONNLOG_MCU + CONNLOG_MCU_SIZE + 64)" in src and wifi == 16512
    assert gps + 32 + gps_sz <= 192 * 1024
    assert 'memcpy(l + 56, "EMIFWLOG", 8);' in src
    i = src.index("if (load_rom_patches(c))")
    assert src.index("connlog_setup(c);", i) < src.index("return 0;\n", src.index("connlog_setup(c);", i)) and \
        "connlog_setup(c);" in src[i:i + 200], "log rings set up right after the ROM patches, before the MCU boot"
    assert 'debugfs_create_file("fwlog", 0400, c->dbg, c, &fwlog_fops);' in src
    # peek: read-only WMT REG_READ (type 2 = read, as the bring-up reads), bounded, only with WMT up
    pk = src[src.index("static int wmt_peek_word("):src.index("static const struct file_operations peek_fops")]
    assert "{ 0x01, 0x08, 0x10, 0x00, 0x02, 0x01, 0x00, 0x01," in pk
    assert "u8 cmd[20] = { 0x01, 0x08, 0x10, 0x00, 0x02, 0x01, 0x00, 0x01," in src[src.index("static int wmt_bringup("):]
    assert "!n || n > PEEK_MAX || addr & 3" in pk and "#define PEEK_MAX\t(1 << 18)" in src
    assert "c->on != 3 || c->wmt_err || c->wmt_step < 21" in pk and "mutex_lock(&c->lock);" in pk
    assert "0x07" not in pk.split("u8 cmd[20] =")[1].split("};")[0][:30]   # no other opcode
    assert "vfree(c->peek);" in src and 'debugfs_create_file("peek", 0600' in src
    # WiFi off/on: use count; first user runs the full start (with one retry), last user powers CONNSYS off
    g = src[src.index("static int consys_get("):src.index("static int wifi_start_locked(")]
    assert "for (i = 0; i < 2 && c->on != 3; i++) {" in g and "consys_on(c, 3);" in g
    assert "if (!c->users && c->on)\n\t\tconsys_off(c);" in g
    ws = src[src.index("static int wifi_start_locked("):src.index("static void wifi_stop_locked(")]
    assert ws.index("consys_get(c, CONSYS_USER_WIFI)") < ws.index("ret = wifi_on(c);")
    assert ws.index("ret = wifi_on(c);") < ws.index("consys_put(c, CONSYS_USER_WIFI);")
    wt = src[src.index("static void wifi_stop_locked("):src.index("static void wifi_work_fn(")]
    # the WiFi MAC survives an off/on (sleep, rfkill): stored in the DT node before mt76 is removed, only on a change
    km = src[src.index("static void wifi_keep_mac("):src.index("static void wifi_off(")]
    assert "nd->dev.parent == &pdev->dev && is_valid_ether_addr(nd->dev_addr)" in km and "rtnl_lock();" in km
    assert 'prop->name = "local-mac-address";' in km and "of_update_property(np, prop)" in km
    assert "!memcmp(old, mac, ETH_ALEN)" in km and "%pM" not in km          # no MAC in the kernel log
    wo = src[src.index("static void wifi_off("):src.index("static int wifi_on(")]
    assert wo.index("wifi_keep_mac(c);") < wo.index("of_platform_depopulate(c->dev);")
    assert wt.index("wifi_off(c);") < wt.index("consys_put(c, CONSYS_USER_WIFI);")
    ww = src[src.index("static ssize_t wifi_write("):src.index("static ssize_t wifi_read(")]
    assert "wifi_start_locked(c)" in ww and "wifi_stop_locked(c)" in ww and "flush_work(&c->wifi_work);" in ww
    # rfkill: set_block only queues (mt76 removal takes the rfkill core lock), boot state persistent (no sync to
    # the global state), blocked by default, failed start blocks again
    sb = src[src.index("static int wifi_set_block("):src.index("static const struct rfkill_ops wifi_rfkill_ops")]
    assert "queue_work(system_long_wq, &c->wifi_work);" in sb
    assert "mutex_lock" not in sb and "wifi_o" not in sb and "consys_" not in sb
    wf = src[src.index("static void wifi_work_fn("):src.index("static int wifi_set_block(")]
    assert wf.index("mutex_unlock(&c->lock);") < wf.index("rfkill_set_sw_state(c->rfk, true);")
    assert "static bool wifi_boot;" in src and "c->wifi_block = !wifi_boot;" in src
    assert src.index("rfkill_init_sw_state(c->rfk, c->wifi_block);") < src.index("ret = rfkill_register(c->rfk);")
    assert 'rfkill_alloc("b6-consys-wifi", dev, RFKILL_TYPE_WLAN' in src
    off = src[src.index("static void consys_off("):]
    off = off[:off.index("\n}\n")]
    assert off.index("wifi_off(c);") < off.index("regulator_disable(c->vcn18);") and "c->off_time = ktime_get();" in off
    assert "#define CONSYS_OFF_SETTLE_MS\t5" in src
    on = src[src.index("static int consys_on("):]
    assert on.index("msleep(CONSYS_OFF_SETTLE_MS - since);") < on.index("regulator_enable(c->vcn18);")
    # MT6631 datasheet: AVDD18 before AVDD28/AVDD33 on; off in reverse
    assert on.index("regulator_enable(c->vcn18);") < on.index("regulator_enable(c->vcn33);") < \
        on.index("regulator_enable(c->vcn28);")
    assert off.index("regulator_disable(c->vcn33);") < off.index("regulator_disable(c->vcn18);")
    # BTIF RX interrupt off by default (storms on every start); requested only for diagnostics, freed only if requested
    bs = src[src.index("static int btif_start("):src.index("static void btif_stop(")]
    assert "if (c->irq_mode) {" in bs and bs.index("if (c->irq_mode) {") < bs.index("request_irq(")
    assert "c->irq_on = c->irq_mode != 0;" in bs
    st = src[src.index("static void btif_stop("):src.index("static int btif_tx(")]
    assert "if (c->irq_on)\n\t\tfree_irq(" in st
    assert 'sysfs_streq(t, "off")' in src and "irq_high" not in src
    # suspend: CONNSYS powered hangs the resume (#114 wiphy_resume): WiFi off before the sleep, started again after
    # it if still wanted; other users (debug power) still refuse; notifier registered and removed
    pn = src[src.index("static int b6_consys_pm_notify("):src.index("static void b6_consys_remove(")]
    prep = pn[pn.index("case PM_SUSPEND_PREPARE:"):pn.index("case PM_POST_SUSPEND:")]
    assert "case PM_HIBERNATION_PREPARE:" in prep
    assert prep.index("flush_work(&c->wifi_work);") < prep.index("wifi_stop_locked(c);") < prep.index("on = c->on;")
    assert "c->wifi_resume = true;" in prep and "ret = notifier_from_errno(-EBUSY);" in prep
    post = pn[pn.index("case PM_POST_SUSPEND:"):]
    assert "case PM_POST_HIBERNATION:" in post and "if (!READ_ONCE(c->wifi_block))" in post
    # genpd switches every domain on in a system resume and cannot switch CONN off without the supplies: the PM core
    # leaves the device alone (2026-12-27); should the domain be on nevertheless: power-on to the chip ID and off
    # again while CONNSYS is unused, before WiFi's restart is queued (standby drain 2026-12-18)
    pb = src[src.index("static int b6_consys_probe("):src.rindex("static int b6_consys_pm_notify(")]
    assert pb.index("devm_pm_runtime_enable(dev);") < pb.index("dev_pm_syscore_device(dev, true);")
    assert "return !c->spm || (readl(c->spm + DIAG_SPM_PWR_STA) & DIAG_SPM_PWR_STA_CONN);" in src
    cyc = "if (!c->on && conn_domain_on(c)) {\n\t\t\tdev_warn(c->dev, \"CONN domain on after a system sleep: switching it off\\n\");\n\t\t\tfor (i = 0; i < 2; i++) {\n\t\t\t\tif (consys_on(c, 1)) {"
    assert cyc in post and post.index(cyc) < post.index("consys_off(c);") < post.index("if (c->wifi_resume) {")
    off = src[src.index("static void consys_off("):src.index("/* step 6")]
    assert off.index("pm_runtime_put_sync(c->dev);") < off.index("regulator_disable(c->vcn28);")   # domain off first
    assert "queue_work(system_long_wq, &c->wifi_work);" in post and "wifi_start" not in post
    assert "register_pm_notifier(&c->pm_nb);" in src and "unregister_pm_notifier(&c->pm_nb);" in src
    rm = src[src.index("static void b6_consys_remove("):src.index("static void b6_consys_shutdown(")]
    assert rm.index("rfkill_unregister(c->rfk);") < rm.index("cancel_work_sync(&c->wifi_work);")
    check_bt(src, dts)


def ring(size, w, rd):
    """bytes between the pointers as rxd_drain() computes them"""
    n = (w & 0xffff) - (rd & 0xffff)
    return n + size if (w ^ rd) & 0x10000 else n


def check_bt(src, dts):
    """Bluetooth: stock WMT command, DMA channel, HCI device's life around sleep and WiFi (docs/bluetooth.md)"""
    assert "{ 0x01, 0x06, 0x02, 0x00, 0x00, on }" in src
    regs = dict(re.findall(r"#define RXD_(\w+)\s+(0x[0-9a-f]+)\b", src))
    want = {"INT_FLAG": 0x0, "INT_EN": 0x4, "EN": 0x8, "RST": 0xc, "STOP": 0x10, "ADDR": 0x1c, "LEN": 0x24,
            "THRE": 0x28, "WPT": 0x2c, "RPT": 0x30, "ADDR_H": 0x54}
    assert {k: int(regs[k], 16) for k in want} == want
    size, w, r_ = 8192, 0, 0
    for step in (1, 5000, 8192, 3, 8000, 8192, 0, 777):            # the channel's pointers, wrap bit at every turn
        off = (w & 0xffff) + step
        w = (w & 0x10000) ^ (0x10000 if off >= size else 0) | (off % size)
        assert ring(size, w, r_) == step, (step, hex(w), hex(r_))
        r_ = w
    dr = src[src.index("static void rxd_drain("):src.index("static void stp_rx_work(")]
    assert dr.index("writel(RXD_INT_BITS, c->rxd + RXD_INT_EN);") < dr.index("if (!rxd_pending(c))")   # no lost data
    assert "if ((w ^ rd) & RXD_PTR_WRAP)\n\t\t\tn += RXD_SIZE;" in dr
    bt = src[src.index("static int bt_on("):src.index("static void consys_off(")]
    # removed inside the PM notifier chain: the HCI core must not have its own notifier in it
    assert bt.index("HCI_QUIRK_NO_SUSPEND_NOTIFIER") < bt.index("hci_register_dev(hdev)")
    assert "bacmp(&c->bdaddr, BDADDR_ANY)" in bt and "HCI_QUIRK_INVALID_BDADDR" in bt
    off = src[src.index("static void bt_off("):src.index("static int bt_on(")]
    assert off.index("hci_unregister_dev(hdev);") < off.index("c->hdev = NULL;") < off.index("hci_free_dev(hdev);") \
        < off.index("bt_func(c, false);")
    co = src[src.index("static void consys_off("):]
    assert co.index("bt_off(c);") < co.index("wifi_off(c);") < co.index("btif_stop(c);")
    sb = src[src.index("static int bt_set_block("):src.index("static const struct rfkill_ops bt_rfkill_ops")]
    assert "queue_work(system_long_wq, &c->bt_work);" in sb and "mutex_lock" not in sb
    pn = src[src.index("static int b6_consys_pm_notify("):src.index("static void b6_consys_remove(")]
    assert pn.index("flush_work(&c->bt_work);") < pn.index("bt_stop_locked(c);") < pn.index("on = c->on;")
    assert "if (!READ_ONCE(c->bt_block))" in pn
    assert 'c->bt_block = true;' in src and "DEVICE_ATTR(bt_address, 0600" in src and "pr_info" not in src
    # features the chip reports but rejects the commands for; the mode change needs its pause
    assert "case HCI_OP_READ_LOCAL_EXT_FEATURES:" in src and "!rp->status && rp->page == 2" in src
    assert re.search(r"c->stp_full = true;\n\tmsleep\(10\);", src)
    # WiFi again while Bluetooth kept the chip on: power cycle first
    ws = src[src.index("static int wifi_start_locked("):src.index("static int bt_start_locked(")]
    assert ws.index("if (c->on && c->wifi_used) {") < ws.index("consys_off(c);") < ws.index("consys_get(c, CONSYS_USER_WIFI)")
    cfg = rd("mainline", "b6.config")
    for x in ("CONFIG_BT=y", "CONFIG_BT_LE=y", "CONFIG_BT_HIDP=y", "CONFIG_UHID=y", "CONFIG_INPUT_UINPUT=y"):
        assert x + "\n" in cfg, x


print("b6-consys self-test OK")


if __name__ == "__main__":
    main()
