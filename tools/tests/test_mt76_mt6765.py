#!/usr/bin/env python3
"""Static self-test for WiFi step W4 (docs/wifi-mainline.md): the MT6765 variant of mt76 mt7615
(mainline/patches/0020-wifi-mt76-mt7615-mt6765-wmac.patch), the WiFi node and b6-consys' on-demand creation.
- the variant is selected only by the "mediatek,mt6765-wmac" compatible and uses the MT7663 register map;
- every behaviour change is gated by soc_mt6765: no PCIe doorbell write (bus 0xf1484 has no window on the SoC),
  no ROM patch download (done over WMT/BTIF), no "Reset RGU" pulse, no efuse access (default EEPROM instead);
- firmware: the stock WIFI_RAM_CODE_soc1_0_1_1.bin; its trailer parses with mt76's MT7663 layout (when the file
  is present in work/super);
- DT: the WiFi node is a child of the CONNSYS node (not created at boot), 1 MB at 0x18000000, SPI 268;
- b6-consys creates it only after a complete WMT bring-up (power 3, 21 steps, no error)."""
import os
import re
import struct
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def added(patch, fname):
    """added lines of one file in a unified diff"""
    out, cur = [], None
    for line in patch.splitlines():
        if line.startswith("+++ "):
            cur = line.split("/")[-1].split("\t")[0]
        elif cur == fname and line.startswith("+"):
            out.append(line[1:])
    return "\n".join(out)


def main():
    p = rd("mainline", "patches", "0020-wifi-mt76-mt7615-mt6765-wmac.patch")
    files = sorted(set(re.findall(r"^\+\+\+ b/drivers/net/wireless/mediatek/mt76/mt7615/(\S+)", p, re.M)))
    assert files == ["Makefile", "debugfs.c", "dma.c", "eeprom.c", "init.c", "mac.c", "main.c", "mcu.c", "mmio.c", "mt6765.c", "mt7615.h",
                     "pci_init.c", "soc.c"], files
    removed = [l for l in p.splitlines() if l.startswith("-") and not l.startswith("---")]
    # only lines that come back gated (doorbell, ROM patch, RGU reset, reg map choice) are removed
    assert sorted(l[1:].strip() for l in removed) == sorted([
        "/* Clear firmware own via N9 eint */", "mt76_wr(dev, MT_PCIE_DOORBELL_PUSH, MT_CFG_LPCR_HOST_DRV_OWN);",
        "mt76_poll(dev, MT_CONN_ON_MISC, MT_CFG_LPCR_HOST_FW_OWN, 0, 3000);",
        "mt76_wr(dev, MT_PCIE_DOORBELL_PUSH, MT_CFG_LPCR_HOST_DRV_OWN);",
        "ret = mt7663_load_rom_patch(dev, &n9_firmware);", "if (ret)", "return ret;",
        # runtime-pm debugfs switch: also in the gen4m mode
        "if (!mt7615_firmware_offload(dev) || mt76_is_usb(&dev->mt76))",
        "if (is_mt7663(&dev->mt76)) {", "/* Reset RGU */",
        "return mt7615_mmio_probe(&pdev->dev, mem_base, irq, mt7615e_reg_map);",
        "ret = mt76_connac_mcu_set_channel_domain(phy->mt76);", "if (ret)", "goto out;",
        "ret = mt76_connac_mcu_set_rate_txpower(phy->mt76);", "if (ret)", "goto out;",
        "mt76_connac_mcu_set_channel_domain(mphy);", "mt76_connac_mcu_set_rate_txpower(mphy);",
        "if (is_mt7663(&dev->mt76)) {", "mt76_rmw_field(dev, MT_WPDMA_GLO_CFG,",
        "MT_WPDMA_GLO_CFG_TX_BT_SIZE_BIT21, 0x1);", "MT_WPDMA_GLO_CFG_MULTI_DMA_EN, 0x3);",
        "mt7615_mcu_set_eeprom(dev);",
        "dev->ops->hw_scan = NULL;", "dev->ops->cancel_hw_scan = NULL;",
        "wiphy->max_scan_ie_len = IEEE80211_MAX_DATA_LEN;", "if (!mt7615_firmware_offload(dev))",
        "if (!mt7615_firmware_offload(dev) && chfreq != phy->chfreq)",
        # gen4m station mode (W4b step 2): replaced by gated versions
        "if (mt76_is_mmio(&dev->mt76))",
        # power save (2026-12-20): the gen4m mode sends its own profile command
        "if (changed & BSS_CHANGED_PS)", "mt76_connac_mcu_set_vif_ps(&dev->mt76, vif);",
        "if (changed & BSS_CHANGED_ASSOC)",
        "mt7615_mac_wtbl_update(dev, idx,", "MT_WTBL_UPDATE_ADM_COUNT_CLEAR);",
        "mt7615_mac_wtbl_update(dev, msta->wcid.idx,", "MT_WTBL_UPDATE_ADM_COUNT_CLEAR);",
        "debugfs.o trace.o", "phy = mphy->priv;", "err = mt76_connac_mcu_hw_scan(mphy, vif, req);",
        "if (clear) {", "} else if (qid >= MT_TXQ_PSD) {",
        "!(info->flags & IEEE80211_TX_CTL_RATE_CTRL_PROBE)) {",
        "if (info->flags & IEEE80211_TX_CTL_LDPC)",
        # regulatory domain: gen4m's own command first, connac's in the else branch
        "if (mt7615_firmware_offload(phy->dev)) {", "if (mt7615_firmware_offload(dev)) {",
        "if (!mt76_poll(dev, MT_WTBL_UPDATE, MT_WTBL_UPDATE_BUSY, 0, 5000))",
        # block ack by the firmware: BA_DISABLE no longer follows mac80211's TX session alone
        "if (!(info->flags & IEEE80211_TX_CTL_AMPDU))"]), removed

    mmio = added(p, "mmio.c")
    assert 'of_device_is_compatible(pdev->of_node, "mediatek,mt6765-wmac")' in mmio
    assert "dev->soc_mt6765 = true;" in mmio and "mdev->rev = (0x7663 << 16) | (mdev->rev & 0xff);" in mmio
    soc = added(p, "soc.c")
    assert '{ .compatible = "mediatek,mt6765-wmac" },' in soc and "mt7663e_reg_map : mt7615e_reg_map" in soc

    mcu = added(p, "mcu.c")
    # doorbell only when not on the SoC, in both driver-own paths
    assert "if (!dev->soc_mt6765) {\n\t\t\tmt76_wr(dev, MT_PCIE_DOORBELL_PUSH" in mcu
    assert "if (dev->soc_mt6765)\n\t\t\tmt76_wr(dev, MT_CONN_HIF_ON_LPCTL, MT_CFG_LPCR_HOST_DRV_OWN);" in mcu
    assert mcu.count("MT_PCIE_DOORBELL_PUSH") == 2
    # no ROM patch on the SoC
    i = mcu.index("if (dev->soc_mt6765) {\n\t\t/* ROM patch")
    assert mcu.index("n9_firmware = MT6765_FIRMWARE_N9;") > i
    assert mcu.index("mt7663_load_rom_patch(dev, &n9_firmware)") > mcu.index("} else {", i)

    assert "if (is_mt7663(&dev->mt76) && !dev->soc_mt6765) {" in added(p, "pci_init.c")
    ee = added(p, "eeprom.c")
    assert "if (dev->soc_mt6765) {" in ee and "return 0;" in ee       # returns before mt7615_efuse_init
    assert "FIELD_PREP(MT_EE_HW_CONF1_TX_MASK, 1)" in ee and "put_unaligned_le16(0x7663, eep);" in ee
    # DL_TO_EMI regions (feature bit 7, gen4m FW_FEATURE_DL_TO_EMI): copied into the shared memory, not sent
    assert "#define MT6765_FW_FEATURE_DL_TO_EMI	BIT(7)" in mcu and "#define MT6765_EMI_ADDR_MASK		0xffffff" in mcu
    i = mcu.index("if (dev->soc_mt6765 && (buf->feature_set & MT6765_FW_FEATURE_DL_TO_EMI)) {")
    j = mcu.index("mt6765_emi_copy(dev, addr, fw->data + offset, len);", i)
    assert mcu.index("offset += len;\n\t\t\tcontinue;", j) > j
    assert "off >= rmem->size || len > rmem->size - off" in mcu          # bounds against the reserved memory
    assert "if (dev->soc_mt6765)\n\t\tflag &= ~FW_START_DLYCAL;" in mcu   # start option 0 as gen4m
    # quirks: TX power table (+ REG_READ of the CONNAC2 address 0x820c8000) skipped by default, both call sites
    assert "unsigned int mt6765_quirks = MT6765_SKIP_RATE_TXPOWER | MT6765_SKIP_CHAN_DOMAIN | MT6765_SKIP_PM_STATE |\n\t\t\t     MT6765_SKIP_EEPROM | MT6765_FW_SCAN |\n\t\t\t     MT6765_GEN4 | MT6765_HOST_RATE;" in mcu
    # firmware-run scan with gen4m BSS_ACTIVATE_CTRL / SET_RX_FILTER (W4b step 1)
    h, mn, it = added(p, "mt7615.h"), added(p, "main.c"), added(p, "init.c")
    assert "#define MT6765_FW_SCAN\t\t\tBIT(6)" in h
    assert "if (dev->soc_mt6765)\n\t\treturn MT7663_WTBL_SIZE;" in h, "WTBL 32 on the SoC"
    assert "#define MCU_CE_CMD_MT6765_SET_RX_FILTER\t\t0x0a" in mcu and "#define MCU_CE_CMD_MT6765_BSS_ACTIVATE_CTRL\t0x11" in mcu
    i = mcu.index("int mt6765_mcu_bss_activate(")
    body = mcu[i:mcu.index("\n}\n", i)]
    fields = [l.strip() for l in body.split("} __packed req")[0].splitlines() if l.strip().startswith("u8 ")]
    assert fields == ["u8 bss_idx;", "u8 active;", "u8 network_type;\t/* NETWORK_TYPE_AIS = 0 */", "u8 omac_idx;",
                      "u8 addr[ETH_ALEN];", "u8 bmc_wlan_idx;", "u8 rsv;"], fields   # gen4m CMD_BSS_ACTIVATE_CTRL, 12 bytes
    assert "&req, sizeof(req), false);" in body and "&filter, sizeof(filter), false);" in body, "no wait, as gen4m"
    assert ".filter = cpu_to_le32(0x0000000b)," in body and "u8 rsv[64];" in body
    assert "if (!mt7615_fw_scan(dev))\n\t\treturn 1;" not in mn and "if (!mt7615_fw_scan(dev))" in mn
    assert mn.count("mt6765_mcu_bss_activate(dev, vif, ") == 2
    # gen4m station mode (W4b step 2): commands and layouts from the stock capture
    g4 = added(p, "mt6765.c")
    for x in ("static_assert(sizeof(struct g4_set_bss_info) == 116);", "static_assert(sizeof(struct g4_sta_record) == 168);",
              "static_assert(sizeof(struct g4_ch_privilege) == 24);", "static_assert(sizeof(struct g4_key) == 64);",
              "#define MCU_CE_CMD_MT6765_ADD_REMOVE_KEY\t0x07", "#define MCU_CE_CMD_MT6765_SET_BSS_INFO\t\t0x12",
              "#define MCU_CE_CMD_MT6765_UPDATE_STA_RECORD\t0x13", "#define MCU_CE_CMD_MT6765_CH_PRIVILEGE\t\t0x1c",
              "#define G4_JOIN_INTERVAL_MS\t4000", "kfree_sensitive(req);"):
        assert x in g4, x
    # struct offsets of key fields equal those of the decoder tables (checked against the capture)
    sys.path.insert(0, os.path.join(REPO, "tools"))
    import gen4m_cmd_decode as dec

    def c_offsets(name):
        body = re.search(r"struct %s \{(.*?)\n\} __packed;" % name, g4, re.S).group(1)
        offs, o = {}, 0
        for typ, fld, arr in re.findall(r"^\s*(u8|__le16|__le32|struct g4_bss_rlm)\s+(\w+)(\[\w+\])?;", body, re.M):
            n = {"u8": 1, "__le16": 2, "__le32": 4, "struct g4_bss_rlm": 22}[typ]
            if arr:
                n *= {"ETH_ALEN": 6}.get(arr[1:-1]) or int(arr[1:-1])
            offs[fld] = o
            o += n
        return offs, o

    def t_offsets(table):
        offs, o = {}, 0
        for f, sz in table:
            offs[f] = o
            o += sz if isinstance(sz, int) else sz[1]
        return offs, o

    for cname, table, pairs in (
            ("g4_sta_record", dec.UPDATE_STA_RECORD,
             [("aid", "aid"), ("sta_state", "sta_state"), ("need_resp", "need_resp"), ("wlan_idx", "wlan_idx"),
              ("vht_cap_info", "vht_cap_info"), ("hw_default_fixed_rate", "hw_default_fixed_rate"),
              ("fixed_phy_rate", "fixed_phy_rate"), ("flags", "flags"), ("pfmu_id", "pfmu_id"),
              ("tx_amsdu_in_ampdu", "tx_amsdu_in_ampdu"), ("tx_max_amsdu_in_ampdu_len", "tx_max_amsdu_in_ampdu_len")]),
            ("g4_set_bss_info", dec.SET_BSS_INFO,
             [("bssid", "bssid"), ("sta_rec_idx_of_ap", "sta_rec_idx_of_ap"), ("bmc_wlan_idx", "bmc_wlan_idx"),
              ("private_data", "private_data"), ("rlm", "rlm.bss_idx"), ("dbdc_band", "dbdc_band"), ("nss", "nss")]),
            ("g4_ch_privilege", dec.CH_PRIVILEGE, [("token", "token"), ("req_type", "req_type"),
                                                   ("max_interval_ms", "max_interval_ms")])):
        co, csize = c_offsets(cname)
        to, tsize = t_offsets(table)
        assert csize == tsize, (cname, csize, tsize)
        for cf, tf in pairs:
            assert co[cf] == to[tf], (cname, cf, co[cf], to[tf])
    # wiring: ops chosen at firmware load, grant event not reported to mac80211, keys through the firmware
    assert "dev->mcu_ops = dev->mt6765_gen4 ? &mt6765_gen4_ops : &sta_update_ops;" in mcu
    assert "if (dev->mt6765_gen4 && dev->mt6765_ch_token) {" in mcu
    assert "err = mt6765_set_key(dev, vif, sta, wcid, key, true);" in mn
    assert "dev->ops->mgd_prepare_tx = mt6765_mgd_prepare_tx;" in it
    assert "MT6765_SKIP_EEPROM | MT6765_FW_SCAN |\n\t\t\t     MT6765_GEN4 | MT6765_HOST_RATE;" in mcu
    assert "debugfs.o trace.o mt6765.o" in added(p, "Makefile")
    # scan with the stock timing (captured SCAN_REQ_V2: probe delay, dwell, timeout 0)
    i = g4.index("int mt6765_hw_scan(")
    scan = g4[i:g4.index("\n}\n", i)]
    for f in ("probe_delay_time =", "channel_dwell_time =", "timeout_value =", "channel_min_dwell_time ="):
        assert f not in scan, f
    assert "err = mt6765_hw_scan(mphy, vif, req);" in mn
    # WMM as captured (0x1d, 44 bytes, ACI order BE BK VI VO), sent before the connected BSS info
    assert "static_assert(sizeof(struct g4_wmm) == 44);" in g4
    assert "static const u8 aci[IEEE80211_NUM_ACS] = { 3, 2, 0, 1 };" in g4
    assert g4.index("g4_wmm(dev, vif);\t/* stock order") < g4.index("g4_bss_info(phy, vif, sta, true);")
    assert "err = mt6765_conf_tx(dev, vif, queue, params);" in mn
    # TX count without a rate table (fixed-rate scheme, or the WTBL busy): never 0 (trial 15: frames queued with
    # count 0, flushed)
    mc = added(p, "mac.c")
    assert "sta->rate_count = MT6765_G4_TX_COUNT;" in mc and "if (clear && !dev->mt6765_gen4) {" in mc
    assert "#define MT6765_G4_TX_COUNT\t\t30" in added(p, "mt7615.h")
    assert "msta->rate_count = MT6765_G4_TX_COUNT;" in mn
    # firmware log diagnostics (bit 11): gen4m 0xc5/0x8d, text events 0x27 (DEBUG_MSG_TYPE_ASCII 3)
    assert "#define MCU_CE_CMD_MT6765_FW_LOG_2_HOST\t\t0xc5" in g4 and "#define MCU_CE_CMD_MT6765_LOG_UI_INFO\t\t0x8d" in g4
    assert "if (ev->type == 3)\t/* DEBUG_MSG_TYPE_ASCII */" in g4
    assert "(dev->soc_mt6765 && rxd->eid == MCU_EVENT_DBG_MSG) ||" in mcu
    # RX: frames of every scanned channel are kept in the firmware-scan mode (trial 10: only channel 1)
    assert "if (!mt7615_fw_scan(dev) && chfreq != phy->chfreq)" in added(p, "mac.c")
    assert "if (!mt7615_fw_scan(dev)) {\n\t\t\tdev->ops->hw_scan = NULL;" in it
    # EFUSE_BUFFER_MODE skipped on the SoC (gen4m connac downloadBufferBin = NULL)
    assert "#define MT6765_SKIP_EEPROM\t\tBIT(5)" in added(p, "mt7615.h"), "eeprom quirk"
    assert "if (!mt7615_mt6765_skip(dev, MT6765_SKIP_EEPROM))\n\t\tmt7615_mcu_set_eeprom(dev);" in added(p, "init.c")
    # V2 command set by default (V3's UNI commands unanswered, trial 6); PM_STATE_CTRL skipped (never answered)
    assert "if (mt6765_quirks & MT6765_OFFLOAD) {" in mcu and "if (prefer_offload_fw) {" not in mcu.split("MT6765_FIRMWARE_N9;")[1][:200]
    assert "if (mt7615_mt6765_skip(dev, MT6765_SKIP_PM_STATE))\n\t\treturn 0;" in mcu and "module_param(mt6765_quirks, uint, 0644);" in mcu
    for f in ("main.c", "init.c"):
        a = added(p, f)
        assert "mt7615_mt6765_skip(dev, MT6765_SKIP_CHAN_DOMAIN)" in a and "mt7615_mt6765_skip(dev, MT6765_SKIP_RATE_TXPOWER)" in a, f
    # LP_INFO (0x07, gen4m SLEEPY_INFO) carries the running command's seq: unsolicited on the SoC (W4a trial 5)
    assert "(dev->soc_mt6765 && rxd->eid == MCU_EVENT_LP_INFO) ||" in mcu
    # in the patch: the condition precedes the (unchanged) unsolicited branch of mt7615_mcu_rx_event
    i = p.index("+	    (dev->soc_mt6765 && rxd->eid == MCU_EVENT_LP_INFO) ||")
    assert p[i:i + 330].count("!rxd->seq)") == 1 and "mt7615_mcu_rx_unsolicited_event(dev, skb);" in p[i:i + 430]
    # TX rings as gen4m CONNAC1: data/mgmt 0, FWDL 3 (unchanged), MCU 15; checked before the multi-queue layout
    dma = added(p, "dma.c")
    assert "if (dev->soc_mt6765) {" in dma and "mt76_connac_init_tx_queues(&dev->mphy, 0, MT7615_TX_RING_SIZE," in dma
    assert "mt76_init_mcu_queue(&dev->mt76, MT_MCUQ_WM, MT7622_TXQ_MCU," in dma
    i = p.index("+	if (dev->soc_mt6765) {\n+		/* MT6765 (gen4m CONNAC1): data")
    assert p.index("if (!is_mt7615(&dev->mt76))\n 		return mt7622_init_tx_queues_multi(dev);", i) > i
    # DMA setup as gen4m CONNAC1 (asicPcieDmaShdlInit, asicPdmaConfig)
    for x in ("mt76_wr(dev, MT_DMA_SHDL(MT_DMASHDL_REFILL), 0xfffe0000);", "FIELD_PREP(MT_DMASHDL_PKT_MAX_SIZE_PSE, 0x18));",
              "FIELD_PREP(MT_DMASHDL_GROUP_QUOTA_MIN, 0x3) |", "FIELD_PREP(MT_DMASHDL_GROUP_QUOTA_MAX, 0xfff));",
              "mt76_wr(dev, MT_DMA_SHDL(MT_DMASHDL_Q_MAP(0)), 0);", "MT_WPDMA_GLO_CFG_MULTI_DMA_EN, dev->soc_mt6765 ? 0x2 : 0x3);",
              "mt76_set(dev, MT_WPDMA_GLO_CFG, BIT(30));", "mt76_set(dev, MT_HIF(0x160), BIT(4));",
              "mt76_wr(dev, MT_HIF(0x260), 0x00020002);"):
        assert x in dma, x
    assert dma.index("if (dev->soc_mt6765) {\n\t\tmt6765_dma_sched_init(dev);") < dma.index("} else if (is_mt7663(&dev->mt76)) {")
    # trace (bit 2): commands, events and parsed responses, logged only (no behaviour change), off by default
    assert "#define MT6765_TRACE_MCU		BIT(2)" in added(p, "mt7615.h")
    assert mcu.count("mt7615_mt6765_skip(") >= 3 and mcu.count("MT6765_TRACE_MCU") == 3
    hdr = added(p, "mt7615.h")
    assert "#define mt7615_mt6765_skip(dev, q)	((dev)->soc_mt6765 && (mt6765_quirks & (q)))" in hdr
    assert '#define MT6765_FIRMWARE_N9		"WIFI_RAM_CODE_soc1_0_1_1.bin"' in hdr and "bool soc_mt6765;" in hdr

    # firmware trailer vs mt76 layout (FW_V3_COMMON_TAILER_SIZE 36, region 40 bytes; mt7663_fw_buf)
    fw = os.path.join(REPO, "work", "super", "vendor", "firmware", "WIFI_RAM_CODE_soc1_0_1_1.bin")
    if os.path.exists(fw):
        d = open(fw, "rb").read()
        base = len(d) - 36
        n = d[base + 2]
        assert n == 5 and d[base + 3] == 2, (n, d[base + 3])
        regions = []
        for i in range(n):
            b = d[base - (n - i) * 40:]
            addr, size, feat = struct.unpack_from("<IIB", b, 16)
            regions.append((addr, size, feat))
        assert sum(s for _, s, _ in regions) <= base - n * 40
        assert [f & 0x80 for _, _, f in regions] == [0, 0, 0, 0x80, 0x80], regions   # DL_TO_EMI regions last
        assert not any(f & 0x20 for _, _, f in regions)                    # no RAM entry: start address 0
        # EMI regions inside the 4 MB and clear of the ROM patches b6-consys copies (mcu 0, bt 0x80000, wifi 0x140000)
        fwdir = os.path.dirname(fw)
        used = []
        for name in ("soc1_0_ram_mcu_1_1_hdr.bin", "soc1_0_ram_bt_1_1_hdr.bin", "soc1_0_ram_wifi_1_1_hdr.bin"):
            pd = open(os.path.join(fwdir, name), "rb").read()
            off = struct.unpack_from("<I", pd, 24)[0] & 0xffff00
            used.append((off, off + len(pd) - 48))
        for a, sz, f in regions:
            if f & 0x80:
                o = a & 0xffffff
                assert o + sz <= 0x400000, hex(a)
                assert all(o >= e or o + sz <= s0 for s0, e in used), (hex(o), used)
                used.append((o, o + sz))

    dts = rd("mainline", "dts", "mt6765-bigme-b6.dts")
    node = dts[dts.index("wifi-consys@18002000 {"):]
    node = node[:node.index("\n\t};\n")]
    child = node[node.index("wifi@18000000 {"):]
    for x in ('compatible = "mediatek,mt6765-wmac";', "reg = <0 0x18000000 0 0x100000>;",
              "interrupts = <GIC_SPI 268 IRQ_TYPE_LEVEL_LOW>;", "memory-region = <&consys_mem>;"):
        assert x in child, x
    assert "ranges;" in node and "#address-cells = <2>;" in node
    assert "simple-bus" not in node                              # children are not created at boot

    src = rd("mainline", "drivers", "b6-consys.c")
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", src, flags=re.S)
    wo = code[code.index("static int wifi_on"):code.index("static void consys_off")]
    assert "if (c->on != 3 || c->wmt_err || c->wmt_step < 21)" in wo
    # no runtime trigger override (W4a trial 2: re-populate then found no IRQ: type mismatch with the DT)
    assert "irq_set_irq_type" not in code and "wifi_irq_high" not in code
    off = code[code.index("static void consys_off"):code.index("static int load_rom_patches")]
    assert off.index("wifi_off(c);") < off.index("btif_stop(c);") < off.index("pm_runtime_put_sync")
    # MCU and TOP_MISC lie inside the MAC window: mapped, not claimed (W4a trial 1: -EBUSY for mt76)
    assert "devm_ioremap(&pdev->dev, res->start, resource_size(res))" in code
    assert 'c->mcu = consys_map(pdev, "mcu");' in code and 'c->misc = consys_map(pdev, "top-misc");' in code
    m = re.search(r"\breg = ((?:<[^>]*>,?\s*)+);\s*reg-names = ([^;]*);", node)
    regs = [int(g.split()[1], 16) for g in re.findall(r"<([^>]*)>", m.group(1))]
    names = re.findall(r'"([^"]+)"', m.group(2))
    assert len(regs) == len(names) == 3, (regs, names)
    inside = [nm for a, nm in zip(regs, names) if 0x18000000 <= a < 0x18100000]
    assert inside == ["mcu", "top-misc"], inside
    for nm in inside:
        assert 'consys_map(pdev, "%s")' % nm in code, nm

    # gen4m: data frames in WMM set 0 like the firmware's BSS (set 1 gave PLE DRR_STA_WMMID_ERR, W4b trial 19)
    mn = added(p, "main.c")
    i = mn.index("if (dev->mt6765_gen4)\n\t\tmvif->mt76.wmm_idx = 0;")
    pristine = rd("work", "src", "mainline", "linux-7.3.8", "drivers", "net", "wireless", "mediatek", "mt76", "mt7615",
                  "main.c") if os.path.exists(os.path.join(REPO, "work", "src", "mainline")) else None
    if pristine:
        assert "mvif->mt76.wmm_idx = vif->type != NL80211_IFTYPE_AP;" in pristine
    hunk = p[p.index("mvif->mt76.wmm_idx += 2;"):]
    assert hunk.index("mvif->mt76.wmm_idx = 0;") < hunk.index("vif_mask |= BIT_ULL"), "override after the stock assignment"
    assert ".wmm_set = mvif->mt76.wmm_idx" in added(p, "mt6765.c")

    # diagnostic: data at fixed OFDM 6M only with quirk bit 12, encoding as mt7615_mac_tx_rate_val (mode 1, idx 11)
    mc = added(p, "mac.c")
    assert "(mt6765_quirks & MT6765_DBG_DATA_6M) && ieee80211_is_data(fc)" in mc and (1 << 6 | 11) == 0x4b
    assert "FIELD_PREP(MT_TXD6_TX_RATE, mt6765_dbg_rate)" in mc
    assert "unsigned int mt6765_dbg_rate = 0x4b;" in added(p, "mcu.c")
    assert "#define MT6765_DBG_DATA_6M\t\tBIT(12)" in added(p, "mt7615.h")

    # Rates since 2026-12-19 (MT6765_HOST_RATE, default): mt7615's own scheme, the driver writes minstrel's rates
    # into the WTBL rate table and the hardware falls back inside a frame. The firmware fills the table once from
    # the station record (top rate in all entries, never adapted): written again after the record, and whenever a
    # TX status shows a rate that is in neither rate set. Failed frames report table index 0.
    hdr = added(p, "mt7615.h")
    bits = re.findall(r"#define (MT6765_\w+)\s+BIT\((\d+)\)", hdr)
    assert len(bits) >= 16 and len({b for _, b in bits}) == len(bits), "quirk bits must be distinct"
    assert ("MT6765_HOST_RATE", "18") in bits and ("MT6765_DBG_FW_RATE", "15") in bits
    assert "MT6765_GEN4 | MT6765_HOST_RATE;" in added(p, "mcu.c")
    assert ("if (dev->mt6765_gen4 && (!(mt6765_quirks & MT6765_HOST_RATE) || (mt6765_quirks & MT6765_DBG_FW_RATE))) {"
            in mc)
    busy = mc[mc.index("if (!mt76_poll(dev, MT_WTBL_UPDATE, MT_WTBL_UPDATE_BUSY, 0, 5000)) {"):][:400]
    assert "sta->rate_count = MT6765_G4_TX_COUNT;" in busy and "sta->wcid.tx_info |= MT_WCID_TX_INFO_SET;" in busy
    known = mc[mc.index("static bool mt6765_txs_rate_known("):][:1400]
    assert "idx == ieee80211_rate_get_vht_mcs(r)" in known and "&sta->rateset[i].probe_rate" in known
    fix = mc[mc.index("!mt6765_txs_rate_known(sta, final_rate)"):][:700]
    assert "(mt6765_quirks & MT6765_HOST_RATE) && sta->n_rates" in mc
    assert "time_after(jiffies, sta->g4_rate_fix + HZ / 10)" in fix
    assert "mt7615_mac_set_rates(phy, sta, NULL, sta->rates);" in fix and "return false;" in fix
    assert ("if (dev->soc_mt6765 && ack_timeout && !fixed_rate && !last_idx)\n"
            "\t\tlast_idx = min_t(int, (count - 1) / MT7615_RATE_RETRY, 7);") in mc
    g4 = added(p, "mt6765.c")
    re_ = g4[g4.index("ret = g4_sta_record(phy, vif, sta, true);"):]
    assert re_.index("mt7615_mac_set_rates(phy, msta, NULL, msta->rates);") < re_.index('"mt6765: connected')
    # the firmware builds its table from the station record: no LDPC in it (as stock; mac80211 keeps the peer's
    # VHT RXLDPC whatever we advertise). With LDPC every frame sent through the WTBL rates failed (#166).
    assert "req.ht_cap_info = cpu_to_le16(ht->cap & ~IEEE80211_HT_CAP_LDPC_CODING);" in g4
    assert "req.vht_cap_info = cpu_to_le32(vht->cap & ~IEEE80211_VHT_CAP_RXLDPC);" in g4
    # the older scheme (bit 18 off): minstrel's primary rate as fixed TXD rate, 15 tries
    assert ("if (dev->mt6765_gen4 && !(mt6765_quirks & (MT6765_DBG_FW_RATE | MT6765_HOST_RATE)) &&\n"
            "\t\t    ieee80211_is_data(hdr->frame_control) && !(rate->idx >= 0 && rate->count)) {") in mc
    assert "g4_rate = msta->rates[0];" in mc and "g4_rate.count = clamp(n, 1, 15);" in mc
    assert "(dev->mt6765_gen4 && !(mt6765_quirks & MT6765_HOST_RATE))) &&" in mc
    assert "if (dev->mt6765_gen4 && ieee80211_is_data(fc))\n\t\t\ttx_count = max(tx_count, 15);" in mc
    # ... and its TX status keeps the rate's bandwidth and guard interval: without them minstrel booked VHT80 tries to
    # VHT20 entries and stayed on a failing top rate (2026-12-18, packet loss on a weak 5 GHz link)
    fx = mc[mc.index("\t\tif (dev->mt6765_gen4) {\n\t\t\tu16 f = info->status.rates[0].flags;"):]
    fx = fx[:fx.index("info->status.rates[0].flags = f;") + 40]
    assert "FIELD_GET(MT_TXS1_BW, le32_to_cpu(txs_data[1]))" in fx
    full = rd("mainline", "patches", "0020-wifi-mt76-mt7615-mt6765-wmac.patch")
    assert "+\t\t\tinfo->status.rates[0].flags = f;\n+\t\t}\n \t\tinfo->status.rates[0].count = count;" in full
    assert "f = sta->rates[0].flags;" in fx and "f &= IEEE80211_TX_RC_SHORT_GI;" in fx
    for n, w in ((1, "40"), (2, "80"), (3, "160")):
        assert "case %d:\n\t\t\t\tf |= IEEE80211_TX_RC_%s_MHZ_WIDTH;" % (n, w) in fx, w

    # no LDPC on MT6765 (trials 24-28): caps cleared after every stream-cap update, TXD bit gated
    h = added(p, "mt7615.h")
    for c in ("sb->ht_cap.cap &= ~IEEE80211_HT_CAP_LDPC_CODING;",
                            "sb->vht_cap.cap &= ~IEEE80211_VHT_CAP_RXLDPC;"):
        assert c in h, c
    # MT6631: at most 80 MHz (trial 39: 160 advertised -> mac80211 joined at 160, firmware at 20 MHz)
    for c in ("IEEE80211_VHT_CAP_SHORT_GI_160 |", "IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_MASK |",
              "IEEE80211_VHT_CAP_EXT_NSS_BW_MASK);"):
        assert c in h, c
    # mac80211 copies bands at register: the fix-up also covers wiphy->bands (trials 44-48)
    assert "mt6765_fix_sband(wiphy->bands[b]);" in h
    pi = added(p, "pci_init.c")
    assert "mt6765_fix_caps(&dev->mphy, dev->soc_mt6765);" in pi  # after mt76_register_device (adds VHT RXLDPC)
    m6 = added(p, "mt6765.c")
    assert "req.vht_op_mode = g4_vht_op_mode(sta);" in m6
    # group-key BSS info update while associated keeps the connected state (trial 41)
    ab = m6[m6.index("int mt6765_mcu_add_bss("):m6.index("int mt6765_mcu_sta_add(")]
    assert "if (enable && vif->cfg.assoc) {" in ab and "return g4_bss_info(phy, vif, ap, true);" in ab
    # trace: connect and domain commands only, never key commands
    assert "(cid == 0x0f || cid == 0x11 || cid == 0x12 || cid == 0x13 ||\n\t    cid == 0x1c)" in m6
    ini, mn2 = added(p, "init.c"), added(p, "main.c")
    assert ini.count("mt6765_fix_caps(&dev->mphy, dev->soc_mt6765);") == 2
    assert "mt6765_fix_caps(phy->mt76, phy->dev->soc_mt6765);" in ini
    assert "mt6765_fix_caps(phy->mt76, dev->soc_mt6765);" in mn2
    assert "if ((info->flags & IEEE80211_TX_CTL_LDPC) && !dev->soc_mt6765)" in mc
    pr = rd("work", "src", "mainline", "linux-7.3.8", "drivers", "net", "wireless", "mediatek", "mt76", "mt7615",
            "init.c") if os.path.exists(os.path.join(REPO, "work", "src", "mainline")) else ""
    if pr:
        assert pr.count("mt76_set_stream_caps(") == 2       # every pristine call site is followed by the clear

    cfg = rd("mainline", "b6.config")
    assert "CONFIG_MT7615E=y" in cfg and "CONFIG_MT7622_WMAC=y" in cfg
    # WiFi off: RX NAPI disabled before mt76_dma_cleanup deletes it (MT6765 only)
    nd = dma.index("napi_disable(&dev->mt76.napi[i]);")
    pn = p.index("+\t\t\tnapi_disable(&dev->mt76.napi[i]);")
    assert p.index(" \tmt76_dma_cleanup(&dev->mt76);", pn) > pn and "+\tif (dev->soc_mt6765) {" in p[pn - 200:pn], "napi order"
    # connection monitoring by the firmware (beacons stop reaching the host ~30 s after connecting)
    # no CONNECTION_MONITOR: mac80211's connection monitor must stay (router-off test: no firmware event)
    assert "CONNECTION_MONITOR);" not in p
    assert "vif->driver_flags |= IEEE80211_VIF_BEACON_FILTER;" in added(p, "main.c")
    assert "beacon timeout, bss %u reason %u" in added(p, "mcu.c")
    # scan watchdog: armed after START_HW_SCAN, cancelled on scan done, cancelled at stop; cancels a hung scan
    m65 = added(p, "mt6765.c")
    assert "ieee80211_queue_delayed_work(phy->hw, &((struct mt7615_phy *)phy->priv)->mt6765_scan_wd," in m65
    wd = m65[m65.index("void mt6765_scan_wd_work("):]
    assert wd.index("test_bit(MT76_HW_SCANNING") < wd.index("mt76_connac_mcu_cancel_hw_scan(phy->mt76, vif);")
    assert "if (!vif->cfg.assoc)\n\t\t\tg4_ch_privilege(phy, vif, false);" in wd
    mn = added(p, "main.c")
    assert mn.count("cancel_delayed_work_sync(&phy->mt6765_scan_wd);") == 2 and "cancel_delayed_work(&phy->mt6765_scan_wd);" in mn
    assert added(p, "init.c").count("mt6765_scan_wd_work);") == 2
    # stale scan-done events (cancelled scans) are ignored by sequence number, as gen4m
    assert "->mt6765_scan_seq = req->seq_num;" in added(p, "mt6765.c")
    mn = added(p, "main.c")
    k = mn.index("skb->data[sizeof(*rxd)] != phy->mt6765_scan_seq")
    assert "dev_kfree_skb(skb);\n\t\t\tcontinue;" in mn[k:k + 300]
    # failed authentication: mac80211 skips mgd_complete_tx on timeout; the cleared BSSID releases the join grant
    mn = added(p, "main.c")
    assert "is_zero_ether_addr(info->bssid))\n\t\tmt6765_join_ended(phy, vif);" in mn
    je = added(p, "mt6765.c")
    je = je[je.index("void mt6765_join_ended("):]
    assert je.index("if (!dev->mt6765_ch_token)") < je.index("g4_ch_privilege(phy, vif, false);")
    # regulatory domain: gen4m CMD_SET_DOMAIN_INFO_V2 (0x0f) at start and on every reg change
    m = added(p, "mt6765.c")
    assert "#define MCU_CE_CMD_MT6765_SET_DOMAIN_INFO\t0x0f" in m
    sd = m[m.index("int mt6765_set_domain(struct mt7615_phy *phy)"):]
    sd = sd[:sd.index("\n}\n")]
    assert "dev->mt76.alpha2[0] | dev->mt76.alpha2[1] << 8" in sd
    # never before the firmware runs (reg notifier at wiphy registration; #95 froze the SoC)
    assert sd.index("if (!(mt6765_quirks & MT6765_G4_DOMAIN) || !test_bit(MT76_STATE_MCU_RUNNING, &dev->mphy.state))\n\t\treturn 0;") < sd.index("g4_send(")
    # off by default until verified on the device
    q = p[p.index("unsigned int mt6765_quirks ="):]
    assert "MT6765_G4_DOMAIN" not in q[:q.index(";")]
    assert "IEEE80211_CHAN_DISABLED" in sd and "G4_CHAN_FLAGS_419" in sd
    assert "struct_size(req, ch, n)" in sd
    assert "(GENMASK(12, 0) & ~BIT(2))" in m
    # struct layout: 8-byte header + 4-byte list header, 8-byte channel entries (gen4m wsys_cmd_handler_fw.h)
    st = m[m.index("struct g4_domain_info {"):]
    st = st[:st.index("} __packed;")]
    assert [l.split()[0] for l in st.splitlines()[1:] if l.strip()] == ["__le32", "u8", "u8", "u8", "u8", "u8", "u8", "u8", "u8", "struct"]
    assert "if (dev->mt6765_gen4) {\n\t\tif (test_bit(MT76_STATE_RUNNING, &mphy->state))\n\t\t\tmt6765_set_domain(phy);" in added(p, "init.c")
    assert "if (dev->mt6765_gen4)\n\t\tmt6765_set_domain(phy);" in added(p, "main.c")
    # power save (2026-12-20, test switch): advertised only with quirk bit 20, which is not in the default; the
    # profile goes out as gen4m's CMD_PS_PROFILE (4 bytes: bss, profile 2 = fast switch / 0 = active)
    h = added(p, "mt7615.h")
    assert re.search(r"#define MT6765_PS\s+BIT\(20\)", h) and "MT6765_PS" not in mcu
    assert "if (mt6765_quirks & MT6765_PS) {" in added(p, "init.c")
    it = added(p, "init.c")
    assert it.index("if (mt6765_quirks & MT6765_PS) {") < it.index("ieee80211_hw_set(hw, SUPPORTS_PS);") \
        < it.index("ieee80211_hw_set(hw, SUPPORTS_DYNAMIC_PS);")
    assert "if (dev->mt6765_gen4)\n\t\t\tmt6765_set_ps(dev, vif);\n\t\telse\n\t\t\tmt76_connac_mcu_set_vif_ps(&dev->mt76, vif);" in added(p, "main.c")
    # RX routing and block ack (2026-12-20, #187-#190). mt76's write of MT_DMA_RCFR0 raced with the firmware's and
    # took the management frames away from it in about 6 of 10 WiFi starts (no beacon sync: power save lost
    # frames): left to the firmware. The firmware then runs block ack itself: its RX_ADDBA / RX_DELBA events start
    # and stop mac80211's offloaded RX session (mt76 reorders from the event's sequence number), mac80211 sends no
    # ADDBA requests, unicast QoS data goes out without BA_DISABLE. A PMF connection needs the IGTK in the
    # firmware (group key 3, cipher BIP), else every agreement is deleted. Quirk bit 21 = behaviour before,
    # bit 22 = IGTK withheld; neither is in the default.
    assert re.search(r"#define MT6765_HOST_BA\s+BIT\(21\)", h) and re.search(r"#define MT6765_DBG_NO_BIP\s+BIT\(22\)", h)
    assert re.search(r"#define MT6765_EVENT_RX_ADDBA\s+0x0a", h) and re.search(r"#define MT6765_EVENT_RX_DELBA\s+0x0b", h)
    assert not re.search(r"mt6765_quirks = [^;]*MT6765_(HOST_BA|DBG_NO_BIP)", p)
    rr = it[it.index("if (dev->soc_mt6765 && !(mt6765_quirks & MT6765_HOST_BA))\n\t\treturn;"):]
    assert "MT_DMA_RCFR0" not in it[:it.index("if (dev->soc_mt6765 && !(mt6765_quirks & MT6765_HOST_BA))")] and rr
    assert "if (dev->mt6765_fw_ba)" in it and "ieee80211_hw_set(hw, TX_AMPDU_SETUP_IN_HW);" in it
    assert "dev->mt6765_fw_ba = dev->mt6765_gen4 && !(mt6765_quirks & MT6765_HOST_BA);" in mcu
    assert ("case MT6765_EVENT_RX_ADDBA:\n\tcase MT6765_EVENT_RX_DELBA:\n\t\tif (dev->mt6765_fw_ba)\n"
            "\t\t\tmt6765_ba_event(dev, skb);") in mcu
    assert "(dev->mt6765_fw_ba && (rxd->eid == MT6765_EVENT_RX_ADDBA || rxd->eid == MT6765_EVENT_RX_DELBA)) ||" in mcu
    assert "if (dev->mt6765_fw_ba)" in added(p, "main.c") and "ssn = READ_ONCE(dev->g4_rx_ssn[tid]);" in added(p, "main.c")
    mac = added(p, "mac.c")
    assert ("if (!(info->flags & IEEE80211_TX_CTL_AMPDU) &&\n\t    !(dev->mt6765_fw_ba && sta && !multicast && "
            "ieee80211_is_data_qos(fc) &&\n\t      ieee80211_is_data_present(fc) && "
            "!(info->control.flags & IEEE80211_TX_CTRL_PORT_CTRL_PROTO)))") in mac
    be = m[m.index("void mt6765_ba_event("):]
    be = be[:be.index("\n}\n")]
    assert "d[0] != G4_STA_REC_IDX" in be and "tid >= IEEE80211_NUM_TIDS" in be
    assert "(get_unaligned_le16(d + 2) & IEEE80211_ADDBA_PARAM_TID_MASK) >> 2" in be      # parameter set at 2
    assert "IEEE80211_SEQ_TO_SN(get_unaligned_le16(d + 6))" in be                           # start sequence at 6
    assert be.index("WRITE_ONCE(dev->g4_rx_ssn[tid]") < be.index("ieee80211_start_rx_ba_session_offl(")
    assert "ieee80211_stop_rx_ba_session_offl(" in be
    sk = m[m.index("int mt6765_set_key("):]
    sk = sk[:sk.index("\n}\n")]
    assert re.search(r"#define G4_CIPHER_BIP\s+6\b", m) and re.search(r"#define G4_KEY_ID_IGTK\s+3\b", m)
    assert "case WLAN_CIPHER_SUITE_AES_CMAC:" in sk and "if (sta || (mt6765_quirks & MT6765_DBG_NO_BIP)) {" in sk
    assert "req->key_id = req->alg == G4_CIPHER_BIP ? G4_KEY_ID_IGTK : key->keyidx;" in sk
    assert "mgmt_protection =" not in sk          # stock sets it in AP mode only; alone it did not help (#188)
    g4 = os.path.join(REPO, "work", "src", "moto", "gen4m-b6")
    if os.path.exists(g4):                        # layouts and numbers against the vendor source
        q = open(os.path.join(g4, "include", "nic", "que_mgt.h")).read()
        st = q[q.index("struct EVENT_RX_ADDBA {"):]
        st = re.findall(r"^\s*(uint\d+_t)\s+(\w+);", st[:st.index("};")], re.M)
        assert st == [("uint8_t", "ucStaRecIdx"), ("uint8_t", "ucDialogToken"), ("uint16_t", "u2BAParameterSet"),
                      ("uint16_t", "u2BATimeoutValue"), ("uint16_t", "u2BAStartSeqCtrl")], st
        st = q[q.index("struct EVENT_RX_DELBA {"):]
        assert re.findall(r"^\s*uint8_t\s+(\w+)", st[:st.index("};")], re.M)[:2] == ["ucStaRecIdx", "ucTid"]
        ev = open(os.path.join(g4, "include", "wsys_cmd_handler_fw.h")).read()
        assert re.search(r"EVENT_ID_RX_ADDBA,\s*/\* 0x0a", ev) and re.search(r"EVENT_ID_RX_DELBA,\s*/\* 0x0b", ev)
        assert re.search(r"#define CIPHER_SUITE_BIP\s+6\b", open(os.path.join(g4, "include", "nic", "nic_rx.h")).read())
        assert "/* Reserve keyid 3 for IGTK */" in open(os.path.join(g4, "common", "wlan_oid.c")).read()
    ps = m[m.index("int mt6765_set_ps("):]
    ps = ps[:ps.index("\n}\n")]
    assert "u8 bss_idx;\n\t\tu8 profile;\n\t\tu8 rsv[2];" in ps and ".profile = vif->cfg.ps ? 2 : 0," in ps
    assert "g4_send(dev, MCU_CE_CMD(SET_PS_PROFILE), &req, sizeof(req), false)" in ps
    # beacon information as stock: PM_BSS_CONNECTED not at the association but with the first beacon of the joined
    # BSS (RX hook -> wiphy work), the profile after it; both dropped at a disassociation
    ac = m[m.index("void mt6765_assoc_changed("):]
    ac = ac[:ac.index("\n}\n")]
    assert "g4_pm_bss(dev, vif, true);" not in ac and "WRITE_ONCE(dev->mt6765_pm_wait, true);" in ac
    assert ac.index("WRITE_ONCE(dev->mt6765_pm_wait, false);") < ac.index("wiphy_work_cancel(") < ac.index("g4_pm_bss(dev, vif, false);")
    rb = m[m.index("void mt6765_rx_beacon("):]
    rb = rb[:rb.index("\n}\n")]
    assert rb.index("ether_addr_equal(hdr->addr3, dev->mt6765_pm_bssid)") < rb.index("wiphy_work_queue(")
    sy = m[m.index("static void g4_pm_sync("):]
    sy = sy[:sy.index("\n}\n")]
    assert sy.index("g4_pm_bss(dev, vif, true);") < sy.index("dev->mt6765_pm_done = true;") < sy.index("mt6765_set_ps(dev, vif);")
    assert "if (req.profile && !dev->mt6765_pm_done)" in ps
    assert "if (dev->mt6765_gen4 && ieee80211_is_beacon(fc))\n\t\t\tmt6765_rx_beacon(dev, hdr);" in added(p, "mac.c")
    assert "wiphy_work_init(&dev->mt6765_pm_work, mt6765_pm_work);" in added(p, "init.c")
    # diagnostics: beacons that reached the host (count + last 64 arrival times; no addresses), and mt76's
    # runtime-pm switch (firmware own when idle) usable in the gen4m mode
    dbg = added(p, "debugfs.c")
    assert '"mt6765_beacons", dir, mt6765_beacons_show' in dbg and "mt6765_pm_bssid" not in dbg
    assert "if ((!mt7615_firmware_offload(dev) && !dev->mt6765_gen4) || mt76_is_usb(&dev->mt76))" in dbg
    print("mt76 MT6765 self-test OK")


if __name__ == "__main__":
    main()
