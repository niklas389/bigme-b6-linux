#!/usr/bin/env python3
"""Static self-test for kmod/b6wlanregs (no device access): read-only, register blocks inside the mapped WiFi
window, snapshot only inside the gen4m TX path that runs with driver own held."""
import os
import re

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")


def rd(*p):
    with open(os.path.join(REPO, *p)) as f:
        return f.read()


def main():
    src = rd("kmod", "b6wlanregs", "b6wlanregs.c")
    code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    for w in ("writel", "iowrite", "writeb", "writew", "mt76_wr", "regmap_write", "__raw_write"):
        assert w not in code, w
    assert "readl(base + blk[b].off + i)" in code
    assert "#define WIFI_BASE\t0x18000000" in src and "#define WIFI_LEN\t0x100000" in src
    blocks = re.findall(r'\{ "(\w+)", (0x[0-9a-f]+), (0x[0-9a-f]+) \}', src)
    assert [b[0] for b in blocks] == ["ple", "arb", "dmashdl", "pse", "agg", "tmac", "wtblon", "cfg", "rmac", "wfdma"], blocks
    total = 0
    for _, off, ln in blocks:
        off, ln = int(off, 16), int(ln, 16)
        assert off + ln <= 0x100000 and ln % 32 == 0
        assert not (off < 0x40000 and off + ln > 0x30000), "WTBL entries hold key material: not read"
        total += ln
    nw = re.search(r"#define NWORDS\t\t\(\(([0-9a-fx +]+)\) / 4\)", src).group(1)
    assert sum(int(x, 16) for x in nw.split("+")) == total, (nw, total)
    # stock DT: WiFi block at 0x18000000, 1 MB
    dts = rd("analysis", "boot_a-dtb.dts")
    assert re.search(r"wifi@18000000 \{\s*compatible = \"mediatek,wifi\";\s*reg = <0x0 0x18000000 0x0 0x100000>;", dts)
    # probe point: gen4m hif_thread calls it between wlanAcquirePowerControl and wlanReleasePowerControl
    assert 'static char *sym = "nicTxMsduQueueMthread";' in src
    g = os.path.join(REPO, "work", "src", "mtk-gpl", "connectivity", "wlan", "core", "gen4m", "os", "linux", "gl_kal.c")
    if os.path.exists(g):
        k = open(g).read()
        h = k[k.index("int hif_thread(void *data)"):]
        h = h[:h.index("\nint main_thread")]
        a, t, r = h.index("wlanAcquirePowerControl(prAdapter);"), h.index("nicTxMsduQueueMthread(prAdapter)"), \
            h.index("wlanReleasePowerControl(prAdapter);")
        assert a < t < r
    assert "if (nsnap >= count || time_before(jiffies, next_ok))" in code and "count > MAXSNAP" in code
    print("b6wlanregs self-test OK")


if __name__ == "__main__":
    main()
