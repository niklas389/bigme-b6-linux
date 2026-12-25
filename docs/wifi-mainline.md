# WiFi on mainline: feasibility study (2026-12-09)

**Decision (owner, 2026-12-09): route B** (lean own stack, mt76 for the MAC). Power optimisation is a goal
after the bring-up: the reader should beat Android on battery life.

Decision context (owner, 2026-12-09): native WiFi on mainline, no Android components; study before code.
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

## W2 result: stock cold start traced (2026-12-09, V1, `kmod/b6wmttrace`, `tools/wmt_decode.py`)

Captures: `work/device/w2/` (WiFi off/on), `work/device/w2c/` (cold start after a V1 boot with the WiFi service held
back once). A first attempt to cold-start by unloading `wmt_drv` hung in the module exit (`kthread_stop` in
`wmt_lib_deinit`): the stock WMT module cannot be unloaded; V1 needed a reboot (`work/device/w2b/`).

WiFi off/on with the chip powered: only STP PSM sleep/awake (WMT op 0x03) over BTIF; everything else
(WiFi firmware `WIFI_RAM_CODE_soc1_0`, chip ID 0001 E1, commands) goes over WFDMA in the WiFi driver. Certain.

Cold start, in order (certain unless marked):

| # | Step | Detail |
|---|---|---|
| 1 | Shared memory | 4 MB at 0xbf000000 (reserved, cleared); EMI MPU region set (`consys_emi_mpu_set_region_protection`); remap infracfg 0x10001380: 0x00800080 -> 0x008000bf, peri remap 0x00100080 |
| 2 | Supplies (MT6357, regulator API) | VCN18 1.8 V (en 0x1a58 bit0); VCN33 (BT path) 3.3 V (vsel 0x1c1c bits 9:8 = 1, en 0x1b1c bit0); VCN28 HW mode (0x1b8c = 2, 0x1b94 = 2), 2.8 V, en 0x1b88 bit0. Each enable also clears a bit in 0x18d0 (bits 7/5/6) inside the stock MT6357 regulator driver |
| 3 | 26 MHz | no `clk_buf_ctrl` call: XO_WCN in hardware mode (strong evidence) |
| 4 | Power domain | `clk_prepare(pg_conn)` = SPM CONN power-on sequence (mainline: pmdomain data for MT6765 CONN) |
| 5 | Chip ID | `polling_consys_chipid`: version 0x10020300, HW/FW ver 0x8a00 after 8 retries |
| 6 | ROM patches into EMI | `soc1_0_ram_mcu_1_1_hdr.bin` -> +0x0, `soc1_0_ram_bt_1_1_hdr.bin` -> +0x80000, `soc1_0_ram_wifi_1_1_hdr.bin` -> +0x140000 (memcpy, no protocol) |
| 7 | WMT over BTIF | REG_READ 0x80000008/0/4 (0x6632, 0x8a00, 0x8a00); PATCH PDA config (dest 0x0001c000, 26544 B) + raw download of `soc1_0_patch_mcu_1_1_hdr.bin` in 1000-byte chunks; RESET; QUERY/SET_STP (0x01680edb); SET_CHIP_ID 0x6765; QUERY_A_DIE; COEX 0x15; CONFIG 0x10 (03 c0 0e); RF calibration start + get (WiFi result 8 KB in EMI at +0x1729a8, BT 448 B); COEX 0x1e/0x1f/0x20; STRAP FM_COMM; op 0xf0 (time); PSM |
| 8 | WiFi | `wlan_drv_gen4m`: own EMI 3 MB at 0xbe000000 (second reserved region), MPU; WFDMA, `WIFI_RAM_CODE_soc1_0_1_1.bin` (mt7663-style trailer) |

About 20 WMT commands in total: a minimal WMT client over BTIF is small. Open for W1/W3: EMI MPU on mainline
(unknown whether needed), the 0x18d0 bits (meaning unknown), BTIF driver (mainline has none; register map from
the 4.19 BTIF source).

## W1: CONNSYS power on/off + chip ID on mainline (2026-12-09, image b6-w1 e01985130baa8c12…): **passed**

| Part | Content |
|---|---|
| Power domain | patch 0017: `mt6765-pm-domains.h`, CONN only (PWR_CON 0x32c, status bit 1, bus protection PROTECTEN bit 13, PROTECTEN_1 bit 18, PROTECTEN bits 14+16, release acks ignored as in the stock driver), `KEEP_DEFAULT_OFF`; DT `scpsys` syscon + `power-controller` with only the CONN domain |
| MCU reset | patch 0018: `mtk_wdt` MT6765 reset data (SWSYSRST, 16 bits); CONNSYS MCU = bit 12 |
| Supplies | DT `regulators` under the MT6357 with only VCN18 1.8 V, VCN28 2.8 V, VCN33-BT 3.3 V (min = max); every other regulator stays unconstrained |
| Driver | `mainline/drivers/b6-consys.c` (patch 0019 Kconfig): debugfs `b6consys/power` 1 = VCN18, VCN33, 150 us, VCN28, MCU reset asserted, domain on, poll IP version 0x10020300 (10 x 20 ms), read conf/HW/FW IDs; 0 = reverse. No MMIO writes of its own; registers read only with the domain on |
| Test | `tools/tests/test_b6_consys.py` |

Deviations from stock, deliberate: VCN28 in SW mode (stock: HW mode via PMIC 0x1b8c/0x1b94), no A-die pinmux, no
EMI remap, no MT6357 OC-interrupt unmask (0x18d0, `LDO_TOP_INT_MASK_CON0`; the stock regulator driver clears a
bit there per LDO). The DT node has no `consys` label: the stock dtbo_a overlay targets that label (GPS pin states).
Expected: `ip_ver 0x10020300`, HW/FW 0x8a00 (stock values). Risk: a wrong power sequence hangs the bus at the first
read -> watchdog -> V1.

### W1 trial (2026-12-09, kernel #44, `work/device/w1/`)

Boot: CONN domain reported **on** at probe (left by the V1 session before the warm reboot; `pd_ignore_unused` keeps
it), the three LDOs off; VCN33-BT was at 3.5 V and set to 3.3 V by the constraints. Cycle 1 (domain already on):
IDs read 0 (no hang) - the leftover domain was not usable; off worked (bus protection set, power off).
Cycle 2, cold: `ip_ver 0x10020300` after 2 tries, conf 0x1, HW 0x8a00, FW 0x8a00 = stock values; off again
clean. Certain. To do: power the leftover domain off at probe (power saving; V1 reboots leave it on).

## W3a: CONNSYS MCU boot from the shared memory (2026-12-09, image e96480401c0b201c…, kernel #47): **passed**

W3 is split: W3a = MCU boot (this), W3b = BTIF driver + STP + minimal WMT (W2 sequence), W3c = WiFi function on.

| Part | Content |
|---|---|
| Shared memory | DT `reserved-memory/consys-memory`: 4 MB, `no-map`, 16 MB aligned, `alloc-ranges` 0x40000000-0xc0000000 (the CONN-to-AP remap holds base >> 24). Placed at **0xbf000000**, the stock address. Cleared at probe |
| Remap | infracfg 0x380 bits 11:0 = base >> 24 (0xbf), 0x388 bits 27:16 = 0x010 (peripheral window), at probe, as `wmt_allocate_connsys_emi` |
| A-die pins | pins 113-121 mode 1 while on, GPIO mode while off (pinctrl states "on"/"off"; stock `consys_set_if_pinmux`); driving strength not set |
| ROM patches | `soc1_0_ram_{mcu,bt,wifi}_1_1_hdr.bin` from `/lib/firmware` without their 48-byte header (`struct wmt_rom_patch`), offset = header patch address & 0xffff00: mcu +0x0 (105868 B), bt +0x80000 (571017 B), wifi +0x140000 (196164 B) - sizes equal the W2 trace |
| MCU start | mcu+0x114 low half = 0x17 (ROM delsel), mcu+0x150 \|= bits 0/15/21, MCU reset released, poll mcu+0x600 for 0x1d1e |
| Driver | debugfs `b6consys/power` 2 = W1 steps + the above; `ids` shows boot state and the shared-memory base |
| Firmware | `rootfs/build.sh` (mainline profile) copies the six CONNSYS files from `work/super/vendor/firmware` |

Trial (`work/device/w3a/`): leftover CONN domain from V1 again gave IDs 0 on the first `1` (as in W1); after `0`,
`2`: `ip_ver 0x10020300` (2 tries), HW/FW 0x8a00, three patches copied, **MCU boot state 0x1d1e after 2 polls**
(~40 ms); off clean (domain off-0); para/seccfg 00. Certain. No EMI MPU region was needed for the MCU to boot.
Open: the leftover domain at probe (fix: cycle it off at probe), VCN28 HW mode, 0x18d0 OC unmask.
Next W3b: BTIF (UART-like FIFO with DMA at 0x1100c000 in the stock DT), STP framing, WMT sequence from W2.

## W3b: BTIF, STP and the WMT bring-up on mainline (2026-12-09, image 61e0a9747a756830…, kernel #51): **passed**

| Part | Content |
|---|---|
| BTIF | 0x1100c000 (DT `reg-names` "btif"), infra clock `CLK_IFR_BTIF`; init as stock `hal_btif_hw_init` (normal mode, new handshake, FIFOs cleared, trigger levels TX 8 / RX 1, no loopback, no DMA, RX interrupt enabled) |
| TX | polled PIO, **one byte per LSR TEMT** (debugfs `btif_tx` = 2, default). Modes 0 (16/8 bytes by TEMT/THRE as the stock header) and 1 (8 bytes per TEMT) lose bytes: the 26 KB patch then leaves the chip waiting, RESET gets no event (trials 1-3). Byte-wise: patch in 43 ms (stock with DMA ~50 ms) |
| RX | polling LSR data-ready every 1 ms while waiting for an event (works: chip flow control via the handshake, 460-byte frames arrive complete). The PIO RX interrupt (SPI 71) does not work: "low" (stock DT) fires constantly while IIR = 0x1 (nothing pending) - kernel "nobody cared"; "high" never fires. Stock receives by DMA (guess), so this interrupt was probably never used in PIO mode. Open: interrupt or RX DMA for unsolicited events and power |
| STP | plain frames (`80 40 len 00`, CRC 00 00) until SET_STP; then full STP: `b0 = 0x80 \| seq << 3 \| ack`, checksum = sum of 3 header bytes, CRC = Linux `crc16()` LE, ack-only frames of 4 bytes; seq advances per data frame (trial 3 bug: repeated seq, the chip acked the duplicate and dropped it) |
| WMT | the W2 sequence without PSM: REG_READ x3, PDA config + raw patch (12-byte header, 1000-byte fragments; body from file offset 30), RESET, QUERY_STP, SET_STP, QUERY_STP (full), SET_CHIP_ID 0x6765, QUERY_A_DIE, COEX, CONFIG, RF calibration start/get, COEX x3, STRAP, time (0xf0) |

Trial 4 (`work/device/w3b/run4.txt`): all 21 steps, result 0, no CRC errors, no other events, no RX loss. Values as
stock: regs 0x6632 / 0x8a00 / 0x8a00, A-die `01 8b 31 66`, QUERY_STP after SET_STP `db 0e 68 01`, RF calibration
event 454 bytes (stock 460 with framing) after 1.09 s; bring-up 1.33 s from power-on. Off clean, para/seccfg 00. Certain.
Not done yet: the calibration result is not stored (stock backs it up to the EMI for the WiFi driver), no PSM (chip
stays awake while on), no retransmission. Next W4: the WiFi MAC over WFDMA (mt76 mt7663-style firmware loader,
`WIFI_RAM_CODE_soc1_0_1_1.bin`), on top of a chip brought up by `power` = 3.

## W4a: mt76 on the WiFi MAC (2026-12-09, kernel #53, image 35dc3fb668b3d8da…): **in progress**

Design (owner: mt76 variant, option A = mt76 defaults, NVRAM later):
- `mainline/patches/0020-wifi-mt76-mt7615-mt6765-wmac.patch`: compatible `mediatek,mt6765-wmac` in the MT7622 SoC
  glue, MT7663 register map, chip id 0x6632 handled as 0x7663; gated by `soc_mt6765`: no PCIe doorbell write, no
  ROM patch (done by WMT), no "Reset RGU" pulse, no efuse (default EEPROM: chip id, 1 TX chain; random MAC);
  firmware `WIFI_RAM_CODE_soc1_0_1_1.bin` (offload/V3 by default, `prefer_offload_fw=0` = V2).
- DT: `wifi@18000000` (1 MB, SPI 268 level low) as a child of the CONNSYS node; b6-consys creates it on demand
  (debugfs `wifi` 1/0, `low`/`high` trigger) only after a complete bring-up. Test `tools/tests/test_mt76_mt6765.py`.

Trials (`work/device/w4a/`):
1. Image c1e78ac8…: bring-up passed; mt76 `-EBUSY` on its window: b6-consys claimed `top-misc` (0x180b1000, inside
   the 1 MB window). Fix: `mcu` and `top-misc` mapped, not claimed. No mt76 register access (certain).
2. Image 35dc3fb6…: mt76 probes: chip id 0x6632 rev 0, default EEPROM, random MAC, phy0/wlan0 registered, N9
   firmware tk__000200 / 20230822100728, all 5 regions downloaded (override_addr 0, option 2), then
   **FW_START_REQ (cmd 0x02, seq 3) timeout** after 20 s → "Failed to start N9 firmware"; `ip link set wlan0 up`
   = I/O error. WiFi IRQ (SPI 268, low): 4 interrupts. No hang, no bus error.
   Retry with trigger `high` did not run: re-creating the device after removal failed (`-ENXIO: IRQ index 0 not
   found`, b6-consys re-populate bug). BTIF IRQ 318 again "nobody cared" (default `low`; disabled by the kernel,
   bring-up polls, harmless).
   Full dmesg on the device: `/root/dmesg-w4a-2.txt` (p42). Chip powered off afterwards; ~5 min later the
   reader stopped responding (cause open, possibly unrelated to W4a; see STATUS.md).

3. Image 5f419459… (kernel #54): firmware regions with feature bit 7 (gen4m `FW_FEATURE_DL_TO_EMI`: 0xf0177000
   480496 B, 0xf01fe000 145200 B) copied by mt76 into the shared memory at `addr & 0xffffff` (WiFi node
   `memory-region = <&consys_mem>`) instead of FW_SCATTER; start option 0 as gen4m (no delay-cal, no RAM entry).
   **FW_START_REQ answered, N9 runs** (strong evidence: no timeout, N9_RDY seen). `ip link set wlan0 up`:
   V3 (offload): MAC_INIT_CTRL answered, then after the first SET_RATE_TX_POWER batch its REG_READ
   (`MCU_CE_QUERY(REG_READ)` of 0x820c8000, a CONNAC2 address from `mt792x_regs.h`) and every later command
   (SET_RX_PATH) time out → firmware presumably stuck after that read (guess). V2: the first EXT PM_STATE_CTRL
   times out (14 earlier init commands answered). Command layouts checked against gen4m: SET_DOMAIN_INFO V2
   (0x0f) and the per-rate power table (0x5d, 44 + n × 70 B) match. `fw_debug` gave no firmware log.
   Re-create after removal works now (runtime IRQ trigger override removed: it caused a type mismatch with
   the DT and "IRQ index 0 not found").
   Fix for trial 4 (image f51418a6…): module parameter `mt6765_quirks` (runtime), bit 0 (default) skips
   SET_RATE_TX_POWER and its REG_READ, bit 1 skips SET_CHAN_DOMAIN.

4. Image f51418a6… (kernel #55): quirk 1 (no TX power table): SET_RX_PATH times out; quirk 3 (also no
   channel domain): link-up fails at once with -EMSGSIZE.
5. Image 17d581eb… (kernel #56, quirk bit 2 = MCU trace): the firmware sends LP_INFO (0x07, gen4m
   EVENT_ID_SLEEPY_INFO, payload 1) stamped with the seq of the running command, often before the real EXT
   answer. mt7615 treats it as that command's answer (only seq 0 counts as unsolicited): SET_RX_PATH took it by
   chance, UNI DEV_INFO_UPDATE needs ≥ 36 bytes → -EMSGSIZE; afterwards answers are consumed one command late.
   EXT answers for 0x32 (WTBL_UPDATE) and 0x45 carry status 0xfe (others 0; meaning open). Fix for trial 6:
   LP_INFO unsolicited on the SoC, as mt7921 does.

6. Image 08f207ff… (kernel #57): answers pair correctly now. V3: UNI DEV_INFO_UPDATE (0x00020001) never
   answered (only LP_INFO) → the firmware lacks mt76's UNI command family (strong evidence). V2: EXT
   PM_STATE_CTRL never answered; the V2 EXT commands (DEVINFO 0x2a, STAREC 0x25, BSSINFO 0x26, WTBL 0x32) are in
   gen4m's list. Next image b855061a…: V2 by default on the SoC (quirk bit 4 = V3), PM_STATE_CTRL skipped
   (bit 3, as mt76's V3 path); default quirks 0xb.

7. Image b855061a… (kernel #58, V2, quirks 0xf): **`wlan0` up, no command errors**; `iw scan` completes with
   0 BSS: TX ring 4 (management) holds 11 frames, none completed; RX data ring 0 received nothing; MCU rings
   work; txpower 0 dBm (default EEPROM). gen4m CONNAC1 uses TX ring 0 for all data, 3 FWDL, 15 commands →
   gen4m `connac_bus_info` confirms ring 0 only (`tx_ring1_data_idx = 0 /* no used */`). Host-side comparison
   with gen4m before trial 8 (certain from source): TX DMA scheduler (`asicPcieDmaShdlInit`: only group 0
   refills, min 3 / max 0xfff, all queues → group 0, PSE limit 0x18; mt76's MT7663 setup reserves 0x40 pages
   in six groups), WPDMA_GLO_CFG (CONNAC layout: multi_dma_en 2, bit 30 clk_gate_dis, bits 22-24 reserved),
   APSRC sleep-protect bit 4 (HIF+0x160), RX pause threshold 2/2 (HIF+0x260). All applied on the SoC; next
   image: TX ring 0 + gen4m DMA setup.
8. Trial 8 (image 38107004…, kernel #60, quirks 0xf): TX no longer stuck (all five TX queues drained,
   head = tail 11); RX ring 0 (data) still 0 entries, ring 1 (events) works; active and passive scan 0 BSS,
   `wlan0` rx/tx_packets 0; false CCA 0/0 (the PHY sees nothing at all). Logs `work/device/w4a/run8*.txt`,
   `/root/dmesg-w4a-8.txt` on p42. Source finding afterwards (certain): gen4m `connac.c` has
   `downloadBufferBin = NULL`, so the stock stack never sends EXT EFUSE_BUFFER_MODE on this chip; mt76 sends
   it in buffer mode with the generated default EEPROM, which replaces the chip's own eFuse content in the
   firmware (cause of the dead RX: guess, strong lead). Quirk bit 5 `MT6765_SKIP_EEPROM` (default on,
   default mask now 0x2b, trial mask 0x2f) skips it.
9. Trial 9 (image 185b301e…, kernel #61, quirks 0x2f): unchanged. TX drains, RX ring 0 empty, scan 0 BSS,
   false CCA 0/0, txpower 0 dBm. mac80211's software scan sends 21 × (EXT CHANNEL_SWITCH 0x08 + EXT
   TX_POWER_FEATURE_CTRL 0x58), all answered with status 0. Source (certain): gen4m defines
   EXT_CMD_ID_CHANNEL_SWITCH but never sends it; the CONNAC1 firmware tunes the radio itself, driven by the
   gen4 command set (CMD_ID_SCAN_REQ_V2 0x03 = mt76 CE START_HW_SCAN, SET_RX_FILTER 0x0a,
   BSS_ACTIVATE_CTRL 0x11, SET_BSS_INFO 0x12, UPDATE_STA_RECORD 0x13, CH_PRIVILEGE 0x1c). Conclusion (strong
   evidence): the firmware acknowledges the EXT channel switch without tuning; the V2 software-scan model
   does not fit this firmware. Logs `work/device/w4a/run9*.txt`, `/root/dmesg-w4a-9.txt` on p42.

**Mixed mode, step 1 (the owner 2026-12-09): firmware-run scan on the V2 command set.** Quirk bit 6
`MT6765_FW_SCAN` (default on; default mask 0x6b, trial mask 0x6f): mac80211 hardware scan through
mt76's CE START_HW_SCAN (same ID 0x03 and layout as gen4m CMD_SCAN_REQ_V2; scan-done event 0x0d in both);
on interface add the gen4m commands BSS_ACTIVATE_CTRL 0x11 (bss 0, AIS, own-MAC index 1 as gen4m's
cnm.c, broadcast WTBL entry) and SET_RX_FILTER 0x0a (directed | multicast | broadcast), both without waiting
as gen4m sends them; BSS deactivated on interface removal. WTBL size 32 on the SoC (gen4m privacy.h
`WTBL_SIZE 32`; mt76's V2 mode assumed 128, broadcast entry 127 out of range; may explain the 0xfe
answers to WTBL_UPDATE). Step 2 (connect): SET_BSS_INFO 0x12, UPDATE_STA_RECORD 0x13, CH_PRIVILEGE 0x1c.

10. Trial 10 (image a39821a4…, kernel #62, quirks 0x6f): **first reception on mainline.** BSS_ACTIVATE_CTRL
    sent (bss 0, omac 1, broadcast WTBL 31); firmware scan answered with scan-done 0x0d; RX ring 0 carries
    frames (23 after the first scan, 65 after three); false CCA ofdm 18. Each of three scans found the same
    networks, all on channel 1 (2412 MHz, −74/−75 dBm). Scan-done payload (gen4m EVENT_SCAN_DONE):
    seq 3, ucCompleteChanCount 39, state 7 → the firmware did visit 39 channels (2.4 + 5 GHz). Only channel 1
    yields results: cause open (guesses: weak RX without NVRAM/RF settings, TX power 0 dBm for probe
    requests, 60 ms dwell vs. 102 ms beacon interval). Comparison needed: V1 scan at the same place.
    Logs `work/device/w4a/run10*.txt`, `/root/dmesg-w4a-10.txt` on p42.
    V1 comparison at the same place (stock driver, `iw scan`, 2 scans; `work/device/w4a/v1-scan.txt`):
    11 BSS: channel 1 one at −75 dBm (mainline: −74/−75, same), channel 6 four at −58, channel 13 two,
    5 GHz channels 60/100/120. So mainline's sensitivity on channel 1 matches stock; the other channels
    were lost in the driver: `mac.c` drops every RX frame whose channel differs from the configured one
    unless the firmware runs in offload mode (strong evidence). Fixed for the firmware-scan mode.
11. Trial 11 (image a0b63e74…, kernel #63, quirks 0x6f): **scan works on mainline.** Three scans:
    10, 11, 13 BSS on channels 1, 6, 13 and 5 GHz 44/60/100/120; best levels within 1–3 dB of V1 (channel 6
    −57 vs −58, 5 GHz channel 60 −60 vs −60). Mainline found one 5 GHz network more than V1 (channel 44,
    −94 dBm). W4b step 1 done; next step 2 (connect: SET_BSS_INFO 0x12, UPDATE_STA_RECORD 0x13,
    CH_PRIVILEGE 0x1c). Logs `work/device/w4a/run11.txt`, `/root/dmesg-w4a-11.txt` on p42.

### W4b step 2: connect with the gen4m command set (2026-12-09)

V1 capture first (`kmod/b6wlantrace`: kprobes on `wlanSendSetQueryCmd`, `wlanSendSetQueryExtCmd`,
`kalEnqueueCommand`; key material and rekey data blanked in the module; decoder `tools/gen4m_cmd_decode.py`,
`--mask-mac`). Stock WPA2 connect to a 5 GHz AP, certain (capture `work/device/w4b/v1-connect-*.txt`):
INFRASTRUCTURE 0x09 → PM_BSS_ABORT 0x17 → SET_BSS_INFO 0x12 (disconnected: conn_state 1, AP record 0xfe,
bmc 0xff) → REMOVE_STA_RECORD 0x14 → BSS_ACTIVATE 0x11 → CH_PRIVILEGE 0x1c (JOIN, token, band 1/2, 80 MHz:
sco 1, width 1, s1 = centre, dbdc 4, 4000 ms) → grant event 0x10 → UPDATE_STA_RECORD 0x13 state 0 (record 0,
type 0x41, AP WTBL 6, bmc 0xff, rts 3, ampdu 1/1, flags 0x10, BA 64/64, amsdu 1/1, 0x2000) → auth/assoc
frames → WMM 0x1d, 0x7f → SET_BSS_INFO connected (AP record 0, bmc 5, WPA2_PSK 7 / CCMP 6, phy 0x38,
non-HT basic phy 3, RLM from the AP's HT/VHT operation) → STA_RECORD state 2 (need_resp, aid, HT/VHT caps)
→ ROAMING 0x30, 0x90 → CH_PRIVILEGE abort → PM_BSS_CONNECTED 0x16. Keys: CE 0x07 CMD_802_11_KEY (64 bytes;
PTK tx 1 type 1 WTBL 6, GTK tx 0 type 0 keyid 1 WTBL 5, CCMP 4).

Implementation (patch 0020, new `mt7615/mt6765.c`, quirk bit 7 `MT6765_GEN4`, default on, needs FW_SCAN):
own mcu_ops (BSS info 0x12, station record 0x13/0x14, BA no-op: firmware runs BA), `mgd_prepare_tx` →
CH_PRIVILEGE request + wait for the grant (roc event handler does not report gen4 grants to mac80211),
`mgd_complete_tx`/disassoc → abort, BSS_CHANGED_ASSOC → connected BSS info + record state 2 + abort +
PM_BSS_CONNECTED, set_key → CE 0x07 (no MMIO WTBL writes in this mode), WTBL layout as stock (broadcast 5,
AP 6), INFRASTRUCTURE before BSS activation; own hw_scan with the stock timing (dwell/probe/timeout 0 =
firmware defaults instead of mt76's 60 ms). Not sent yet: WMM 0x1d, 0x7f, ROAMING, 0x90.

12. Trial 12 (image 1be3a393…, kernel #64, quirks 0xef): scan as trial 11; `iw connect` (SME connect):
    the connect's one-channel scan ends after 0.2 s, cfg80211 reports "timed out", no auth sent.
13. Trial 13 (image 636ee1f2…, kernel #65, stock scan timing): `iw connect` unchanged (cause open: the
    SME one-channel scan returns no fresh BSS entry; guess). `iw scan freq 2437` then `iw auth … open`:
    **first authentication on mainline**: channel 6 granted (token 1), auth frame sent (try 1/3), AP answered
    status 0 within 5 ms. Association not tried: the AP is WPA2, assoc needs wpa_supplicant + PSK on the
    mainline root (the owner's decision). Logs `work/device/w4b/run12*.txt`, `run13*.txt`,
    `/root/dmesg-w4b-12.txt`, `/root/dmesg-w4b-13-auth.txt` on p42.
14. Trial 14 (kernel #65, WPA2, wpa_supplicant with V1's config copied to p42, mode 600, not in git or logs):
    association works on 2.4 and 5 GHz (status 0, aid, station record state 2 answered); 4-way handshake
    times out (AP reason 15). wpa_supplicant (status lines only): message 1 received, message 2 sent each time,
    TX status ack=0 (certain).
15. Trial 15 (image f7d589ab…, kernel #66): + gen4m WMM 0x1d (44 bytes, ACI order BE BK VI VO, as captured):
    unchanged. Firmware TX_DONE events (0x0f) at disconnect, one per message 2: status 5 FLUSHED.
16. Trial 16 (image 04f9c3bf…, kernel #67): gen4 mode no longer writes WTBL rates by MMIO, TX count 30
    (gen4m retry limit): unchanged. TX_DONE decoded: WLAN 6, TX count 0, rate 0x4b, TID 7, flush reason 9:
    frames reach the station's AC queue but are never attempted.
17. Trial 17 (image 70e5aa32…, kernel #68, runtime diagnostic bits 0x100 keep JOIN channel, 0x200 no
    PM_BSS_CONNECTED, 0x400 EAPOL through ALTX): **ALTX: WPA2 4-way handshake completes on mainline**
    (2.4 and 5 GHz, messages 2 and 4 acked, keys through CE 0x07). DHCP/ping fail (data uses the AC queues).
    Keeping the channel or skipping PM_BSS_CONNECTED changes nothing. Result (strong evidence): the station's
    AC queues are not scheduled by the MAC/firmware; management/ALTX path and keys work. Next: register
    comparison V1 vs mainline while connected (WTBL entry 6, PLE/ARB queue state) to find the gate.
    Logs `work/device/w4b/run14*.txt` … `run17b.txt`.

### Country / regulatory domain (2026-12-10, #95–#97)

- Host: the mainline root had no `regulatory.db` → world domain 00 (5 GHz and channels 12/13 passive only, world
  limits). Now `wireless-regdb` in the image (`rootfs/build.sh`). cfg80211 looks for the file once at its init,
  before p42 is mounted, and stays on 00: `b6-wifi` runs `iw reg reload` once per boot, then `iw reg set`.
- Backend: `b6-wifi country [XX|auto]` (`/etc/b6-wifi.conf` `COUNTRY=`; empty = from the time zone via
  `zone.tab`, Europe/Berlin → DE; fallback 00). Applied at every `up`, on mainline **before** the WiFi start
  (see below). Verified on #97: `country DE: DFS-ETSI` at boot, connected, status bar normal. The UI (Qt later)
  only calls this command.
- **Debian root: the country was not applied until 2026-12-18** (certain). Debian's `wireless-regdb` selects its
  own signature (`regulatory.db.p7s-debian`, alternative priority 100); our kernel carries only the upstream keys
  (`CFG80211_USE_KERNEL_REGDB_KEYS`), so `iw reg reload` failed with ENODATA and `iw reg set DE` returned 0
  without effect: `b6-wifi` logged "country DE", the kernel stayed on 00 (the #97 check was on the Alpine root,
  whose package is upstream-signed). Fix: `update-alternatives --set regulatory.db
  /lib/firmware/regulatory.db-upstream` (same database, upstream signature; `debian/build.sh` hook, set by hand
  on the device), and `b6-wifi` logs a database that does not load. Verified on #160 after a cold boot:
  `country DE: DFS-ETSI`. Effect of 00: 5 GHz passive until a beacon is seen, channels 12/13 passive; no effect
  on the TX power (no per-country power table in our driver, see below) and not the cause of the packet loss.
- V1: 4.19 + stock gen4m, no `regulatory.db` either (`iw reg get`: 00). Not changed; `iw reg set` there needs a
  check (the stock module has its own local regulatory DB and state machine; strong evidence from strings).
- Firmware: stock (single-SKU build, `rlmDomainSendDomainInfoCmd_V2`) sends CMD 0x0f `CMD_SET_DOMAIN_INFO_V2`
  (u32 country = alpha2[0] | alpha2[1] << 8, BW 2.4 GHz 20 MHz / 5 GHz 20/40 (stock defaults), active channel
  list with 4.19 channel flags) at init and from its reg notifier; no per-country TX power table (no
  `TxPwrLimit` file for this chip). Implemented as `mt6765_set_domain` (patch 0020), **off by default**
  (quirk bit 14, `MT6765_G4_DOMAIN`), because:
  - #95/#96: sent during the WiFi start (cfg80211 reg notifier on `iw reg set` right after wlan0 appeared;
    then from `mt7615_start` before `SET_RX_PATH`): the firmware answers no command after it (`SET_RX_PATH`,
    `MAC_INIT_CTRL` time out every 22 s), `b6-wifi up` hangs, the services after it (status bar, serial shell)
    wait; recovery only by reboot. `work/device/w4b/run58-ml95-hang.txt`, `run59-ml96-wifi-stuck.txt`.
  - #97 runtime test (`run60`): on a connected, started phy the command is accepted (payload as intended,
    "AT, 13 + 27 channels", ping to the router fine), but scans right after it returned 0 BSS, and the second
    change (DE) sent no command. With the bit on, a WiFi restart hangs again (command before `SET_RX_PATH`).
  - Open: send it only at the end of `mt7615_start`; understand the empty scans (how the firmware uses the
    channel flags; compare with a stock capture of the 0x0f payload on V1 at WiFi on) before enabling it.
    Without it the firmware runs on its own default domain, as before (#94).

### TX status of fixed-rate frames: packet loss on a weak link (2026-12-18, fixed in #160)

Symptom: 5–100 % ping loss towards the reader on 5 GHz (channel 60, VHT80) whenever the signal average was about
−70 dBm or weaker, SSH unusable; no loss at −64…−66 dBm. Receive direction clean; `station dump` showed several
retries per frame (e.g. 313 retries, 15 failed for 42 frames) while `tx bitrate` stayed at VHT MCS 9.

- Measurement (interleaved runs of 40 pings, `iw dev wlan0 set bitrates vht-mcs-5 1:0-N`, signal −69…−73 dBm):
  default 189–313 retries and 6–15 failed frames per run; capped at MCS 4: 0–15 retries; capped at MCS 1: 0
  retries, 0 % loss. So the link carries lower rates without loss; minstrel did not go down (certain).
- Cause (certain; `rc_stats` of a debug build with `CONFIG_CFG80211_DEBUGFS` + `CONFIG_MAC80211_DEBUGFS`): every
  gen4m data frame has a fixed TXD rate, and most TX status reports arrive without their skb, i.e. with a zeroed
  `ieee80211_tx_info`. For fixed-rate frames `mt7615_fill_txs()` takes the rate flags from that info and adds
  only the MCS index from the TXS: bandwidth and guard interval were lost. Minstrel booked the tries of
  VHT80 SGI MCS 9 to the VHT20 LGI MCS 9 entry or dropped them (invalid for 1 stream); the entry of the rate in
  use showed "1 attempt, 100 %" after 1254 retries, so it stayed the best rate forever.
- Fix (patch 0020, `mt7615_fill_txs`, `mt6765_gen4` only): bandwidth from `MT_TXS1_BW`, guard interval from the
  frame's own rate (probe frames with an skb) or the station's primary rate. Static check in
  `tools/tests/test_mt76_mt6765.py`.
- Result on #160 at −67…−71 dBm: 8 × 80 pings: 0 % in seven runs, 7.5 % in one (before: up to 100 %); `rc_stats`
  (debug build #159) now counts the real attempts (VHT80 SGI MCS 9: 1067/1392, MCS 8: 2912/3028) and the rate
  moves between MCS 7 and 9; 8 MiB over SSH from the reader in 0.9–2.0 s (one run 8.3 s at −71 dBm).
- Remaining then (strong evidence): a frame keeps one rate for all its tries (up to 15, no fallback inside a frame:
  gen4m fixed TXD rate), so a frame sent at a rate that has just become too high is lost after 15 tries
  (`tx failed` still counts a few per thousand on a weak link; TCP recovers). Solved differently on 2026-12-19:
  "Rate table" below.
- `txpower 0.00 dBm` in `iw` is the default EEPROM's table (no calibration data), not the real power: VHT80
  MCS 8 reaches the AP with 96–99 % success at a −68 dBm downlink, which 0 dBm could not (strong evidence,
  indirect; the AP's RSSI of the reader was not read).
- Logs: `work/device/2026-12-18_wifi/`. The production config keeps mac80211 debugfs off; for `rc_stats` build
  with `B6_EXTRA_CONFIG` (both options above).

### Rate table: fallback inside a frame (2026-12-19, trial kernels #166–#170)

Question: why did frames sent through the WTBL rate table fail in trials 20–23, and can the hardware's own
fallback (8 table entries per station) be used instead of one fixed TXD rate per frame? Diagnostic quirk bits
(runtime, `/sys/module/mt7615_common/parameters/mt6765_quirks`): 15 = data through the firmware's table, 16 = log
TX status reports (rate, tries, last table index; 19 = only reports with retries), 17 = station record with the
peer's LDPC bits. Link during the trials: 5 GHz VHT80, −61…−65 dBm. Logs: `work/device/2026-12-19_wifirate/`.

- **The firmware's table failed because of LDPC (certain).** #166, bit 15: every frame VHT MCS 9, 30 tries, no
  ACK, ping 100 % loss; the same MCS 9 as fixed TXD rate: 1 try. Our station record carried the peer's VHT RXLDPC
  bit (`vht_cap_info` 0x…f4; mac80211 keeps that bit whatever we advertise), stock's does not (0x…e5, HT 0x8ee):
  the firmware builds the table with LDPC, and LDPC frames of this chip are not received (trials 24–28). With the
  LDPC bits cleared in the record (#167): MCS 9, 1 try, 0 % loss, 16 MiB over SSH in 1.2 s. This was the "cause
  open" of trials 20–23.
- **The firmware does not adapt its table (strong evidence).** Forced failure (bit 17 after an association with
  fixed rates, then bit 15): 41 frames in 6 s, all 30 tries at MCS 9, never a lower rate; the same with the
  stock values in the auto-rate registers (AGG 0x22010 `0x02701f03`, 0x22018/0x2201c 0; mainline writes
  `0x00490200`, `0x11112227`, `0x11111111`). Stock polls statistics every second (`GET_STA_STATISTICS` 0x85,
  `GET_STATISTICS` 0x82, `PERF_IND` 0x7e); whether that drives the firmware's adaptation was not tried. Not needed:
- **mt7615's own scheme works next to the gen4m firmware (certain for the mechanism).** The driver writes
  minstrel's rates into the station's WTBL rate table through the MAC registers (`mt7615_mac_set_rates`, skipped
  on MT6765 since trial 15) and the hardware falls back inside a frame, 2 tries per entry. #169/#170: rates capped
  with `iw … set bitrates vht-mcs-5 1:0-3` → 50 of 50 data frames at MCS 3 (the table is ours); under load
  17 998 frames, 39 retries, 0 failed, frames with 3 tries end on table index 1; forced failure: 12 tries
  (2 × 2 × 3 rates), final rates three and more MCS below the first entry.
- The firmware fills the table again when it gets a station record, and once about 12 s after a reassociation
  (first traffic; guess: its block-ack setup): 1–2 frames go out at MCS 9. The driver writes the table again
  after the associated record and whenever a TX status shows a rate that is in neither of its two rate sets
  (log line "rate … not from the rate table", at most every 100 ms).
- A frame that failed after all tries reports table index 0 (seen with 12 tries); the status code then counts
  the tries from the first entry so that minstrel books them to the right rates.
- Implementation: patch 0020, quirk bit 18 `MT6765_HOST_RATE` (default on; off = the fixed-rate scheme of #160),
  station record without LDPC bits. Static checks in `tools/tests/test_mt76_mt6765.py`.
- **Open:** behaviour on a weak link (≤ −70 dBm: the case of 2026-12-18) is not measured yet; minstrel's
  `rc_stats` with the new scheme not read (needs the debug build); 2.4 GHz not retested.
- Patch workflow: `tools/patch_regen.py` rewrites the patch from the edited kernel tree (unpatched copies in
  `work/src/mainline/pristine`).

### Power save (2026-12-20, #176–#190: works; `work/device/2026-12-20_wifi-ps/`)

Why: WiFi connected and idle costs 81 mA on top of an idle reader at 55 mA (`docs/power-mainline.md` "Awake
budget"); power save was never on.

**What exists.** Quirk bit 20 (`MT6765_PS`, read at a WiFi start; `b6-wifi` sets it): mac80211's
`SUPPORTS_PS` + `SUPPORTS_DYNAMIC_PS`, and a PS change sends gen4m's profile (`CMD_ID_POWER_SAVE_MODE`, CE 0x05,
`struct CMD_PS_PROFILE`: BSS index, profile, 2 reserved bytes; 2 = fast switch = stock's default
`CFG_INIT_POWER_SAVE_PROF`, 0 = active). Before: mt7615 sets `SUPPORTS_PS` only for its offload firmware, so
mac80211 never asked. The stock kernel has `CONFIG_CFG80211_DEFAULT_PS` off: V1's 45 mA for connected idle was
probably measured without power save (guess).

**Cause of the lost frames (certain; shown by an intervention).** `mt7615_mac_init_radio()` rewrites the RX
routing register `MT_DMA_RCFR0` (0x27070): management and control frames to the host instead of the MCU. The
gen4m-type firmware writes the same register when it starts and needs those frames (beacon sync and TIM, block
ack requests). The two writes raced. Firmware's value last (0xc15f001e / 0xc15d001e): good session. mt76's value
last (0xca570002, about 6 of 10 starts): the firmware never saw a beacon, so with power save nobody acted on the
TIM. The register separated 8 of 8 traced starts; writing the firmware's value back in a bad session repaired it
within 2 s (LPON 0x5c → 0x60007700, beacons to the host stop). Fix (#187): mt76 leaves the register alone on this
chip. 10 of 10 starts then came up good.

**Consequence: the firmware runs block ack (#188–#190, strong evidence).** With the management frames at the
firmware it answers the access point's ADDBA requests itself and sends its own (stock's design: events
`EVENT_ID_RX_ADDBA` 0x0a, `RX_DELBA` 0x0b, `TX_ADDBA` 0x2e). Three things were missing, and without them a
session had no aggregation (15–25 Mbit/s instead of > 100; before #187 that was the state of the "good" 4 of 10
sessions):

1. **PMF connections need the IGTK in the firmware.** On a WPA3-SAE network with management frame protection
   every agreement was deleted 2–3 ms after the request (RX_ADDBA + RX_DELBA pairs, repeated for minutes). The
   driver kept the IGTK in mac80211 only. Now installed as stock does (`wlanoidSetAddKey`: cipher BIP = 6, group
   key id 3, the BSS's broadcast entry). Control: with the key withheld (quirk bit 22) the deletions and the low
   throughput are back; the same access point joined as WPA2 without PMF never showed them. The pairwise key's
   `ucMgmtProtection` alone (#188) did not help and stays 0 as in stock's station mode.
2. **The host has to know the RX agreements.** The RX_ADDBA / RX_DELBA events start and stop mac80211's
   offloaded RX session (`ieee80211_start_rx_ba_session_offl`); mt76's reorder buffer starts at the event's
   sequence number. Without a session mac80211 answers the first aggregated frame with a DELBA.
3. **No ADDBA requests from mac80211** (`TX_AMPDU_SETUP_IN_HW`): the answers would end at the firmware, and
   mac80211's timeout would delete the firmware's agreement. Unicast QoS data goes out without `BA_DISABLE`; the
   firmware aggregates the TIDs it has an agreement for.

**Results on #190** (laptop pinging 4 times per second, throughput = 16 MiB through SSH):

| Check | Result |
|---|---|
| 10 WiFi starts, power save on, 15 s each | 457 pings, 0 lost, median 4 ms, 99 % ≤ 126 ms, max 203 ms |
| Throughput, PMF, power save on / off | 108–111 down, 178–200 up / 102–113 down, 178–186 up (Mbit/s) |
| Before, session with host-run block ack | about 120 down, 111 up |
| Two 20 s system sleeps | good state and power save back after each wake, 0 lost |
| Four roams 2.4 GHz ↔ 5 GHz | good state after each; pings lost only during the roam itself |
| WPA2 without PMF (run time only) | agreements stay, 80–105 down, 140–150 up |
| Fallback (bit 21) | connects, 100–113 down, 41–90 up |

The 1 s stalls about 20 s after an association (seen on #187 with and without power save) are gone with the
block ack fix (10 of 10 windows).

**Switches.** `b6-wifi powersave on|off` (`POWER_SAVE` in `/etc/b6-wifi.conf`; on unless `POWER_SAVE=no`; bit 20
is set or cleared before every WiFi start), in Settings → WiFi → Advanced settings. Quirk bit 21
(`MT6765_HOST_BA`) = behaviour before #187 (mt76's routing write, block ack by mac80211; racy: no power save
then). Bit 22 (`MT6765_DBG_NO_BIP`) = IGTK only in mac80211.

**Diagnostics kept:** debugfs `mt76/mt6765_beacons` (beacons of the joined BSS that reached the host; with the
firmware in sync only the first ≈ 12 after an association, and about 2 per second while power save is on),
`runtime-pm`, `regidx`/`regval` (host reads of a dozing MAC return 0: pause power save for a read), quirk bit 2
(MCU trace; `baev.py` in the log directory lists the block ack events).

**Open:** (a) the current that power save saves is not measured (needs the reader on battery); (b) a
BIP-protected broadcast deauthentication with the IGTK in the firmware is not tested (no way to trigger one
here; the unicast case passed: "Reconnect" in the UniFi controller on the PMF connection, #190, WiFi back
after a couple of seconds, the owner 2026-12-20); (c) a DELBA event that overtakes its ADDBA inside mac80211's work item would leave the host without a
session until the next request (not seen); (d) during a full scan pings are held for more than 1 s; (e) at WiFi
restarts the access point sometimes answers "rejected temporarily" (status 30) and the association takes up to
about 10 s; (f) one session on #187 reached full throughput with PMF although its agreements were deleted in the
first 35 s: not explained.

#### History: the search (#176–#186)

**Before the fix (#176–#186): it worked in about half of the WiFi sessions.** In the others 50–100 % of
incoming pings are lost and the rest arrive 1–5 s late (laptop pinging 4 times per second). Over all runs 41 of
101 WiFi starts were good. Per session it is all or nothing.

| Finding | Evidence |
|---|---|
| The loss is on the way in | Reader stamps every echo request (raw socket): each request that arrives is answered at once; the request leg carries the delay (`pstest8`) |
| The firmware really dozes | With the profile on, the MAC registers read zero from the host except for wake-ups of 2–4 ms every 102.4 ms, locked to the beacons within ±0.2 ms (`pstest15`, `pstest16`) |
| Bad session = no reaction to the TIM | The chip wakes for every beacon and sleeps again while the access point holds our frames; in good sessions it stays awake 0.2–1.2 s after traffic |
| Fixed per firmware start | 4 WiFi starts × 4 associations (both bands): all 16 windows matched their session (`pstest14`) |
| Marker without power save | In a bad session RMAC 0x10/0x14 (an address register the firmware writes about 0.5 s after the association) stays zero, LPON 0x5c stays 0x40007700 instead of 0x60007700, and **every** beacon is passed to the host; in a good session only the first ≈ 12 beacons after an association are. Seen with bit 20 clear too: 8 of 16 starts (`pstest17`) |

So the firmware comes up in one of two states at every start, with or without power save; in one of them its
hardware beacon handling (filter + TIM check) never switches on. Without power save that state is harmless (and
went unnoticed); with power save nobody acts on the TIM. Stock's own snapshot (`work/device/w4b/v1-wlanregs-5g.txt`,
connected, traffic) also shows RMAC 0x10/0x14 at zero, so the register alone is not the fault; what stock's LPON
looked like is not recorded.

**Ruled out before the cause was found** (each with ≥ 8 sessions unless noted):

1. DTIM period: the firmware gets the right value (1 on 2.4 GHz, 3 on 5 GHz; logged since #177).
2. When `PM_BSS_CONNECTED` is sent: #178 sends it as stock, with the first beacon after the association
   (`aisUpdateBssInfoForJOIN` defers it to `scanProcessBeaconAndProbeResp`), the profile after it. Kept, no effect.
   A further 3 s between the two (#181): no effect, removed.
3. Band, association order, reassociation: no effect.
4. Host register access while the MAC sleeps: mt76's rate-table writes incl. the TSF latch in LPON TCR (quirk bit
   18 off) and SCS off: no effect. (Host reads of a sleeping MAC return 0; mt76's `mt76_set`/`rmw` on MAC
   registers would then write garbage. Not the cause here, but a reason to keep host MAC access out of a
   power-save design.)
5. Ownership: mt76's runtime PM (firmware own when idle; the handshake works on this chip, `runtime-pm` debugfs,
   usable in the gen4m mode since #179) does not change the outcome (5 sessions).
6. Shared memory left over from the previous session: cleared at every start (#182): no effect, removed.

### WiFi power through rfkill (2026-12-12, kernels #128/#129, certain)

- b6-consys registers an rfkill switch `b6-consys-wifi` (type wlan). Unblock = CONNSYS start (W3b sequence) +
  mt76 device (`wlan0` appears ~1.4 s later); block = mt76 removed, CONNSYS off. The switching runs in a work item:
  removing mt76 unregisters its wiphy rfkill, which takes the rfkill core lock `set_block` is called under.
  Blocked at boot (`b6_consys.wifi_boot=1` starts it): user space sets the country first (a domain change during
  the firmware start hung it, #95/#96). A failed start blocks the switch again. debugfs `wifi` stays (synchronous,
  keeps the rfkill state in step).
- `CONFIG_RFKILL_INPUT` (only switchable off with `CONFIG_EXPERT`): registering a blocked persistent switch also
  sets the global WLAN state to blocked, so mt76's own switch (`phyN`) registers blocked; `b6-wifi` unblocks it
  (NetworkManager does the same). #128 failed "wlan0 up" because of that.
- System sleep: the kernel switches WiFi off before the sleep (was: refused) and starts it again after the resume
  if unblocked (#128: RTC wake after 15 s, `wlan0` back 1.4 s after resume). User space still has to set MAC and
  connection on the new `wlan0`; `b6-suspend` (WIFI_SLEEP=off) stops and starts `b6-wifi` around the sleep, so its
  path is unchanged. mt76 logs one `page_pool_release_retry() stalled` 60 s after the removal (harmless, guess).
- Verified on #129: WiFi at boot through `b6-wifi` (rfkill), off/on cycles, CONNSYS off within ms of the removal.
- Reconnect after a kernel-path sleep (2026-12-13, certain): WiFi itself reconnected (same wpa_supplicant), but the
  new `wlan0` had a random MAC: mt76 takes its address from the DT node (`mac-address`/`local-mac-address`) and
  otherwise picks a random one, so `b6-wifi`'s fixed MAC was lost and DHCP handed out a new address (looked like
  "no reconnect": the old IP and SSH session were gone). Fix: before the device is removed, b6-consys stores
  `wlan0`'s current MAC in the wmac DT node as `local-mac-address` (`wifi_keep_mac`, `of_update_property`); the next
  start uses it. Verified: 3/3 SPM sleeps (release kernel) and 5/5 (debug kernel) kept MAC and IP, link up.

### Firmware analysis (2026-12-09, `WIFI_RAM_CODE_soc1_0_1_1.bin`, scratchpad only, nothing of it in git)

- CPU Andes NDS32 (strong evidence: 2613 `ret5`); `nds32le-elf-binutils` (Arch extra) disassembles it cleanly.
- Trailer: 5 regions; 3 small encrypted ones (0x57000 0xf50, 0x02010000 0x150, 0x40100200 0x2590; feature 0x7),
  2 plain (0xf0177000 0x754f0 and 0xf01fe000 0x23730, feature 0x80 = the DL_TO_EMI regions): ~98 % readable;
  entropy ~6.6 bit/byte (code, not encrypted). ~3000 log strings with function names, each referenced once.
- `$gp` is set by the ROM; RAM functions are installed into gp-relative ops tables (e.g. 0xf018d020 fills the
  TX-control table, slot 0x28 = `TxPauseStaAcQ` 0xf018db70: per-WLAN pause-reason bitmap at 0xf0221d9c).
  Callers through these tables need the gp value (ROM) or runtime data. Logging/levels and part of the logic live in
  the ROM (not available).
- Firmware log: gen4m CE 0xc5/0x8d produced no 0x27 events; the stock EMI log rings (EMI +0x36500, header with
  "EMIFWLOG", set up by b6-consys before the MCU boot, debugfs `b6consys/fwlog`) stay empty: routing is decided
  in the ROM; not solved.
- **Correction:** trial 19 read ARB TQSW0 (0x20d00) = 0 and called the WMM-0 queues "not started". V1, connected and
  passing traffic, reads the same (TQSW0 = 0, TQSW2 = 1, +0x110 = 1; `kmod/b6wlanregs`): not the cause (certain).
- **MCU memory over WMT** (b6-consys debugfs `peek`, WMT REG_READ executed by the MCU; ~7 ms per word): EMI
  (0xf0140000 matches the patch file), the vector table at 0x0 (NDS32 `j`), RAM blocks 0x0-0x7ff, 0xf400-0xfbff,
  0x10000, 0x13c00-0x23fff, 0x54000-0x55bff, and after WiFi on the three encrypted firmware regions in decrypted form
  (0x57000, 0x02010000, 0x40100200) are readable; the **ROM reads back as zeros** (reset target 0xf0c2, call target
  0x26b8, samples 0x5000-0x53000) while RAM next to it is readable: masked for data reads (strong evidence); no
  filter found in the MCU RAM patch. The host window (0x0700c base, 64 KB at host 0x90000) reaches only the WiFi MAC
  bus. Dumps in `work/re/connsys-mem/` (not in git).
- **V1 vs mainline register diff** (PLE, ARB, DMASHDL, PSE, AGG, TMAC, WTBL-on; WTBL entries deliberately not read:
  keys): besides mt76's own MAC init values, PLE `INT_ERR_STS` (0x8028) bit 31 set only on mainline; in the newer
  gen4m PLE maps bit 31 = `DRR_STA_WMMID_ERR` (same layout on MT6765: guess). Cause: mt7615 `add_interface` puts a
  station in WMM set 1 (`wmm_idx = type != AP`), TXD `q_idx = 1 * 4 + AC`; the firmware keeps the BSS in set 0 (stock
  `wmm_set = 0`). Fix: gen4 mode `wmm_idx = 0` (image #72): handshake without the ALTX diagnostic, INT_ERR_STS 0.
- **Rates** (trials 20-23, TX_DONE status 3 = no ACK after all tries): data via the WTBL rate table went out at
  VHT MCS7 even on 2.4 GHz, 30 tries, no fallback: the firmware does not adapt the WTBL rates with our setup (cause
  open). Fixed TXD rates work (diagnostic quirk bit 12 + `mt6765_dbg_rate`: OFDM 6M and HT MCS0/3/5/7 0 % loss).
  Fix: gen4 data frames carry minstrel's primary rate (`sta_rate_tbl_update`) as fixed TXD rate, probes their
  probe rate, at least 15 tries (#75/#76).
- **LDPC** (trials 24-28): with minstrel rates every HT/VHT frame failed, also MCS0; `disable_ampdu` and
  `disable_sgi` no change, `disable_ldpc` → DHCP, 0 % loss, HT MCS7 65 Mbit/s. LDPC TX is not received (strong
  evidence; V1's STA records carry no LDPC). Fix #77: LDPC caps cleared on MT6765 (HT, VHT RXLDPC) and the TXD LDPC
  bit never set.
- **State (image #77, default quirks, no wpa_supplicant overrides):** 2.4 GHz works (DHCP, ping 0 % loss, 1400-byte
  ping 0 % loss, HT MCS7). 5 GHz: the link drops ~4 s after connect and wpa_supplicant reconnects on 2.4 GHz unless
  the channel privilege is kept (quirk bit 8); with it, VHT TX works (MCS8, status 0) and DHCP works, but unicast RX
  fails (ping 100 %): open (guess: bandwidth/channel state after the channel abort).
- WiFi off/on without a CONNSYS power cycle left `ip link set wlan0 up` failing (EIO): mt76 reloads its firmware into
  a still-running WiFi MCU. Stock keeps CONNSYS on (shared with BT/FM/GPS) and switches the WiFi function over WMT.
  **Fixed (image #78, trial 30):** b6-consys counts CONNSYS users (WiFi, debug; BT later): `wifi 1` runs the full
  start itself (one automatic retry for a CONN domain left on by V1, chip ID 0), `wifi 0` removes mt76 and powers
  CONNSYS off when no user is left; >= 5 ms between off and on (MT6631 datasheet: supply settling <= 4 ms).
  3 cycles: interface up 1.8-2.1 s after `wifi 1`, connected, DHCP, ping 0 % loss, fully off after `wifi 0`.
  With BT, WiFi off while BT stays on will need the stock WMT WiFi function off/on (capture on V1 first).
- MT6631 (A-die, RF only) datasheet and a schematic of another MT6765/MT6631 board (vendor documents, in
  `dumps/vendor-docs/`, not in git): 1x1 802.11ac, 20/40/80 MHz, VHT80 MCS9 (the RF supports 80 MHz: the 5 GHz RX
  problem is configuration); supply order AVDD18 before AVDD28/AVDD33 (b6-consys: VCN18 first, off last: matches);
  supplies 150/30/500 mA; BT 4.1. MAC/baseband (LDPC, rates) are in the MT6765 D-die: not covered. The schematic's
  WF_CTRL0..2 are MT6631 outputs for an external front end; the stock B6 DT configures no such pins.
- **5 GHz VHT80 works (image #88, trials 31-50, 2026-12-09).** Test AP ch 60 (5300 MHz), VHT80, 160-capable.
  Before: connect, then beacon loss after ~4 s (keep-channel diagnostic: link held, DHCP, but no unicast RX at VHT;
  HT40 without VHT worked). An RX descriptor log (quirk bit 13) showed only legacy 6 M frames from the AP reaching
  the host, none rejected by the driver. Three causes, each confirmed by a trial:
  1. mt7615 advertises 160/80+80 MHz; mac80211 joined at 160 MHz and `g4_chan` has no 160 case: channel privilege
     and BSS info carried 20 MHz (MT6631: 80 MHz max). Fix: no 160/80+80, short GI 160 or EXT NSS BW for MT6765.
     The channel fields then match V1 (sco 1, width 1, s1 58).
  2. The group-key BSS info update (`mt7615_set_key` -> `add_bss_info`) went out as "disconnected": the firmware
     dropped the link state; beacon loss once the channel grant was released. Fix: connected while associated.
  3. VHT RX LDPC was advertised; the AP sent LDPC-coded VHT frames that never arrived. Stock ANDs its LDPC/STBC
     defaults with the firmware's PHY capabilities (`nicCfgChipCapPhyCap`, `docs/vendor-sources.md`) and, as V1's
     station record shows, runs without LDPC. Our earlier clear had no effect: `ieee80211_register_hw` copies the
     5 GHz band (VHT EXT NSS BW flag), later changes to mt76's band are not advertised. Fix: the cap fix-up also
     covers `wiphy->bands[]`.
  Also `vht_op_mode` in the station record (peer width/NSS, as gen4m; was 0 = 20 MHz). Ruled out: WF DMA DCR0
  (V1 value set at runtime, no change), A-MPDU/A-MSDU limits, power save (trials 33-35, 46).
  Result: 0 % ping loss, RX VHT MCS 9 80 MHz short GI (mt76 shows "NSS 2": STBC space-time streams counted as
  spatial streams; 1x1 chip). Without a band restriction the reader now chooses 5 GHz and stays. 2.4 GHz
  unchanged (HT MCS 7). Register snapshot extended (`cfg`, `rmac`, `wfdma`; V1 vs mainline at 5 GHz:
  `work/device/w4b/{v1,ml}-wlanregs-5g.txt`). New diagnostics: quirk bit 13 (RX descriptor log, group 4 left out:
  addresses), MCU trace (bit 2) prints the payload of BSS_ACTIVATE/BSS_INFO/STA_RECORD/CH_PRIVILEGE in
  `tools/gen4m_cmd_decode.py` input format (never key commands). Logs `work/device/w4b/run30*.txt` ... `run50.txt`.
- **WiFi as a service on the mainline root (2026-12-09).** `b6-wifi` detects b6-consys and switches WiFi through its
  debugfs `wifi` (no Android chroot); the mainline profile enables `b6-wifi` and `b6-ntp`. Same fixed MAC as V1
  (`/var/lib/b6-wifi/mac`, copied once from p50), so both systems get the same DHCP address. Boot test (#88, #89):
  WiFi up by itself, 5 GHz VHT80, 0 % loss, NTP running. The boot showed the BTIF RX interrupt storm again on every
  CONNSYS start ("irq 318: nobody cared", 100000 calls, then disabled): RX is polled, so #89 leaves the interrupt
  off (debugfs `btif_irq` `low`/`high` for diagnostics, default `off`); WMT bring-up unchanged (21 steps, polled).
  WiFi off warned in mt76 (`__netif_napi_del_locked`, `page_pool_disable_direct_recycling`: upstream
  `mt76_dma_cleanup` deletes RX NAPI instances that are still enabled; upstream never removes this device at
  runtime). #90 disables them first (MT6765 only). Result: 3 service restarts, 0 % loss each, 0 kernel warnings.
- **Power, first numbers (2026-12-09, #90, battery, frontlight off, display idle, `current_now` 1 s samples, 150 s
  each):** WiFi connected and idle 187 mA, WiFi off (CONNSYS off) 104 mA: WiFi costs ~83 mA (strong evidence for
  this setup; one run). The third phase never ran: the reader suspended (below).
  Repeated with #91 and V1 (battery, frontlight off, display idle; `work/device/w4b/power-{ml91,v1}.txt`):

  | | WiFi off | WiFi on, idle, 2.4 GHz | cost | 5 GHz VHT80 |
  |---|---|---|---|---|
  | V1 (stock 4.19 + gen4m) | 62 mA | 107 mA | +45 mA | not measured (stock ignores `freq_list`) |
  | mainline #91 | 105 mA | 152 mA | +47 mA | 187 mA (+82 mA) |

  On 2.4 GHz the WiFi cost is the same as stock (strong evidence, one run each, 120-150 s of 1 s samples). The
  ~43 mA gap is the mainline base system (WiFi off on both; mainline powers CONNSYS off, V1 only the WiFi
  function), not WiFi: CPU idle states / DVFS / unused blocks, a separate power item. V1 WiFi-off still has
  CONNSYS on, so its WiFi cost is a lower bound (guess).
- **Hang on battery = auto sleep.** The p42 root predated the mainline profile's power settings (`AUTO_SLEEP=10`,
  old `b6-suspend` without `SYSTEM_SLEEP`): on battery (no USB stay-awake) `b6-suspend` suspended after 10 min idle;
  kernel suspend does not resume on mainline. Fixed on p42 (config + `b6-suspend` as the repo); the other overlay
  files on p42 were current or profile-specific.
- **Beacon loss every second (fixed in #91).** wpa_supplicant logged `CTRL-EVENT-BEACON-LOSS` once per second on every
  connection (2.4 and 5 GHz), the link held (mac80211 probed the AP each time). mac80211's `beacon rx` counter:
  ~9.5 beacons/s until ~30 s after connecting, then frozen; traffic does not bring them back; data unaffected.
  The firmware stops passing beacons to the host (its 30 s timer is not the 4 s join grant; mechanism not
  identified). Stock monitors the link in the firmware (`EVENT_ID_BSS_BEACON_TIMEOUT` 0x13 with a reason code,
  `nicEventBeaconTimeout`), which mt76 already maps (connac `MCU_EVENT_BSS_BEACON_LOSS`, same layout). #91:
  `CONNECTION_MONITOR` + `IEEE80211_VIF_BEACON_FILTER` for MT6765, the reason code is logged. Result: 0 beacon
  losses, no probe per second (part of the WiFi power cost, guess), ping 0 %. Open: a real loss (AP off) still
  needs a test that the firmware event arrives and wpa_supplicant reconnects.
- **AP loss test (router WiFi off ~60 s, on again; 2026-12-09, logs `work/device/w4b/run5{2,3,4}-*.txt`).**
  Detection: neither mainline (#91, #92) nor V1 noticed the loss; both stayed "connected" until the restarted router
  sent a deauthentication (reason 3). No firmware beacon-timeout event on either system: the firmware's own link
  monitoring does not trigger here (stock behaves the same; strong evidence, one test each). gen4m only sets
  `ucBeaconTimeoutCount` on the host; candidates stock sends and we do not: `CMD_ID_INFRASTRUCTURE` 0x09 (before
  the join), `CMD_ID_ROAMING_TRANSIT` 0x30 (after).
  Recovery: V1 reconnects (2 failed attempts while the router starts, then 2.4 GHz). Mainline stays in SCANNING:
  #91 with a firmware scan that never ended (`iw scan`: -EBUSY); #92 (scan watchdog, 20 s: cancels a scan without
  "done" event, releases a join grant left without association) did not fire. There scans complete but return only
  channel 1 (5 BSS, all 2412 MHz), the router never appears. A WiFi restart (CONNSYS off/on) fixes it at once (both
  bands, 10 BSS, connects). Trigger: deauthentication followed by a failed authentication (channel grant token 2).
  Lead (guess): a stale scan-done event ends the next scan early (mt7615 does not check the scan sequence number);
  afterwards RX frames get the current channel (2412) instead of the scanned one. Next: reproduce without the router
  (authentication to an absent BSSID), MCU trace of the scan events.
  **Resolved (#93, #94, 2026-12-10):**
  - Cause of the missing reconnect (MCU trace, `work/device/w4b/trace-run57.txt`): the router's deauthentication is
    followed by an authentication attempt to the vanished AP; it times out. mac80211 does not call
    `mgd_complete_tx` on an authentication timeout (`ieee80211_destroy_auth_data(..., NULL)`), so the join channel
    grant (CH_PRIVILEGE) stayed with the firmware. Later scans: the firmware reports 40 channels done (matching
    sequence number), but passes only frames of the channel it holds/started with: results from channel 1 only.
    #94 releases the grant when mac80211 clears the BSSID without association (`mt6765_join_ended`), as gen4m
    aborts on every join failure. Router test: grant released at once, reconnect as soon as the router is back.
  - The stale-scan-done theory was wrong for this case (no stale event in the trace); #93 still ignores "done"
    events with a foreign sequence number, as gen4m's `scnEventScanDone` (cheap protection, never seen firing).
  - Detection: #93 keeps mac80211's connection monitor (only the vif BEACON_FILTER flag, no CONNECTION_MONITOR):
    no false disconnects in 3 min idle. Router power pulled: the firmware reported a beacon timeout (reason 3,
    null-frame threshold) ~1-2 min after the loss, mac80211 disconnected (reason 4), reconnect after the router
    restart. When the router switches its WiFi off cleanly it deauthenticates the clients first (immediate).
  Logs `work/device/w4b/run18*.txt` … `run29.txt`, `v1-wlanregs*.txt`, `ml-wlanregs.txt` (MACs masked).

Open: why the firmware does not answer FW_START_REQ (solved in trial 3, see above); event ring/interrupt (4 IRQs: probably the
download events, i.e. the IRQ works at least partly; guess), start address/option vs gen4m's connac FW start
(`wlanImageSectionDownloadStage`/`wlanConfigWifiFunc` in gen4m), DMA reachability of normal memory (stock uses the
3 MB region at 0xbe000000; guess), V2 firmware path; fix the re-populate IRQ bug; BTIF IRQ default.
