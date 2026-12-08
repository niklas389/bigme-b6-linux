# WiFi on mainline: feasibility study (2026-12-09)

Decision context (Niklas, 2026-12-09): native WiFi on mainline, no Android components; study before code.
Sources: MediaTek connectivity module for 4.19 (`rsuntkOrgs/mtk_connectivity_module`, branch staging-4.19:
`common/` = WMT/STP, `wlan/core/gen4m`, `wlan/adaptor`; copy in `work/src/mtk-gpl/connectivity`, not committed),
stock DTB (`analysis/boot_a-dtb.dts`), mainline 7.3.8, V1 WiFi bring-up (`docs/hardware.md`).

## What the hardware needs (MT6765 CONNSYS, "soc1_0", gen4m chip family CONNAC, HIF AXI)

| Step | Stock implementation | Mainline 7.3 | Effort |
|---|---|---|---|
| Power domain CONN | SPM `PWR_CON` sequence (power on/ack, isolation, AHB/AXI bus protection in infracfg), `mt6765.c` `consys_hw_power_ctrl`, or the `scp_conn_main` clock | `dt-bindings/power/mt6765-power.h` exists (CONN = 0), **no MT6765 data in the pmdomain driver** | add MT6765 CONN (and later the others) to `mtk-pm-domains` / `mtk-scpsys`: medium, upstreamable |
| Supplies | MT6357 LDOs VCN18, VCN28, VCN33 (WiFi/BT share VCN33) | mainline `mt6357-regulator` has them; our DT has no regulator constraints (read-only by design) | DT constraints for these three only: small, but a regulator write is a safety step (voltages from stock) |
| 26 MHz to CONNSYS | clock buffer XO_WCN via MT6357 DCXO registers (`clk_buf_ctrl`) | no MT6357 clock-buffer driver | small own code; register values from MediaTek's clkbuf driver |
| Shared memory | 4 MB reserved (16 MB aligned, below 2 GB), CONN-to-AP remap register infracfg 0x10001380, EMI MPU region 25 (`emi_mpu_set_protection`) | reserved-memory: standard; remap: one register; **EMI MPU: unknown on mainline** (MT6765 4.19 sets it from the kernel; whether ATF/default MPU blocks CONNSYS without it: unknown) | small-medium, one open risk |
| CONNSYS MCU boot + firmware patch | WMT over STP over **BTIF** (UART-like block + AP DMA): ROM patch `soc1_0_ram_mcu`, calibration, `WMT_SOC.cfg` settings, "function on" for WiFi/BT; `wmt_loader`/`wmt_launcher` in user space start it | no BTIF driver, no WMT | **large**: WMT/STP is ~97k lines (common_main); BTIF driver not in this tree (MTK kernel) |
| WiFi MAC/firmware | gen4m (~619k lines for all chips; CONNAC + AXI subset maybe ~200k): WFDMA, firmware `soc1_0_ram_wifi` download over WFDMA (`wlanConnacFormatDownload`), cfg80211 | no driver for this chip; mt76 supports related CONNAC1 chips (mt7615/mt7663) and one AXI SoC WMAC (MT7622, `mt7615/soc.c`, also at 0x18000000) | **large** either way (see routes) |
| User space | wpa_supplicant/iwd over nl80211 | as V1 | none |

## Routes

A. **Port MediaTek's stack** (WMT/STP + BTIF + gen4m CONNAC/AXI) to 7.3: proven on this chip (V1 runs exactly
   this code), but ~300k+ lines of vendor code across 4.19 -> 7.3 API changes (cfg80211 alone changed a lot);
   weeks to months, hard to review, never upstreamable. Strong evidence on size; effort is a guess.
B. **Lean own stack**: own `consys` driver (power domain, supplies, XO, shared memory, MCU reset) + a minimal
   WMT client over BTIF (only the commands needed: patch download, WiFi function on) + the WiFi MAC from mt76
   (CONNAC1 MCU protocol of mt7615/mt7663 with an AXI glue as for MT7622). Much less code and upstream style, but
   research-heavy: whether the soc1_0 WiFi firmware speaks mt76's CONNAC1 MCU dialect is **unknown** (guess:
   close, both are CONNAC 1.0; gen4m's bus-to-chip address map has the same layout as mt7615's).

Both routes share step W1 below; the BTIF/WMT traffic of the stock driver decides between them.

## Proposed steps

| Step | Content | Risk |
|---|---|---|
| W1 | CONN power domain + VCN18/28/33 + XO_WCN + shared memory + remap; read the CONNSYS chip ID (`polling_consys_chipid`) and power off again | SoC power/bus registers: a wrong sequence hangs the bus (watchdog -> V1); supplies with stock voltages only |
| W2 | On V1 (stock 4.19): trace the WMT/STP commands over BTIF during `b6-wifi up` (ftrace/debugfs of the stock driver, read-only) -> the minimal command set | none (observation) |
| W3 | BTIF driver + minimal WMT: patch download, WiFi function on | firmware download into CONNSYS |
| W4 | WiFi MAC: mt76-based (route B) or gen4m port (route A), decided by W2/W3 | |
| W5 | wpa_supplicant/iwd, b6-wifi on mainline | |

Alternative without CONNSYS (not pursued unless asked): a USB WiFi adapter on USB OTG (needs host mode instead
of our gadget on the single port, VBUS from the MT6370 OTG boost).
