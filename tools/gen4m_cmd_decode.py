#!/usr/bin/env python3
"""Decode gen4m (MT6765 CONNAC1 WiFi firmware) commands from a kmod/b6wlantrace capture.

Usage: tools/gen4m_cmd_decode.py TRACE [--all] [--mask-mac]
  TRACE       debugfs b6wlantrace/events copy (lines "<ns> CMD|EXT cid 0x.. ext 0x.. set n need n len n | hex <- caller")
  --all       also print commands without a field table (hex)
  --mask-mac  replace MAC addresses in the output by <mac> (for notes that leave work/)

Field tables follow MediaTek's gen4m headers (wsys_cmd_handler_fw.h, nic_cmd_event.h) as compiled into the
stock module: CMD_SET_BSS_INFO 116 bytes, CMD_UPDATE_STA_RECORD 168 bytes (sizes checked against the capture).
"""
import re
import sys

# (name, size) ; size: 1/2/4 = little-endian int, ('mac',6), ('hex',n), ('str',n)
BSS_RLM = [("rlm.bss_idx", 1), ("rlm.rf_band", 1), ("rlm.primary_ch", 1), ("rlm.rf_sco", 1), ("rlm.erp_prot", 1),
           ("rlm.ht_prot", 1), ("rlm.gf_op", 1), ("rlm.tx_rifs", 1), ("rlm.ht_op_info3", 2),
           ("rlm.ht_op_info2", 2), ("rlm.ht_op_info1", 1), ("rlm.short_preamble", 1), ("rlm.short_slot", 1),
           ("rlm.vht_width", 1), ("rlm.vht_s1", 1), ("rlm.vht_s2", 1), ("rlm.vht_basic_mcs", 2),
           ("rlm.tx_nss", 1), ("rlm.rx_nss", 1)]
SET_BSS_INFO = [("bss_idx", 1), ("conn_state", 1), ("op_mode", 1), ("ssid_len", 1), ("ssid", ("str", 32)),
                ("bssid", ("mac", 6)), ("is_qbss", 1), ("version", 1), ("op_rate_set", 2), ("basic_rate_set", 2),
                ("sta_rec_idx_of_ap", 1), ("pad0", 1), ("hw_default_fixed_rate", 2), ("non_ht_basic_phy", 1),
                ("auth_mode", 1), ("enc_status", 1), ("phy_type_set", 1), ("wapi_mode", 1), ("is_ap_mode", 1),
                ("bmc_wlan_idx", 1), ("hidden_ssid", 1), ("disconnect_thr", 1), ("iot_ap_act", 1),
                ("pad1", ("hex", 2)), ("private_data", 4)] + BSS_RLM + [
                ("dbdc_band", 1), ("wmm_set", 1), ("dbdc_action", 1), ("nss", 1), ("pad2", ("hex", 2)),
                ("he_op", ("hex", 3)), ("bss_color", 1), ("he_basic_mcs", 2), ("max_bssid_ind", 1),
                ("mbssid_idx", 1), ("pad", ("hex", 12))]
UPDATE_STA_RECORD = [("sta_idx", 1), ("sta_type", 1), ("mac", ("mac", 6)), ("aid", 2), ("listen_interval", 2),
                     ("bss_idx", 1), ("desired_phy_type_set", 1), ("desired_non_ht_rate_set", 2),
                     ("basic_rate_set", 2), ("is_qos", 1), ("is_uapsd", 1), ("sta_state", 1), ("mcs_set", 1),
                     ("sup_mcs32", 1), ("version", 1), ("rx_mcs_bitmask", ("hex", 10)), ("rx_highest_rate", 2),
                     ("tx_rate_info", 4), ("ht_cap_info", 2), ("ht_ext_cap", 2), ("txbf_cap", 4),
                     ("ampdu_param", 1), ("asel_cap", 1), ("rcpi", 1), ("need_resp", 1), ("uapsd_ac", 1),
                     ("uapsd_sp", 1), ("wlan_idx", 1), ("bmc_wlan_idx", 1), ("vht_cap_info", 4),
                     ("vht_rx_mcs_map", 2), ("vht_rx_highest", 2), ("vht_tx_mcs_map", 2), ("vht_tx_highest", 2),
                     ("rts_policy", 1), ("vht_op_mode", 1), ("traffic_data_type", 1), ("tx_gf", 1), ("tx_sgi", 1),
                     ("tx_stbc", 1), ("hw_default_fixed_rate", 2), ("tx_ampdu", 1), ("rx_ampdu", 1),
                     ("align0", ("hex", 2)), ("fixed_phy_rate", 4), ("max_link_speed", 2), ("min_link_speed", 2), ("flags", 4),
                     ("ba_size", ("hex", 4)), ("pfmu_id", 2), ("su_mu", 1), ("etxbf_cap", 1), ("sounding_phy", 1),
                     ("ndpa_rate", 1), ("ndp_rate", 1), ("rept_poll_rate", 1), ("tx_mode", 1), ("nc", 1),
                     ("nr", 1), ("cbw", 1), ("tot_mem_require", 1), ("mem_require_20m", 1),
                     ("mem_row0", 1), ("mem_col0", 1), ("mem_row1", 1), ("mem_col1", 1),
                     ("mem_row2", 1), ("mem_col2", 1), ("mem_row3", 1), ("mem_col3", 1), ("smart_ant", 2), ("se_idx", 1), ("ibf_timeout", 1), ("ibf_dbw", 1),
                     ("ibf_ncol", 1), ("ibf_nrow", 1), ("pad1", ("hex", 3)), ("tx_amsdu_in_ampdu", 1),
                     ("rx_amsdu_in_ampdu", 1), ("pad2", ("hex", 2)), ("tx_max_amsdu_in_ampdu_len", 4),
                     ("pad4", ("hex", 32))]   # without CFG_SUPPORT_802_11AX (168 bytes as captured)
BSS_ACTIVATE_CTRL = [("bss_idx", 1), ("active", 1), ("network_type", 1), ("omac_idx", 1), ("mac", ("mac", 6)),
                     ("bmc_wlan_idx", 1), ("rsv", 1)]
CH_PRIVILEGE = [("bss_idx", 1), ("token", 1), ("action", 1), ("primary_ch", 1), ("rf_sco", 1), ("rf_band", 1),
                ("rf_width", 1), ("s1", 1), ("s2", 1), ("req_type", 1), ("dbdc_band", 1), ("rsv", 1),
                ("max_interval_ms", 4), ("rsv2", ("hex", 8))]
TABLES = {0x11: ("BSS_ACTIVATE_CTRL", BSS_ACTIVATE_CTRL), 0x12: ("SET_BSS_INFO", SET_BSS_INFO),
          0x13: ("UPDATE_STA_RECORD", UPDATE_STA_RECORD), 0x1c: ("CH_PRIVILEGE", CH_PRIVILEGE)}


def table_size(t):
    return sum(s if isinstance(s, int) else s[1] for _, s in t)


def decode(fields, d):
    out, o = [], 0
    for name, s in fields:
        n = s if isinstance(s, int) else s[1]
        v = d[o:o + n]
        o += n
        if len(v) < n:
            break
        if isinstance(s, int):
            out.append((name, int.from_bytes(v, "little")))
        elif s[0] == "mac":
            out.append((name, ":".join("%02x" % x for x in v)))
        elif s[0] == "str":
            out.append((name, v.rstrip(b"\0").decode("latin-1")))
        else:
            out.append((name, v.hex()))
    return out


def parse_line(line):
    m = re.match(r"(\d+) (CMD|EXT) cid 0x([0-9a-f]+) ext 0x([0-9a-f]+) set (\d) need (\d) len (\d+)(?: \| ([0-9a-f ]+?))? <- (.*)$",
                 line.strip())
    if not m:
        return None
    data = bytes(int(x, 16) for x in m.group(8).split()) if m.group(8) else b""
    return dict(ns=int(m.group(1)), kind=m.group(2), cid=int(m.group(3), 16), ext=int(m.group(4), 16),
                need=int(m.group(6)), len=int(m.group(7)), data=data, caller=m.group(9))


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 1:
        sys.exit(__doc__)
    mask = "--mask-mac" in sys.argv
    out = []
    for line in open(args[0]):
        c = parse_line(line)
        if not c:
            continue
        name, fields = TABLES.get(c["cid"], (None, None))
        caller = c["caller"].split("+")[0]
        if fields:
            out.append("%d %s 0x%02x len %d need %d <- %s" % (c["ns"], name, c["cid"], c["len"], c["need"], caller))
            out.append("    " + " ".join("%s=%s" % (k, hex(v) if isinstance(v, int) and v > 9 else v)
                                          for k, v in decode(fields, c["data"])))
        elif "--all" in sys.argv:
            out.append("%d %s 0x%02x ext 0x%02x len %d <- %s | %s" % (c["ns"], c["kind"], c["cid"], c["ext"], c["len"],
                                                                     caller, c["data"].hex(" ")))
    text = "\n".join(out)
    if mask:
        text = re.sub(r"([0-9a-f]{2}:){5}[0-9a-f]{2}", "<mac>", text)
    print(text)


if __name__ == "__main__":
    main()
