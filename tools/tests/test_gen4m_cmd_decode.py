#!/usr/bin/env python3
"""Self-test for tools/gen4m_cmd_decode.py: table sizes as compiled into the stock module (captured lengths),
natural alignment of every multi-byte field (the C compiler pads), field order against MediaTek's header when it
is present in work/, and a synthetic trace line round trip."""
import os
import re
import sys

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
sys.path.insert(0, os.path.join(REPO, "tools"))
import gen4m_cmd_decode as g  # noqa: E402

FW_H = os.path.join(REPO, "work", "src", "mtk-gpl", "connectivity", "wlan", "core", "gen4m", "include",
                    "wsys_cmd_handler_fw.h")


def main():
    sizes = {n: g.table_size(t) for n, t in g.TABLES.values()}
    assert sizes == {"BSS_ACTIVATE_CTRL": 12, "SET_BSS_INFO": 116, "UPDATE_STA_RECORD": 168,
                     "CH_PRIVILEGE": 24}, sizes
    for name, t in g.TABLES.values():
        o = 0
        for f, s in t:
            n = s if isinstance(s, int) else s[1]
            if isinstance(s, int) and n > 1:
                assert o % n == 0, (name, f, o)
            o += n

    # header cross-check: the scalar fields of CMD_UPDATE_STA_RECORD appear in the same order
    if os.path.exists(FW_H):
        h = open(FW_H).read()
        body = re.search(r"struct CMD_UPDATE_STA_RECORD \{(.*?)\n\};", h, re.S).group(1)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        body = body.split("#if CFG_SUPPORT_802_11AX")[0]
        body = re.sub(r"union BA_SIZE \{.*?\} rBaSize;", "", body, flags=re.S)   # 4 bytes, decoded as hex
        hdr = re.findall(r"\b(uint8_t|uint16_t|uint32_t)\s+(\w+)(\[\w+\])?;", body)
        sizes_h = [{"uint8_t": 1, "uint16_t": 2, "uint32_t": 4}[t] for t, _, arr in hdr if not arr]
        mine = [s for f, s in g.UPDATE_STA_RECORD if isinstance(s, int)]
        assert mine == sizes_h, ("STA record scalar fields differ from the header", mine, sizes_h)
        bss = re.search(r"struct CMD_SET_BSS_INFO \{(.*?)\n\};", h, re.S).group(1)
        assert "struct CMD_SET_BSS_RLM_PARAM rBssRlmParam" in bss

    # synthetic round trip: CH_PRIVILEGE request, 5 GHz channel 60, 80 MHz, join, 4000 ms
    d = bytes([0, 2, 0, 60, 1, 2, 1, 58, 0, 0, 4, 0]) + (4000).to_bytes(4, "little") + bytes(8)
    line = "123 CMD cid 0x1c ext 0x00 set 1 need 0 len 24 | %s <- cnmChMngrRequestPrivilege+0x28c/0x320 [wlan_drv_gen4m]" % \
        d.hex(" ")
    c = g.parse_line(line)
    assert c and c["cid"] == 0x1c and c["len"] == 24 and c["data"] == d
    f = dict(g.decode(g.CH_PRIVILEGE, c["data"]))
    assert (f["primary_ch"], f["rf_band"], f["rf_width"], f["s1"], f["req_type"], f["max_interval_ms"]) == \
        (60, 2, 1, 58, 0, 4000), f
    assert g.parse_line("123 CMD cid 0x09 ext 0x00 set 1 need 0 len 0 <- x")["data"] == b""
    print("gen4m_cmd_decode self-test OK")


if __name__ == "__main__":
    main()
