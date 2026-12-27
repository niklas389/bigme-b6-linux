# M4 panel-safety review (mainline display)

Read-only review, 2026-12-08, before any mainline code touches the display path. Builds on
`docs/eink-driver.md` (frame format, stock TPS65185 sequence, trace), `docs/hardware.md` (pipeline) and
`docs/safety.md` rule 6. Sources added here: LK logs (`work/device/logstore/*_type1.txt`), stock DT/overlay,
stock `mt_gpio` at idle (`work/device/mainline-m3f-1/stock-epd-pins-idle.txt`), mainline 7.3.8 source.

## What can damage the panel

Damage needs the high-voltage rails (VPOS/VNEG ±15 V, VGH/VGL, VCOM) **on** while the source/gate drivers do
not receive a correct, DC-balanced frame sequence: a DC bias held on pixels (rails on, scanout stopped or
frozen), a wrong VCOM, or wrong drive data over many updates. With the rails off (TPS65185 STANDBY or SLEEP) the
drivers cannot move particles; DSI traffic and ICN6211 configuration alone are harmless (strong evidence: the
control lines are bits in the image, the drive voltages come only from the TPS65185).

## Findings

| # | Finding | Confidence |
|---|---|---|
| F1 | LK drives the panel itself (boot logo, off-mode charging screen): TPS65185 power on (VADJ 0x03, UPSEQ 0xe1/0x00, DWNSEQ 0x1e/0x00, ENABLE 0xaf), DSI scanout, then **ENABLE 0x6f (STANDBY)** — in all 6 stored LK boots that touched the panel, the last panel event before the kernel handoff is a power-down (2 × on, 2 × off each). | certain |
| F2 | LK cycles the panel on **every** boot, software reboots (`BOOT_REASON: 4`) included: VCOM set, logo update, power-down before the jump (M4-0 run 1 log). (The first reading "LK skips the panel on reboot" was wrong: those ~1300-line logs are preloader-only, ending at `[BLDR] jump to 0x48000000`.) After a reset with the rails on, LK switches them to STANDBY at its first power-down, ~3.9 s after LK start. | certain |
| F3 | LK's register dump after power on: VCOM1/VCOM2 = 0x1c/0x01 → 0x11c × 10 mV = **2.84 V (−2840 mV)** = `vcom` partition; REVID 0x66; PG 0xfa; ENABLE reads 0x3f after writing 0xaf (ACTIVE bit self-clears). | certain |
| F4 | Control pins (overlay pin states, pinmux = GPIO << 8): **GPIO19 PWRUP**, **GPIO45 WAKEUP**, **GPIO43 VCOM_CTRL**, GPIO25 ("tps65185int" states, output). Stock idle: GPIO19 out low, GPIO45 out **high** (chip awake in STANDBY, temperature read every 10 s), GPIO43 out low, GPIO25 in mode 3 (not GPIO; the int states are unused at idle). GPIO20 = frontlight enable (LM3630A), next to PWRUP. | certain |
| F5 | Mainline so far: i2c1 (ICN6211, TPS65185, SYV776A) not described; no node references GPIO19/25/43/45; the overlay's TPS65185 pin states land on the real `pio` but are unreferenced (never applied); pinctrl-paris and EINT init do not change GPIO outputs. Mainline boots therefore leave the panel power exactly as LK left it (STANDBY). | strong evidence (code + DT); pin levels under mainline not yet read |
| F6 | Mainline has **no MT6765 display support** (no mmsys routing, no OVL/RDMA/DSI/MIPI-TX compatibles); only the `mm` clock driver. | certain |
| F7 | `chipone,icn6211` supports I²C configuration but computes its registers from the mode; the stock board uses a fixed table (`docs/eink-driver.md`, 432 × 1089, PLL, 0x5c/0x56/0x6b/0x69/0x10/0x11/0xb6/0x51/0x09 values). Equality is not given. | certain (code); mismatch strong evidence |
| F8 | Upstream `regulator/tps65185.c`: writes only VCOM2 bit 0 and VCOM1 (never PROG = EEPROM); probe sets WAKEUP high, PWRUP low, VCOM_CTRL low (= stock idle), enables the TMST interrupt; power on via PWRUP pin or ACTIVE bit, power off via STANDBY bit; **requires a `pwr-good` GPIO** (stock polls the PG register over I²C; whether PG reaches a SoC pin is unknown). A VCOM voltage constraint in DT makes the regulator core write VCOM at boot. | certain (code) |
| F10 | **LK programs the VCOM EEPROM on every boot**: VCOM1 = 0x1c, VCOM2 = 0x01, then VCOM2 = 0x41 (bit 6 = PROG), INT_STATUS1 → 0x01 (programming complete), "set vcom success vcom =-2840 mv". Same value each time; costs one NVM write cycle per boot. **Datasheet: "Max number of EEPROM writes, VCOM
calibration: 100"** (electrical characteristics). With the Android lifetime plus our trial boots (two LK boots per
trial) the count is very likely past 100 already (strong evidence): the stored power-up default is no longer
guaranteed. It is used only when the chip leaves SLEEP (WAKEUP low → registers reset to the NVM default, 8.4.1);
LK writes the registers directly on every boot. Mainline must never set PROG. **Fixed 2026-12-08** (owner: exception for the LK partitions for this fix, then back to the never-write
list): both LKs patched with `tools/lk_vcom_patch.py` (2 bytes at LK 0x4802b534: `b.n` over the PROG write and
the PRGC poll); VCOM1/VCOM2 are still written on every boot, the EEPROM is no longer programmed. Verified in the
LK logs of both slots (`work/device/lk-vcom-{1,2}/`): reg 3 = 0x1c, reg 4 = 0x01, no `reg = 0x4, data 0x41`, no
INT_STATUS1 poll, "set vcom success", kernel started. **Correction:** the stock kernel also programs the EEPROM, once per boot at
the first e-ink update (`eink_pre_process` → `eink_set_vcom_voltage` → `tps65185_module_vcom_set`, ~150 ms;
`docs/eink-driver.md`, test 1). Fix: `tools/kernel_vcom_patch.py` (Image 0x71c4f0 `ldrb w8,[x28,#28]` →
`b 0x71c574`), applied in `initramfs/build.sh`; flashed to `boot_b` 2026-12-08 after a trial from slot A
(`vcom set ok` after 31–36 ms instead of 150 ms, panel normal: the owner). Original `work/boot_b-2026-12-08.img`.

**Stored VCOM read 2026-12-08** (one-time exception, the owner; `initramfs/b6vcomread.c`, mainline, i2c1 without
client nodes; log `work/device/vcom-read-1/`): with PWRUP low and PG = 0, WAKEUP low 300 ms → high. ENABLE,
UPSEQ0, UPSEQ1, DWNSEQ1 returned to their reset values (0x00/0xe4/0x55/0xe0), so the registers were reloaded;
VCOM1/VCOM2 then read **0x1c/0x01 = −2840 mV** (unprogrammed default 0x7d/0x04). The EEPROM holds the correct
value (strong evidence). This shows the last programming was retained, not how much endurance is left; since
no more writes happen, the remaining margin no longer shrinks. VADJ read 0x03 before and after (datasheet reset
0x23; likely bit 5 reads 0, guess). REVID = 0x66. | certain (log); bit meaning per datasheet |
| F11 | **M4-0**: after LK (software reboot from V1, and cold boot) mainline sees GPIO19 PWRUP out low, GPIO45 WAKEUP out high, **GPIO43 VCOM_CTRL out high** (stock idle: low), GPIO25 mode 3; unchanged from 0.7 s to 130 s under mainline. LK leaves VCOM_CTRL high (strong evidence: common to both boot types); with the rails in STANDBY VCOM is **not driven** (datasheet SLVSAQ8G: VCOM amplifier supplied from VCOM_PWR
"From VN (–17 V)", Fig. 21; "VCOM driver [is] dependent on the … inverting buck-boost", 8.3.2; VN shuts down
100 ms after the last power-down strobe, 8.3.1; with VCOM_CTRL high the sequencer disables VCOM at STROBE1,
8.3.7) but **not actively discharged** either (discharge needs VCOM_CTRL low while VN is up; stock's kernel
does that, LK apparently not) (strong evidence). The upstream TPS65185 probe drives VCOM_CTRL low = stock idle. Logs `work/device/m4-0/`. | certain (levels) |
| F9 | Unused-regulator cleanup would switch V3P3 (ENABLE bit 5, on after LK) off unless claimed or `regulator_ignore_unused` (set on our command line). | certain |

## Safety requirements for every M4 step

1. **Rails only with a running, verified scanout.** Stock order: rails on → PG → VCOM_CTRL high → scanout;
   after the last waveform frame one idle frame (all zero) → scanout stop → VCOM_CTRL low → STANDBY.
2. **Kernel-enforced on-time limit.** The rails may not stay on longer than the longest update (GC16: 29 frames
   ≈ 0.35 s at 85 Hz); a timer in the kernel forces STANDBY (cap ~2 s), independent of user space.
3. **Fail-safe on panic, reboot, shutdown, watchdog.** Notifiers that set VCOM_CTRL low and WAKEUP low (GPIO
   only, safe in panic context; WAKEUP low = SLEEP, the chip sequences all rails down). F2 means LK will not
   clean up after a reset; until the GPIO reset defaults are known, the watchdog path stays a software duty.
4. **VCOM registers set and verified before every power-on, never programmed.** Write VCOM1/VCOM2 = this reader's value
   (0x1c/0x01 = −2840 mV here; since 2026-12-27 read from the `vcom` partition by the init, accepted only if equal to
   the boot loader's registers, else no power-on) and read back; refuse to continue on a mismatch. PROG is never set (F10:
   the NVM default is past its specified 100 writes and must not be relied on). No regulator-core VCOM
   constraints (the driver does the write explicitly). Before STANDBY: VCOM_CTRL low first (active discharge
   while VN is up), as stock.
5. **Frames only from the verified generator model** (`tools/eink_frames.py`, byte-exact against four stock
   captures); same control-line template and DT timing (432 × 1089, 85 Hz). Every new frame path is first
   checked with the rails off (scanout dump compared to the generator).
6. **ICN6211 register set equal to the stock table** (patch or verify by read-back) before any rails-on step.
7. **Temperature** from the TPS65185 NTC / battery as stock (min, clamp 1..48 °C); no update outside 0..50 °C.
8. **Bus discipline**: i2c1 gets the ICN6211 first; the TPS65185 node only in the step that may power the panel;
   `b6i2cget` keeps refusing 0x68/0x62 and the display bus. SYV776A (0x62) is not handled: if the TPS65185 does
   not answer at 0x68, stop.
9. Every rails-on step is a separate trial with the owner watching the panel, an escape (power key long press =
   hardware reset) and the expected result stated beforehand.

## Proposed M4 sequence

| Step | Content | Rails |
|---|---|---|
| M4-0 ✓ | Read-only: pin levels of GPIO19/25/43/45 under mainline (pinctrl debugfs) after a reboot from V1 and after a cold boot; tells whether GPIO state survives reset + LK (input to requirement 3) | off, untouched |
| M4-1 | MT6765 display path in mainline: mmsys routes, RDMA0 → DSI0, MIPI-TX PHY, clocks (port from mt6768/mt8183 + stock DT/disassembly); ICN6211 on i2c1 with the stock table; 432 × 1089 @ 85 Hz all-zero frames (= idle frame: no control lines) | off (no TPS65185 node) |
| M4-2 | Frames with the control-line template and zero drive data; verify the scanout buffer against the generator | off |
| M4-3 | TPS65185 probe without enabling anything: REVID, VCOM check, temperature; PG wiring resolved (GPIO or a patch that polls PG over I²C) | off |
| M4-4 | First rails-on update: one small DU area with the kernel timer, notifiers and idle frame; the owner watches | on ≤ 0.2 s |
| M4-5 | Full GC16, then the update interface for einkd (frames from user space or in-kernel generator: decide after M4-4) | on per update |

## M4-1 findings: MT6765 display routing (2026-12-08)

Sources: LK `platform/mt6765/ddp_path.c` tables (lk_a: MOUT table 0x480a18fc, SOUT 0x480a179c, SEL_IN 0x480a17f4,
register init 0x4800a614, mutex name switch 0x4800cd16) and a live snapshot under the stock kernel during an
e-ink frame (`kmod/b6regdump`, read-only, kprobe on `write_rdma`; log `work/device/regdump-1/`). Tables, route
names and live values agree (strong evidence).

| mmsys reg | Name | Inputs / outputs (value) | Live |
|---|---|---|---|
| 0xf3c | OVL0_MOUT_EN | bit0 PATH0_SEL(RDMA0), bit1 OVL0_2L, bit2 WDMA0_SEL, bit3 RSZ0_SEL | 0x4 |
| 0xf40 | OVL0_2L_MOUT_EN | bit0 PATH0_SEL, bit1 WDMA0_SEL, bit2 RSZ0_SEL | 0x4 |
| 0xf44 | RSZ0_MOUT_EN | bit0 PATH0_SEL, bit1 OVL0, bit2 OVL0_2L, bit3 RDMA0_RSZ0_SEL, bit4 WDMA0_SEL | 0x2 |
| 0xf48 | RDMA0_RSZ0_IN_SOUT_SEL | 0 bypass, 1 RSZ0 | 0 |
| 0xf4c | RDMA0_SOUT_SEL | 0 DSI0_SEL, 1 COLOR0, 2 COLOR0_OUT_SEL | 0 |
| 0xf50 | DITHER0_MOUT_EN | bit0 DSI0_SEL, bit1 WDMA0_SEL | 0 |
| 0xf54 | PATH0_SEL_IN (→ RDMA0) | 0 OVL0, 1 OVL0_2L, 2 RSZ0 | 0 |
| 0xf58 | RSZ0_SEL_IN | 0 OVL0, 1 OVL0_2L, 2 RDMA0 | 1 |
| 0xf60 | RDMA0_RSZ0_SEL_IN | 0 bypass, 1 RSZ0 | 0 |
| 0xf64 | COLOR0_OUT_SEL_IN | 0 COLOR0, 1 RDMA0_SOUT | 0 |
| 0xf68 | DSI0_SEL_IN | 0 RDMA0_SOUT, 1 DITHER0 | 0 |
| 0xf6c | WDMA0_SEL_IN | 0 DITHER0, 1 OVL0, 2 OVL0_2L, 3 RSZ0 | 1 |

- The e-ink scanout path is **RDMA0 → DSI0** (LK scenario `primary_rdma0_disp`) with all its route registers 0
  (0xf48, 0xf60, 0xf4c, 0xf68). The OVL0_2L → RSZ0 → OVL0 → WDMA0 chain is Android's memory composition.
- Mutex: MT8183 register layout (EN 0x20 + 0x20·n, SOF 0x2c + 0x20·n, MOD 0x30 + 0x20·n; SOF DSI0 = 1, EOF = SOF << 6).
  Mutex 0 live: EN 1, SOF 0x41 (DSI0/DSI0), MOD 0x90200. MT6765 MOD bits: 0 mdp_rdma0, 1 mdp_ccorr0, 2 mdp_rsz0,
  3 mdp_rsz1, 4 mdp_wdma0, 5 mdp_wrot0, 6 mdp_tdshp, 7 ovl0, 8 ovl0_2l, **9 rdma0**, 10 wdma0, 11 color0,
  12 ccorr0, 13 aal0, 14 gamma0, 15 dither0, **16 dsi0**, 17 rsz0, 18 img_dl_ready, **19 disp_pwm0**.
- mmsys CG_CON0 (0x100) during a frame: 0xcf84005f (1 = gated); SPM PWR_STATUS bit 3 (DIS) set.
- For mainline: MT8183 is the template (same mmsys route scheme, mutex layout, DSI/MIPI-TX candidates); MT6765
  needs its own route table (one entry pair: RDMA0 → DSI0 with value 0) and mutex module table.
  The RDMA0/DSI0/MIPI-TX snapshot is kept for comparison with the MT8183 driver layouts (next).

## M4-1 trial 1 (2026-12-08): probe OK, freeze on a register read

Image 359fe5dc… (commit 68da035), slot A trial boot, rails off (no TPS65185 node). Logs: `work/device/m4-1-1/`.

- Certain: mediatek-drm bound rdma0 and dsi0 and registered card0; mipi-tx, mutex, mmsys and clk-mt6765-mm
  probed; chipone-icn6211 bound at i2c1 0x2c. EPD pins unchanged after probe (GPIO45 PWRUP low).
- The read-only register checks (`/tmp/b6peek` pushed over the serial shell) froze the SoC: no shell reply,
  USB stayed enumerated, no watchdog reset; the owner reset it with a long power-key press. No ramoops record of
  this boot survived (the pstore files on V1 were from builds #10 and #17).
- Cause (guess, the likely one): the first batch read smi_larb0 (0x14003000) while its clocks
  (CG_CON0 bits 19/20) were presumably gated; on MediaTek SoCs a read of a gated multimedia block stalls the bus.
  No modeset or scanout had run.
- Consequence: `b6peek` now reads only listed display blocks and checks DIS power and the block's CG bits first
  (exit 3 = not read); it is built into the image instead of pushed.

## SMI larb0 under the stock kernel (2026-12-08, b6regdump, `work/device/regdump-2/`)

During a stock frame: CG_CON0 cf84005f (SMI common bit 19, larb0 bit 20 on). larb0 per-port
NONSEC_CON (0x380 + 4·port): `3 3 3 3 b 9 9 9`.
- Strong evidence: bit 0 is the per-port MMU enable (MT8183/gen2 SMI layout), so every larb0 port, RDMA0
  included, goes through the M4U under the stock kernel. Port 2 = DISP_RDMA0 follows the stock M4U port
  order (guess).
- Consequence for mainline (no MT6765 IOMMU driver): RDMA0's port must be in physical mode (bit 0 = 0), and
  the SMI common/larb0 clocks must be held on while RDMA0 fetches. Trial 2 showed LK leaves both in place (see below).

## M4-1 trial 2 (2026-12-08): guarded reads, no freeze

Image c533904b… (commit d88f494), slot A trial boot, rails off. Logs: `work/device/m4-1-2/`. Same probe result as trial 1.
State LK leaves (read with `b6peek` after the kernel booted; nothing had run a modeset):
- SPM PWR_STATUS 000fdf4c: DIS on. mmsys CG_CON0 cf85fa7f: RDMA0 (10), DSI0 (17, 28), SMI (19–22) clocks on.
- Routes 0xf48/0xf4c/0xf60/0xf68 all 0 (RDMA0 → DSI0, as decoded). Mutex0 EN 1, SOF 0x41, MOD 0x90380
  (OVL0, OVL0_2L, RDMA0, DSI0, PWM0).
- RDMA0 size 0x1b0 × 0x441 (432 × 1089), GLOBAL_CON 0x101, MEM_START 0xf00 = 0 (guess: fed from OVL0, not memory).
- DSI0 started (0x00 = 1), MODE 2, PSCTRL 2c030510, VSA/VBP/VFP 6/10/10, SIZE 044101b0, SHADOW 6: same as stock.
- MIPI-TX PLL_CON0 54000000 (546 Mbps), same as stock.
- smi_larb0 NONSEC_CON ports 0–3 = 0 (physical), 4–7 = 1 (MMU). Strong evidence: LK leaves the display ports,
  RDMA0 included (port order guess), in physical mode; the stock kernel switches them to the M4U later. Mainline can
  use CMA buffers as long as larb0 is not reset and the SMI clocks stay on (now only through `clk_ignore_unused`).
- ICN6211 unpowered (icn6211-vcc off, GPIO72/GPIO26 output low): its registers can only be compared after the
  bridge driver enables it at a modeset.
- The larb0 read that was blamed for trial 1 works with the same clock state, so trial 1's hang has no known cause
  (guess: the serial `--push` left the shell stuck rather than freezing the SoC; USB stayed up, no watchdog reset).

## M4-1 trial 3 (2026-12-08): first mainline modeset, zero frame, rails off

Image 941d1ee5… (commit 150a907). Logs: `work/device/m4-1-3/`. CMA 32 MiB at 0xfe000000 (below 4 GB).
- `b6kms` first refused (connector "unknown", 0 modes): it called GETCONNECTOR with count_modes 16, and the kernel
  only probes when count_modes is 0. Worked around in this boot with `echo detect > .../card0-DPI-1/status`;
  b6kms fixed (two-call pattern) for the next image.
- Modeset 432x1089 (45.5 MHz mode clock), dumb buffer all zero, 20 s scanout, then off; b6kms rc 0. GPIO26/72 high
  during, low after. EPD pins 19/25/43/45 unchanged from boot (TPS65185 stayed in STANDBY).
- **ICN6211: all 24 stock-table registers read back from the chip equal (certain; requirement 6 met for this table).**
- During scanout: RDMA0 MEM_START 0xfe200000 (CMA), pitch 1296, GLOBAL_CON 0x103, MEM_CON 0x10 (RGB888, no swap;
  stock 0x110), size 432 x 1089. Mutex0 EN 1, MOD 0x90380 (LK's bits kept; mainline ORs in its own).
  DSI MODE 2, TXRX 0x0c (EoT on), HSA/HBP/HFP 8/38/30 bytes (stock 16/40/20, same 76-byte total), PSCTRL 00030510
  (stock 2c030510: bits 26, 27, 29 unknown, set by the stock driver), SHADOW 3 (stock 6). MIPI-TX PLL as stock.
  larb0 ports 0–3 still physical. No DRM errors or timeouts; one warning "HFP + HBP less than d-phy".
- Open for non-zero frames: RDMA byte swap (MEM_CON 0x100) and the stock PSCTRL bits 26/27/29 decide the byte
  order the ICN6211 sees; must be settled against the frame generator before any rails-on step.

## Byte order memory → DSI (2026-12-08)

Goal: a mainline frame buffer with the same bytes as a stock frame buffer reaches the ICN6211 in the same order.
Method: register equality with stock along the path, not the meaning of every bit (the panel side cannot be
observed with the rails off; the ICN6211 table is already equal).
- RDMA0: stock MEM_CON 0x110 = RGB888 | swap (bit 8). Mainline mtk_disp_rdma maps DRM_FORMAT_BGR888 to exactly
  RGB888 | MEM_MODE_INPUT_SWAP (certain, code). `b6kms` and the future e-ink client use BGR888. The stock buffer is
  read as one contiguous stream (stock RDMA 1448 wide, pitch 4344 = 1448 × 3); mainline 432 wide, pitch 1296 gives
  the same byte stream. So the frame model in `docs/eink-driver.md` (byte 1 source data, byte 2 control lines,
  byte 0 unused) applies to mainline buffers unchanged.
- DSI PSCTRL: stock 2c030510, mainline (trial 3) 00030510. The stock kernel's `DSI_PS_Control` writes only
  PS_WC (& 0x7fff) and PS_SEL (mask 0x70000) by read-modify-write (certain, disassembly `work/re/f_dsi_ps_control.txt`);
  bits 26, 27, 29 come from LK (`platform/mt6765/ddp_dsi.c`) or the reset value. Their meaning is not public
  (searched); bits 24/25 (the usual MediaTek RGB/byte swap position, guess) are 0 in both. Patch 0012 adds a
  `mediatek,mt6765-dsi` entry (MT8183 data) that changes only PS_WC/PS_SEL like the vendor driver, so the
  register keeps LK's bits.
- **Trial 4 (image 70f4630b…, commit 152ea91, `work/device/m4-1-4/`): during a 20 s zero-frame scanout PSCTRL =
  2c030510 and RDMA0 MEM_CON = 0x110, both equal to stock (certain); PSCTRL survives mainline's DSI power-up.
  ICN6211 read-back 24/24; b6kms rc 0 without the sysfs workaround; EPD pins 19/25/43/45 unchanged; no DRM errors.
  The path memory → RDMA0 → DSI → ICN6211 is register-equal to stock for everything that orders data.**
- Other differences that do not reorder data: DSI HSA/HBP/HFP split (same total), SHADOW 3 vs 6 (shadow
  register commit), mutex MOD keeps LK's extra bits.

## Rails-on review (2026-12-08, before M4-2 … M4-4)

Read-only review after M4-1. Sources: mainline 7.3.8 `drivers/regulator/tps65185.c` and its binding, stock overlay
`tps65185@68` (`analysis/dtbo_a.dts`), stock power trace (`docs/eink-driver.md`), trials M4-1 1–4, mainline `.config`.

### Findings

| # | Finding | Confidence |
|---|---|---|
| F12 | Upstream `tps65185` probe: PWRUP (`enable-gpios`, optional) out low, WAKEUP out high, VCOM_CTRL out low (= stock idle; LK leaves it high, F11), writes INT_EN2 bit 0 (temperature IRQ); no other register write. VCOM only through regulator constraints; never PROG. | certain (code) |
| F13 | It **requires a `pwr-good` GPIO** with an IRQ. Stock has none: it polls PG (0x0f) over I²C until `(PG & 0x5a) == 0x5a` (2 ms steps, up to 100). The stock overlay names GPIO25 "tps65185int" (output states only); what GPIO25 is wired to is unknown. Without a patch the driver does not probe. | certain (code, DT); wiring unknown |
| F14 | Upstream power on: PWRUP pin or ENABLE ACTIVE bit, then waits ≤ 200 ms for PG; **on timeout it returns an error and leaves the rails requested on** (PWRUP high / ACTIVE set, no STANDBY). Power off sets the STANDBY bit by read-modify-write (ENABLE reads 0x3f when on → writes 0x7f, VCOM_EN set); stock writes **0x6f** after VCOM_CTRL low. | certain (code); 0x7f vs 0x6f effect unknown |
| F15 | Upstream never writes VADJ or the strobe registers. Stock writes VADJ 0x03, UPSEQ0 0xe1, UPSEQ1 0x00, DWNSEQ0 0x1e, DWNSEQ1 0x00 **before every power on**. The chip reset values differ (UPSEQ0 0xe4, UPSEQ1 0x55, DWNSEQ1 0xe0, read 2026-12-08) and return after every SLEEP (WAKEUP low). Rail order and timing are panel-specific: stock values must be written. | certain |
| F16 | Nothing upstream couples DRM scanout and the EPD PMIC: rails on → PG → VCOM → frames → idle frame → VCOM low → STANDBY needs a B6 component. | certain |
| F17 | **Hang hazard.** RDMA0 → DSI is free-running video mode: if the CPU stops, the hardware keeps scanning the last buffer (strong evidence: decoupled scanout, no CPU per frame). A hang during an update with the rails on therefore repeats the last *drive* frame until the rails drop. | strong evidence |
| F18 | **The watchdog did not end the trial-1 hang** (several minutes, USB still enumerated, no reset). `mtk_wdt` with `WATCHDOG_HANDLE_BOOT_ENABLED` pings only a watchdog LK left running, from a kernel worker; soft/hard lockup detectors are off. Either LK does not leave it armed, or the kernel was alive and only the shell was stuck. A hang with rails on is currently ended only by the owner (long press). | certain (config, observation); cause unknown |
| F19 | What a SoC reset does to GPIO45/43 (WAKEUP/VCOM_CTRL) before LK reconfigures them is unknown; LK powers the panel down ~3.9 s after it starts (F2). | unknown |
| F20 | Stock precedent for "rails on, no drive": every stock update sends frames with the control-line template and drive 0 for unchanged pixels (DU partial: 116 driven pixels, all others 0) and ends with one all-zero idle frame while the rails are still on. A whole frame of drive 0 with the rails on is therefore normal stock operation. | certain (traces) |

### Hazards and mitigations

| Hazard | Cause | Mitigation (requirement) | Residual |
|---|---|---|---|
| Rails on without frames / DC bias | PG timeout leaves rails up (F14); consumer crash | own power code: any error → VCOM_CTRL low + STANDBY at once (R11) | none known |
| Wrong rail order or timing | strobe registers at reset values (F15) | write VADJ/UPSEQ/DWNSEQ = stock before every power on, read back, abort on mismatch (R11) | none |
| Wrong VCOM | VCOM regs reset to EEPROM (correct, F10) or never set | verify VCOM1/2 = 0x1c/0x01 before every power on; never PROG (R4) | none |
| Last drive frame repeated | kernel hang mid-update (F17) with no working watchdog (F18) | kernel on-time cap (R2) works only while the kernel runs; lockup detectors + panic → notifier WAKEUP low (R3); watchdog verified (R10) | a total hang (no timer, no panic) until the hardware watchdog or a long press. Seconds to minutes: DC imbalance → ghosting / image retention, usually cleared by refreshes (mechanism strong evidence, tolerance of this panel unknown). Hours (unattended hang, until the battery is empty): permanent damage possible (burn-in, stuck pixels, electrode corrosion) — the real worst case, hence R10 is mandatory |
| User space stalls mid-update | einkd killed / blocked | kernel cap ≤ 2 s forces VCOM low + STANDBY regardless of user space (R2, R12) | ≤ 2 s of one repeated frame |
| Scanout of a wrong frame | byte order, template | M4-1 trial 4 (path register-equal to stock), M4-2 template frames checked rails off (R5) | none known |
| Overheating / temperature | updates outside 0–50 °C | TPS65185 hwmon temperature before each update (R7) | none |

**Stock comparison (correction 2026-12-08):** the hang exposure is a property of the hardware (free-running
scanout), but the stock kernel bounds it: `mtk_wdt` plus MediaTek hang detection (`CONFIG_MTK_HANG_DETECT`,
`hang_detect_thread`) and AEE are built in (certain); that they are armed and the timeout (~30 s) are guesses.
After the reset LK drops the rails ~3.9 s after start (F2). Mainline today has no such bound (F18). The owner
accepted the residual risk (2026-12-08) on the condition that R10 brings mainline at least to the stock bound.
Power code: design A (own B6 TPS65185 driver), decided by the owner 2026-12-08.

### Additional requirements

10. **Watchdog proven before any rails-on step**: in a rails-off trial, read the watchdog state and timeout, then
    let it expire (stop pinging `/dev/watchdog`) and see the reset. Enable `SOFTLOCKUP_DETECTOR`,
    `HARDLOCKUP_DETECTOR` (buddy), `BOOTPARAM_SOFTLOCKUP_PANIC`, `BOOTPARAM_HARDLOCKUP_PANIC`,
    `DETECT_HUNG_TASK` + panic so that a lockup becomes a panic (notifiers run) instead of a silent hang.
11. **Power code mirrors the stock sequence byte for byte**: VADJ 0x03, UPSEQ0 0xe1, UPSEQ1 0x00, DWNSEQ0 0x1e,
    DWNSEQ1 0x00, read back; VCOM check (R4); ENABLE = 0xaf; PG over I²C until `(PG & 0x5a) == 0x5a` (2 ms
    steps, ≤ 200 ms); VCOM_CTRL high; frames. Off: idle frame, VCOM_CTRL low, ENABLE = 0x6f. Any I²C error or
    PG timeout: VCOM_CTRL low and ENABLE = 0x6f immediately, then report.
12. **Drive frames only inside a kernel-armed power window**: the window opens with the power on (R11) and
    closes on the cap timer, an error, or the end of the update; when it closes the rails go off first, the
    scanout is reset to the idle frame second (rails off never waits for the display).

### Design choice for the power code (decision for the owner)

- **A (recommended): own small B6 driver for the TPS65185** (i2c 0x68, GPIO19/43/45): exactly the stock
  sequence (R11), PG by I²C poll, cap timer, panic/reboot/shutdown notifiers, hwmon temperature, one ioctl
  `power(on, frames)` for the e-ink client. ~300 lines; everything in one place that this review can check.
- B: patch the upstream regulator driver (optional PG GPIO → I²C poll, STANDBY = 0x6f, error path, sequence
  registers from DT) plus a separate consumer for cap timer and notifiers. Upstream-friendlier, but the safety
  logic is split over two drivers and the regulator core (enable counts, deferred disables) sits in between.

### Revised step plan (rails-on part)

| Step | Content | Rails |
|---|---|---|
| M4-2 | Frames with the control-line template and drive 0 (`tools/eink_frames.py`), scanned out and read back from the buffer, compared byte-exact to the generator | off |
| M4-3 | PMIC driver probe without power on: REVID 0x66, VCOM read, sequence registers read, temperature; watchdog expiry test and lockup-to-panic config (R10); notifier test: panic → WAKEUP/VCOM_CTRL low seen after reboot in ramoops | off |
| M4-3c | **First rails on = "empty update"**: power on (R11) → 10 template frames with drive 0 → idle frame → off. Stock-equivalent (F20); expected: **no visible change**; log PG timing vs stock (~26 ms) | on ≈ 0.15 s |
| M4-4 | One small DU area (e.g. 64 × 64 black square), frames from the generator; the owner watches | on ≈ 0.2 s |
| M4-5 | Full GC16, then the update interface for einkd | on per update |

## M4-2 (2026-12-08): control-line template frame, drive 0, rails off

Image 549a530d… (commit c0d4edc), slot A trial boot. Logs: `work/device/m4-2-1/` (first attempt: frame file not
visible in the shell chroot, nothing scanned out; fixed by the `/run/b6frames` bind) and `work/device/m4-2-2/`.
- `b6kms 20 /run/b6frames/template.raw`: frame from `tools/eink_frames.py template` (FNV-1a 64 f5b67b8ecae8c79f, equal
  to the host value), accepted by the no-drive check, buffer equal to the frame before the modeset and unchanged
  after 20 s of scanout; rc 0. ICN6211 24/24; PSCTRL 2c030510, MEM_CON 0x110, MEM_START 0xfe200000, pitch 1296,
  DSI MODE 2. EPD pins 19/25/43/45 unchanged; no DRM errors. Panel unchanged (no rails).
- With the byte-order result (trial 4) this means: a generator frame placed in a mainline buffer reaches the
  ICN6211 through registers equal to stock. What the ICN6211 outputs cannot be observed with the rails off.
- Watchdog (m4-2-1): `mtk-wdt` reports timeout 31 s; `WATCHDOG_SYSFS` is off, so armed/pinged state is unknown
  (M4-3, R10).

## M4-3 driver and test plan (2026-12-08)

**Driver** `mainline/drivers/b6-epd-pmic.c` (design A; Kconfig/Makefile from patch 0013, copied in by
`mainline/build.sh`), DT `pmic@68` with `bigme,b6-tps65185`, WAKEUP GPIO45, VCOM_CTRL GPIO43, PWRUP GPIO19.
Static self-test `tools/tests/test_b6_epd_pmic.py` checks the properties below in the source; both variants
(with and without `CONFIG_B6_EPD_PMIC_POWER`) compile with `-Werror`. Image 72bcce09… (read-only variant).
- Always built (`CONFIG_B6_EPD_PMIC`): probe sets WAKEUP high (as LK), VCOM_CTRL low and PWRUP low (stock idle),
  requires REVID 0x66 (else nothing is done, also covers a SYV776A board), switches the rails off if it finds them
  on, logs all 17 registers; read-only sysfs `registers`, `temperature` (one ADC conversion, TMST1 bit 7, as stock
  every 10 s), `power_state`; panic and reboot notifiers (priority INT_MAX) and `.shutdown`: GPIO only,
  VCOM_CTRL/PWRUP/WAKEUP low (WAKEUP low = SLEEP, all rails sequence down).
- Only with `CONFIG_B6_EPD_PMIC_POWER` (**off in M4-3**; `test_icn6211_table.py` fails if b6.config does not say
  so): `/dev/b6-epd-pmic`, one opener, close = off; ioctl ON(window ≤ 2000 ms) = temperature 0..50 °C → stock
  VADJ/UPSEQ/DWNSEQ/VCOM written and read back (VCOM2 never with PROG; `wr()` refuses it) → window hrtimer
  armed (hard IRQ, GPIO-only drop) → ENABLE 0xaf → PG over I²C (mask 0x5a, 100 × 2 ms) → 2.5 ms → VCOM_CTRL high;
  any failure → off. OFF = VCOM_CTRL low, ENABLE 0x6f, WAKEUP low on an I²C error.
- Not in this driver (R12, the e-ink client's part): switching the scanout to the idle frame after the rails drop.
- Kernel config for R10: `WATCHDOG_SYSFS`, soft/hard lockup detectors with panic, hung-task panic,
  `PANIC_ON_OOPS`; `panic=10` reboots after a panic.

**Trial M4-3a (rails off; the owner watching; no button presses expected)**
1. Boot from slot A (trial). Expected in dmesg: REVID 0x66, the 17 registers (ENABLE STANDBY, PG 0, VCOM1/2
   0x1c/0x01 as LK wrote them), "rails off; no power interface"; `/dev/b6-epd-pmic` absent.
2. `power_state`: off, wakeup 1, vcom_ctrl 0, pwrup 0; pinctrl: GPIO43 now low (LK left it high).
3. `temperature` three times; plausible room temperature.
4. Watchdog sysfs: `state`, `timeout`, `timeleft`, `bootstatus`, `status`; expected: active, 31 s, kernel pinging.
5. Panic test: `echo c > /proc/sysrq-trigger` → panic notifier → `panic=10` reboot → LK → V1 (trial try used).
   On V1: pstore console shows "b6-epd-pmic: panic: VCOM_CTRL 0 PWRUP 0 WAKEUP 0". Expected screen: as on any
   reboot (LK cycles the panel on every boot, F2), nothing else.

**Trial M4-3b (watchdog expiry; separate approval; the owner present)** — image 29b9404f…: test init starts the
watchdog (`b6wdping`, opens `/dev/watchdog`, WDIOC_KEEPALIVE every 10 s; `tools/tests/test_init_test.py`).
0. From V1, pre-arm LK's own recovery: `para` (`/dev/mmcblk0p2`) + 0x1000 = `01 00 00 00` (read before: 0). After
   a watchdog reset LK sets the dm-verity state, its warning path calls `check_ota_result`, finds the flag,
   clears the state and resets the flag to 0 (`docs/boot-flow.md`, confirmed 2026-12-06) → no power-off, no key.
1. Write `boot_a`, trial boot slot A. Expected: "watchdog: started by pid …, timeout 31 s"; sysfs `state` active,
   `timeleft` going back up every 10 s.
2. `kill -STOP` the `b6wdping` process (file stays open, no pings). Expected: hardware reset 21–31 s later
   (31 s minus the time since the last ping); the USB serial port disappears without a kernel message.
3. LK: boot reason watchdog → state set → cleared by the `para` flag → slot A has no tries left → V1 from slot B.
   Check on V1: `para`+0x1000 back to 0 (LK consumed it), boot reason, LK log in expdb.
4. Fallback if the reader powers off ~10 s into LK (flag not honoured): the owner holds the right-most soft key at
   power-on; then the `para` write again from V1 (approval).
5. Pass = R10 met for "kernel or user space stops pinging"; the lockup detectors cover "kernel alive but stuck".
   Consequence for later trials: every hang now ends in a watchdog reset, which re-arms the dm-verity state;
   pre-arm `para` before risky trials.

## M4-3a result (2026-12-08, image 72bcce09…, commit bae3aa8, `work/device/m4-3a/`)

- Probe: REVID 0x66; registers after LK: ENABLE 0x20 (V3P3 only, rails off), VADJ 0x03, VCOM1/2 0x1c/0x01,
  UPSEQ0/1 e1/00, DWNSEQ0/1 1e/00 (LK wrote the stock set), PG 0x00, TMST1 0x20, REVID 0x66. "rails off; no power
  interface"; `/dev/b6-epd-pmic` absent (certain).
- Pins after probe: WAKEUP high, VCOM_CTRL **low** (LK left it high), PWRUP low. Temperature 27, 27, 27 °C.
- **Panic test passed**: `sysrq c` → "b6-epd-pmic: panic: VCOM_CTRL 0 PWRUP 0 WAKEUP 0" in the console and dmesg
  pstore records (pins read back), reboot after 10 s, LK, V1 from slot B; no boot loop (certain).
- **Watchdog not running under mainline** (strong evidence): sysfs state "inactive", timeout 31 s; `timeleft` counted
  31 → 0 and stayed 0 for 16 s without a reset (`wdt-timeleft.txt`). `WATCHDOG_HANDLE_BOOT_ENABLED` only pings a
  watchdog that is already running; LK evidently hands over with it stopped (guess for the mechanism). Explains
  F18 (trial-1 hang without reset). R10 fix: start the watchdog in user space early (test init opens
  `/dev/watchdog` and pings every 10 s from a separate process); M4-3b then stops that pinger and expects the
  hardware reset after ~31 s.

## M4-3b result (2026-12-08, image 29b9404f…, commit dfd39bc, `work/device/m4-3b/`) — R10 met

- `para`+0x1000 set to `01 00 00 00` from V1 (before: 0).
- Mainline: "watchdog: started by pid 134, timeout 31 s"; sysfs state active; `timeleft` 29 → 21, back to 30/28
  after each ping (10 s).
- `kill -STOP` the pinger at uptime 44.95 s (timeleft 26) → USB serial gone **28.2 s** later (hardware reset; no
  kernel message). LK log (`logstore/13_type1.txt`): "[WDT] WDT get boot reason is 4 from pre-loader",
  "check_ota_result = 1", "ota-pass" → dm-verity state cleared by LK itself; V1 from slot B on the first boot,
  no key press; `para`+0x1000 back to 0 (certain).
- **R10 met**: a mainline hang (user space or kernel stops pinging) ends in a hardware reset within ≤ 31 s; LK then
  drops the rails ~4 s after its start (F2). Same bound as stock. Lockups with a live kernel become panics
  (detectors), whose notifier drops the rails at once (M4-3a).
- Side notes: LK's first boot-logo refresh always uses `temp=48, mode=0x1` (INIT, 51 frames) — in all 24 stored LK
  boots, not new. LK logs an AVB key mismatch for `boot_a` (our test key; orange state, boot continues).
- For every later trial that may hang: pre-arm `para`+0x1000 = 1 first, then no key press is needed.

## Watchdog design review (2026-12-08, after M4-3b)

M4-3b proved the hardware path (TOPRGU reset after a stopped pinger) with a minimal setup. Review against the
upstream watchdog model (`drivers/watchdog/watchdog_dev.c`, `mtk_wdt.c`, 7.3.8 source) — certain unless marked:

| Point | M4-3b setup | Problem | Fix (image after 379696d) |
|---|---|---|---|
| Start | user space opens `/dev/watchdog` at ~0.75 s | kernel boot until then not covered (hang in a late probe or before init: no reset). `WATCHDOG_HANDLE_BOOT_ENABLED` and `open_timeout` act only on a watchdog that is already running, and LK stops it | patch 0014: DT `mediatek,start-at-boot` → `mtk_wdt` starts it in probe (~0.46 s) and sets `WDOG_HW_RUNNING`; the core feeds it until user space opens. `open_timeout` stays 0 (no reset if user space never opens; avoids a new reset → seccfg path) |
| Stop | `nowayout` off | a magic close `V` or `WDIOS_DISABLECARD` (e.g. busybox `watchdog` on SIGTERM) stops it silently | `CONFIG_WATCHDOG_NOWAYOUT=y`: cannot be stopped once started |
| Pinger exits | — | (correction: the init comment said the kernel takes over after a close without `V`; wrong: `watchdog_release` leaves `WDOG_ACTIVE` set, pings once, no worker → reset after the timeout) | comment fixed; with nowayout the same for every close |
| Software rail drop before the reset (R3) | none: the reset comes with no kernel code running; GPIO reset defaults unknown (F19), LK drops the rails only ~4 s after its start | — | stock TOPRGU interrupt (SPI 139) in DT → `mtk_wdt` dual mode (pretimeout IRQ at 16 s, reset at ~32 s) + panic governor → panic → panic notifier drops VCOM_CTRL/PWRUP/WAKEUP, pstore log. Stock DT gives SPI 139 with flags 0 (its working peripherals: 0x8), so the stock kernel probably does not use it and ATF may own it as FIQ (guess); then no IRQ arrives and the hardware reset at ~32 s remains |
| What the pings prove | a forked child of init | proves kernel scheduling + one process, not the health of the e-ink client | correct for panel safety: user-space stalls are bounded by the PMIC driver's own window (R2, hard-IRQ hrtimer); the watchdog's job is the kernel. For the product system: PID 1 / the service manager holds the watchdog (decision later) |

Result: from `mtk_wdt` probe on, any kernel hang ends in a reset ≤ 32 s; with a working pretimeout IRQ, a hang
with live interrupts ends in a panic with rails dropped at ~16 s. Not covered: the first ~0.46 s of kernel boot
(rails off: LK dropped them, the PMIC driver probes later and keeps them off).

Measured 2026-12-12 (#140, docs/debian.md "Watchdog handover"): the hardware resets at the first stage, i.e. after
`timeout - pretimeout` (15 s with 30/15; frozen PID 1 → reset with `timeleft` ~18), not at the full timeout: the
pretimeout IRQ never arrives and ATF resets. On Debian systemd holds the watchdog with pretimeout 0 (set by ioctl
before it opens the device) and a 16 s timeout: one stage, reset 16 s after the last ping (measured), pings every
8 s. Rail safety is unchanged: the panic path never ran anyway, the reset still comes within ~16 s, and the
PMIC driver's window cap limits rail on-time independently.

## M4-3c / M4-3d plan (2026-12-08): empty update and watchdog v2, one trial

Image: `CONFIG_B6_EPD_PMIC_POWER=y` (`test_icn6211_table.py` allows it only with nowayout, pretimeout panic,
lockup/hung-task/oops panic and DT start-at-boot), watchdog changes above, client `initramfs/b6empty.c`
(`tools/tests/test_b6empty.py`): idle modeset → dry run with rails off (idle → 10 × template → 2 × idle page
flips, each ≤ 25 ms, mean 10–14 ms, else stop) → PMIC STATUS off → ON(window 500 ms) → the same flips → OFF
directly after → STATUS off, not tripped → buffers unchanged → idle 1 s → CRTC off.

0. From V1: `para`+0x1000 = `01 00 00 00` (LK consumes it on a watchdog reset).
1. Write `boot_a`, trial boot slot A.
2. Watchdog checks (rails off): "mtk-wdt …: started at boot"; `wdt_bark` in `/proc/interrupts` with a count of 0
   (no storm; a wrong polarity would panic at once → the trial ends on V1, nothing powered); sysfs `nowayout` 1,
   `pretimeout` 15, `pretimeout_governor` panic; pinger active.
3. **M4-3c, the owner watching the panel**: `b6empty /run/b6frames/template.raw 10`. Expected: dry run 12/12 flips,
   mean ~11.8 ms; ON ~30 ms (PG after ~13 polls, stock ~26 ms); 12/12 flips; on-time ~0.2 s; status off;
   dmesg "rails on: PG after N polls, T C, window 500 ms"; **no visible change on the panel**. Afterwards
   registers (ENABLE 0x6f → STANDBY) and pins (VCOM_CTRL 0).
   Stop criteria: any visible change, flicker or a message other than expected → no further rails-on step.
4. **M4-3d**: `kill -STOP` the pinger. Expected (a) ~16 s: "watchdog0: pretimeout event" → panic → "b6-epd-pmic:
   panic: …" → reboot after 10 s; or (b) no IRQ → hardware reset at ~32 s. Both meet R10; (a) also covers R3 in
   software. Back on V1: pstore, LK log (boot reason), `para` flag.

## M4-3c / M4-3d result (2026-12-08, image 0682f02b…, commit 5456247, `work/device/m4-3c/`)

**M4-3c, first rails on (empty update)** — **passed**: electrically as planned (certain); the owner watched the
panel: no visible change (certain for what the eye resolves; a sub-visible effect cannot be excluded).
- Before: ENABLE 0x20, PG 0, INT1/INT2 0x00/0x01, VCOM1/2 0x1c/0x01, 28 °C.
- `b6empty /run/b6frames/template.raw 10`: dry run 12/12 flips, mean 11.68 ms, max 12.13 ms (85.6 Hz);
  ON 35.5 ms (register writes + read-back + **PG after 9 polls**; stock PG ~26 ms after ENABLE); 12/12 flips with
  the rails on, mean 11.19 ms; **rails on for 170 ms**; OFF → STATUS 0x900 (off, window not tripped).
- After: ENABLE 0x20, PG 0, INT1 0x00 (no thermal / UVLO fault), INT2 0x01 (bit 0; EOC = end of temperature
  conversion per the datasheet layout, guess for the label; no undervoltage bits), VCOM_CTRL 0, PWRUP 0.
  Same values as before the update.
- Kernel log: "rails on: PG after 9 polls, 28 C, window 500 ms"; no window trip.

**M4-3d, watchdog v2**
- Boot: `nowayout` 1, `pretimeout` 15, governor panic, `wdt_bark` (SPI 139 via sysirq) registered, 0 interrupts
  (no storm). **"started at boot" missing**: patch 0014 is in the object, so at probe either WDT_MODE_EN was
  already set (LK left it running this time; in M4-3a it was not) or the property was not seen. Next image logs
  WDT_MODE at probe.
- `kill -STOP` pinger at uptime 48.0 s (timeleft 23, last ping ~8 s earlier) → USB gone **9.7 s** later, i.e.
  ~17.7 s after the last ping = the dual-mode first stage (16 s), not the final reset (32 s). No kernel message
  after 36 s (console pstore): **the pretimeout IRQ never reached Linux**, no panic, no notifier.
  Interpretation (mechanism a guess, matches the stock DT flags 0): SPI 139 is a secure FIQ owned by ATF; its
  handler resets the system at the first stage (as on stock, AEE path). LK: `para` flag consumed (only done on
  the warning path after a watchdog reset → strong evidence for boot reason 4); LK log of that boot not stored
  (empty logstore entry). V1 came up without a key press.
- Consequence: hang bound **~16–18 s** (better than 31 s), but no software rail drop on a watchdog hang (R3 relies
  on LK, ~4 s into the next boot, F19 still open). Kept: the interrupt shortens the bound; the panic governor
  stays harmless. Open: dump ATF's view (stock `exp_type`/`wdt_status` 0x6 in the RAM console after a
  watchdog reset).

## M4-4 review and plan (2026-12-08): first drive data, DU square

**What is new**: drive values 1 (toward black) and 2 (toward white) reach the source driver with the rails on.
Everything else is the verified M4-3c path (`b6empty`: same modeset, flip timing gate, PMIC sequence, window,
OFF directly after the last flip).

| Hazard | Mitigation |
|---|---|
| Wrong frame content (drive outside the area, drive 3, wrong byte lanes) | frames only from the generator (`eink_frames.py square`, same `frame()` as the byte-exact stock check; `test_eink_frames.py` checks it against the general path). `b6du` re-checks every byte on the device: byte 0 = 0, byte 2 = the template, drive exactly 1 / 2 in exactly the 128 × 128 square, 0 elsewhere; buffers compared before and after |
| Wrong number of frames (temperature range) | sequences from the stock DU table (`du-seq`), range by the stock rule (breakpoint i < t ≤ i+1, clamp 1..48) from the TPS65185 NTC; ≤ 20 frames (DU ≥ 18 °C), 0..50 °C; at 28 °C range 9 = 13 drive frames + 1 empty (stock DU capture at 26–27 °C: range 8, 15 + 1, certain) |
| DC imbalance | update 2 (black → white) drives the same pixels for the same number of frames with the opposite value, as stock DU does for a black-and-back sequence; `b6du` refuses a table whose black and white rows differ in driven frames. Stock also takes the battery temperature (min of both): done on mainline since #191 (2026-12-20) |
| Drive with the rails off | dry run uses the template frame instead of the square frames (stock never sends drive without rails) |
| Hang mid-update | PMIC window 500 ms (hard IRQ, GPIO drop); watchdog reset ≤ ~17 s; `para` pre-armed |
| Old image under the square unknown | the area shows whatever LK's boot screen left (assumed white; a black or grey area gives a different but harmless result: DU W→B drives an already black pixel further toward black for 13 frames, as stock does when its last image is stale) |

Deviation from R5 ("new frame paths first checked with the rails off by scanout dump"): the scanout path is
data-agnostic and was shown byte-exact (M4-1 trial 4, M4-2); the drive frames are checked as buffers, not as a
rails-off scanout, because sending drive data without rails is not stock behaviour.

**Square position**: layer x 200..327, rows 848..975 → portrait screen x 96..223, y 200..327 from the top-left
(rotation as einkd, `layer_to_screen`; strong evidence: reconstructed stock screens read correctly). 128 px ≈
11 mm.

**Trial M4-4 (the owner watching; image after commit; `para` pre-armed)**
0. From V1: `para`+0x1000 = 1, write `boot_a`, trial boot slot A.
1. Boot checks: "WDT_MODE 0x… at probe" (open question from M4-3d), PMIC probe, temperature.
2. `b6du black`. Expected: a black square ~11 mm near the top-left; ON ~35 ms, 14 + 2 flips, rails ~0.23 s,
   status off. The owner reports what they see.
3. ~10 s later `b6du white`. Expected: the square disappears (a faint DU ghost is normal).
4. Pass = both updates as expected, no other visible change, PMIC fault bits clear (registers before / after).
   **Stop** (no further drive step) on: drive anywhere else, stripes or lines, a square in the wrong colour, flicker
   of the whole panel, a window trip or any PMIC fault bit.
5. `reboot -f` → LK (cycles the panel, F2) → V1 from slot B; no watchdog test in this trial.

## M4-4 result (2026-12-08, image 731a6fe6…, commit 7fa7257, `work/device/m4-4/`) — passed

First drive data on mainline.
- Boot: **"WDT_MODE 0x0000007d at probe"**: LK hands over with the watchdog **running** (EN set, IRQ/dual bits as
  LK set them), so `mtk_wdt` takes the upstream HW_RUNNING path and the core feeds it; patch 0014's start path
  is not needed on this LK (it stays as a fallback). The M4-3a observation (timeleft 0 without reset, no pings)
  remains unexplained (guess: LK's mode then differed).
- `b6du black` at 28 °C → range 9, DU `11111111111110`: dry run 16/16 flips (mean 11.79 ms); ON 35.4 ms (PG after
  9 polls); 16/16 flips; **rails on 219 ms**; status off; registers unchanged, no fault bits.
  **The owner: black square in the upper left, ~8 mm from the left and ~17 mm from the top, as predicted; nothing
  else changed (LK's Bigme logo and "Loading...." stayed).** → orientation, area, drive polarity and lane order
  of the generator are correct on the panel (certain).
- `b6du white` at **27 °C → range 8**, DU `2222222222222220` (15 driven frames): 18/18 flips; rails on 243 ms;
  status off; no fault bits. **The owner: square white again, slightly whiter than the rest of the screen; logo
  and text unchanged.** The whiter square fits a full DU white drive on the square while the rest keeps LK's
  boot-screen white, plus 2 more white than black frames (temperature range changed between the updates;
  stock picks the range per update too). Net DC on the square: +2 frames toward white (~24 ms), harmless
  (strong evidence). Fixed after the trial: `b6du black` stores its range in `/run/b6du.pair` once its rails were on; the next `b6du white` uses it ("paired with the last black update") and removes the file (`test_b6du.py`).
- Return with `reboot -f`: LK log shows boot reason 4 (the mtk restart handler resets through TOPRGU) and
  `check_ota_result = 0` / `ota-fail`; the `para` flag had already been consumed at the trial-boot entry (its LK
  log is not in the store). V1 came up; `seccfg` dm-verity state read afterwards: **0** (not armed). Keep
  pre-arming `para` before every trial (mechanism of the two consumptions not fully understood).

## M4-5 review and plan (2026-12-08): full-screen INIT and GC16

**What is new**: every pixel driven; more frames (INIT 51, GC16 29); grey levels; frames streamed through a
ring of buffers (51 frames = 72 MB > the 32 MiB CMA). Unchanged: PMIC path, window, OFF directly after.

| Hazard | Mitigation |
|---|---|
| Wrong frame content | frames from `eink_frames.py raw` (same `frame()` as the byte-exact stock check; GC16 including the full-screen A → B ramp capture, run 3; `test_eink_frames.py`: raw = `build` frames without headers/idle). `b6play` checks on the device: exactly FRAMES frames, FNV-1a 64 from the manifest, byte 0 = 0, byte 2 = template, no drive value 3; each ring copy compared after the copy |
| Repeated or dropped frame while streaming (extra drive in one direction) | one copy per frame between flips (1.4 MB, ~1 ms); every frame interval from the flip-event vblank timestamps must be 10..14 ms (85 Hz = 11.8, one repeat = ~23.5): otherwise abort → OFF at once. The dry run (rails off) runs the identical ring/copy/gate path with the template |
| Abort mid-update | partial update, DC of the frames sent so far; cleared by the next INIT (as after any interrupted stock update). Residual: visible artifacts, no damage expected (strong evidence: bounded to < 1 s of stock waveform drive) |
| Wrong temperature range | GC16 files for ranges 7..10 (18..33 °C); `b6play` refuses a file whose range differs from the measured one (stock rule); INIT is fixed at range 13 because LK runs exactly that on every boot ("order=0, temp=48, mode=0x1, total=51", all 24 stored LK boots, certain) |
| Old image unknown (LK logo) | INIT has one sequence for every transition (all 1024 indices equal, checked in the waveform): independent of the old image; afterwards the screen is white, which GC16 `up` assumes; `down` assumes the ramp that `up` drew |
| Longer rails-on time | window = 40 + (frames + 2) · 14 + 100 ms: INIT 882 ms, GC16 574 ms (cap 2000); expected on-times ~0.67 s / ~0.40 s |
| INIT frames vs LK's | assumption: LK's INIT uses the same frame format as the kernel driver (same panel timing and waveform file; LK's own frame builder not disassembled) — guess; the visual result is the check |

**Trial M4-5 (the owner watching; `para` pre-armed)**
0. From V1: `para`+0x1000 = 1, write `boot_a`, trial boot slot A; temperature.
1. `b6play init_r13`. Expected: full-screen black/white flashing for ~0.6 s like at boot, ending white; the
   Bigme logo and "Loading...." are gone. 51 + 2 flips, intervals 10..14 ms, status off.
2. `b6play gc16_up_rN` (N from the temperature: 27 °C → 8, 28 °C → 9). Expected: a short flash, then 16
   vertical grey bands (each ~5.7 mm), black at the left edge to white at the right.
3. `b6play gc16_down_rN`. Expected: back to a uniform white screen.
4. Pass = as expected, no stripes, no partial areas, no PMIC fault bits, no abort. **Stop** on anything else.
5. `reboot -f` → V1.

## M4-5 attempt 1 (2026-12-08, image 4ee363b8…, `work/device/m4-5/`): stopped in the dry run, rails never on

- Boot as before (WDT_MODE 0x7d, PMIC standby, 28 °C). `b6play init_r13`: data checks passed (51 frames, FNV
  ok); **dry run stopped at the second flip: frame interval 24.3 ms** (one missed vblank) → exit 5, PMIC never
  opened. The gate worked as designed.
- Cause (strong evidence): after each flip `load_buf` read the 1.4 MB copy back for a compare; the dumb buffers
  are mapped write-combined, so the read-back takes longer than a frame period. `b6empty` / `b6du` never copy
  inside the sequence. Fix: write-only copy (the source frames are verified in full before the rails go on),
  copy time measured and printed; `test_b6play.py` forbids a read-back in `load_buf`.
- Return with `reboot -f`: `para` consumed again, `seccfg` state 0.

## M4-5 result (2026-12-08, image 4a9048e9…, commit 7c3cc19, `work/device/m4-5b/`) — passed

First full-screen updates on mainline; every step the owner-observed.
| Step | Frames / intervals | Rails on | The owner |
|---|---|---|---|
| `init_r13` (28 °C) | 53/53, 12.126–12.137 ms, copy ≤ 0.92 ms | 680 ms | display cleared to white, "two black flashes" = the two black phases of the INIT sequence |
| `gc16_up_r9` (28 °C) | 31/31, 12.127–12.136 ms | 413 ms | 16 bands black (left) → white (right), clean, no distortion between bands |
| `gc16_down_r9` (28 °C) | 31/31, 12.120–12.140 ms | 413 ms | fully white, no traces of the bands |
| `init_r13` again (27 °C) | 53/53, 12.128–12.134 ms | 680 ms | see dots below |

ON 35.5–35.9 ms (PG after 9 polls) every time; STATUS off, no window trip, PMIC fault bits clear (INT1 0x00)
after every step. Frame period on this mode is 12.13 ms (82.4 Hz; the earlier means of 11.2–11.8 ms were
wall-clock flip waits, not vblank timestamps).

**Black dots**: under a flashlight the owner sees randomly scattered single black dots on the white screen, no
pattern. They stay **at the same positions after a second INIT** (every pixel driven through two full black/white
cycles) → fixed panel or cover-layer features, not drive residue (strong evidence). Not known whether they
existed before (no earlier flashlight check). Against a cause in our updates (strong evidence): stock waveforms,
stock frame counts and timing, no PMIC faults, and every dot position got the same drive as its neighbours (a
data fault would follow the square, a band edge or a column). **Checked on V1 the same day (owner): the dots are
still there, also through LK's own boot INIT** → fixed panel features independent of our updates (certain that
our updates do not change them). Baseline for later trials: compare dot positions under a flashlight.

Return with `reboot -f`: see `after.txt` (`para`, `seccfg`).

## E0 review and plan (2026-12-08): kernel scanout hook, rails off

Step E0 of `docs/eink-engine.md`: first in-kernel frame path. The engine core (E1, `mainline/eink/`) runs in the
kernel for the first time and streams its frames through a hook in mediatek-drm into RDMA0, one per vblank.
**The rails stay off by construction**; the owner's check is only that nothing changes on the panel.

### Facts the design rests on
| Fact | Source | Confidence |
|---|---|---|
| MT6765 has no CMDQ client and no shadow registers in our DT/driver data → `mtk_crtc_ddp_irq` writes the plane registers (RDMA `MEM_START_ADDR`, pitch, format) directly in the vblank IRQ; this is the path every `b6play` flip used | `mtk_crtc.c` 7.3.8, patch 0010 (`mt6765_mmsys_driver_data` without `shadow_register`), DT without `mboxes` | certain |
| An address written in vblank IRQ N is scanned from the next frame on: 53/53 and 31/31 flips with 12.13 ms intervals, no repeats, in M4-5 | `work/device/m4-5b/` | strong evidence |
| A write-only copy of one frame (1.41 MB) into a write-combined buffer takes ≤ 1.1 ms; any read-back of such a buffer misses the vblank | M4-5 attempt 1 / result | certain |
| CMA is 32 MiB (`cma=32M`): ring of 3 + 1 idle buffer = 5.6 MiB | DT bootargs | certain |

### Design (patch 0015 + `mtk_eink` spike, Kconfig `DRM_MEDIATEK_EINK`)
1. **Hook in `mtk_crtc`** (~60 lines): `mtk_crtc_set_scanout_hook(crtc, ops, ctx)` / `…_clear`. In
   `mtk_crtc_ddp_irq`, while a hook is set, the hook returns the next buffer (DMA address, pitch 1296, BGR888)
   and the IRQ writes it to layer 0 with `mtk_ddp_comp_layer_config` (same 4 register writes as a user flip);
   user plane configs stay pending and are not written. Page-flip events complete as before. Clearing the hook
   re-marks plane 0 as pending, so the next vblank restores the user's buffer. `atomic_disable` clears the hook
   first. Everything under the existing `config_lock`.
2. **Engine spike `mtk_eink.c`**: attaches to CRTC 0; waveform via `request_firmware("b6/waveform.bin")`
   (initramfs `/lib/firmware`, generated from `dumps/waveform.bin` at build time, never committed); test images
   `white` and `ramp16` computed in the kernel (same formula as `eink_frames.named_image`); `eink_core.c`
   compiled in unchanged.
   - Run = (slot, temperature range, old image, new image), as the M4-5 files. All frames are generated first
     into vmalloc (≤ 51 × 1.41 MB, cached memory), FNV-1a 64 over all frames computed there; generation time
     per frame measured (input for E4).
   - Scanout: a kthread (SCHED_FIFO) copies the next frame write-only into the free ring buffer; the IRQ hook
     only picks a ready buffer. No buffer ready at a vblank = **underrun** (in E2 with rails: abort → idle
     frame → OFF; here: counted, run marked failed). After the last frame: the all-zero idle buffer, then the
     hook is cleared.
   - Two modes: `rt` = one frame per vblank (timing test); `verify` = each frame held for 4 vblanks, then read
     back from the scanout buffer and hashed (the read is outside any deadline; repeats are harmless with the
     rails off).
   - Interface: debugfs `/sys/kernel/debug/b6eink/run` (write `MODE NAME`, e.g. `rt gc16_up_r9`), `result`
     (frames, FNV of the generated frames, read-back mismatches, interval min/max from vblank timestamps,
     underruns, copy and generation time max).
3. **No power path**: the E0 image is built with `CONFIG_B6_EPD_PMIC_POWER=n` (the ON ioctl is not compiled; the
   PMIC driver keeps STANDBY, notifiers and STATUS); `mtk_eink.c` has no reference to the PMIC driver. Static
   test: no `b6_epd`/`B6EPD_IOC_ON` symbol in `mtk_eink.c`, config check, hook only in IRQ + clear paths.
4. **User tool `b6e0`**: idle modeset with the template buffer (as `b6empty`), keeps the CRTC active, runs the
   debugfs commands, compares each run's FNV with `/run/b6frames/play/manifest.txt` (the M4-5 files, made by
   `eink_frames.py`), afterwards does one user flip and waits for its event (restore check), prints results.

### Hazards and mitigations
| Hazard | Mitigation |
|---|---|
| Rails come on during E0 | impossible by construction: ON ioctl not compiled, engine has no PMIC reference, `b6play`/`b6du` cannot power (static test + PMIC STATUS before/after each run) |
| Wrong address in RDMA (freed or foreign buffer) | buffers allocated once per run from the DRM DMA device, freed only after the hook is cleared and one more vblank has passed; with the rails off a wrong scanout has no panel effect (requirement 1) |
| Hook left active (user flips lost) | `atomic_disable` and run end clear it; `b6e0` checks the restore flip |
| Kernel crash / lockup in the new code | panic + watchdog reset as before (R10); rails off |
| Work in IRQ context | the IRQ only selects a prepared buffer and writes the same registers as today; generation and copies run in process context |
| Waveform data in the image | only in the test image (like the M4-5 frames), from `work/`/`dumps/`, never committed |

### Trial E0 (the owner watching; `para` pre-armed)
0. From V1: `para`+0x1000 = 1, write `boot_a`, trial boot slot A. PMIC STATUS = off.
1. `b6e0 verify init_r13`, `verify gc16_up_r9`, `verify gc16_down_r9`: FNV = manifest, 0 read-back
   mismatches.
2. `b6e0 rt` for all nine M4-5 files: FNV = manifest, N + 1 intervals all 10..14 ms, 0 underruns, restore flip
   completes.
3. PMIC STATUS off after every run, no window trip.
4. Expected on the panel: **no change at all** (Bigme logo and "Loading...." stay). Any change → stop.
5. `reboot -f` → V1; check `para` and `seccfg`.

Pass = all of 1–4. Then E2 adds the power path (the in-kernel PMIC interface with the same window and notifiers)
and a separate rails-on review.

## E0 build (2026-12-08, image 1b3c1886…)

- Patch `0015-drm-mediatek-eink-scanout-hook.patch` (hook in `mtk_crtc.c`, Kconfig `DRM_MEDIATEK_EINK`, init/fini
  in `mtk_drm_drv.c`), engine `mainline/drivers/mtk_eink.c`, core `mainline/eink/` copied into
  `drivers/gpu/drm/mediatek/` by `build.sh`; waveform as `/lib/firmware/b6/waveform.bin` in the initramfs.
- `b6.config`: `# CONFIG_B6_EPD_PMIC_POWER is not set`, `CONFIG_DRM_MEDIATEK_EINK=y`. Checked in the build:
  no `power_on` / `b6epd_ioctl` symbol in vmlinux (the power interface is not compiled).
- Kernel compiles without warnings (FRAME_WARN 2048). Image 24.5 MB (kernel 21.0, ramdisk 3.5).
- `tools/tests/test_mtk_eink.py`: hook only in IRQ / set / take / disable paths, user plane re-marked on clear,
  no PMIC/GPIO/I²C/register access in the engine, IRQ path without copies or allocation, read-back only in
  verify mode, buffers freed after the run; `b6e0` refusals (power interface present, unknown name, drive data
  in the template) and verdicts (FNV, frame count, interval range, read-back, kernel status).
- Not tested before the trial: the hook and engine on the device (this is the trial).

Trial commands (after the boot, shell `tools/b6sh.py /dev/ttyACM1`):
`b6e0 verify init_r13 gc16_up_r9 gc16_down_r9`, then
`b6e0 rt init_r13 gc16_up_r7 gc16_down_r7 gc16_up_r8 gc16_down_r8 gc16_up_r9 gc16_down_r9 gc16_up_r10 gc16_down_r10`
(the temperature range does not matter with the rails off; every range exercises other tables), `dmesg | grep
b6eink`. Expected: every run PASS, restore flip ok, no `/dev/b6-epd-pmic`, no change on the panel.

## E0 trial 1 (2026-12-08, image 1b3c1886…, commit 780ea7b, `work/device/e0/`): frames and timing correct, vblank stall

Boot: engine registered ("no panel power path"), no `/dev/b6-epd-pmic`, GPIO19 PWRUP out low before and after.
| Run | Result |
|---|---|
| kernel-generated FNV, all 9 M4-5 updates | **equal to the manifest** (`eink_frames.py`) → the E1 core produces byte-identical frames in the kernel (certain) |
| `verify` init_r13 / gc16_up_r9 / gc16_down_r9 | every frame read back from the scanout buffer equal (3 + 12 + 12 frames), then **stall**: no vblank for 500 ms, -ETIMEDOUT |
| `rt` gc16 up/down r7–r10 (8 runs) | **pass**: 34/29 frames + idle latched, intervals 12.127–12.135 ms, 0 underruns, copy ≤ 1.6 ms |
| `rt` init_r13 | 51 frames + idle latched, intervals 12.128–12.135 ms, 0 underruns; stall one vblank before "done" |
| restore flip, pins after | ok, unchanged |

Generation: 46.4–46.9 ms per frame (unoptimised per-pixel loop, 1 core) → 3.9 frame periods: the pipelined
real-time generation (E4) needs ~4× faster code; phase 1 pre-generation works as designed.

**Stall cause** (strong evidence): the engine held no vblank reference; DRM switches the vblank IRQ off
`vblankoffdelay` = 5000 ms after the last reference, so the hook stops being called. Every stall came ~5 s after
the preceding reference (modeset, or the end-of-run vblank waits of the run before); the 8 passing runs fit in
the window. Effect with the rails on would be a frame repeated until the 2 s PMIC window — the E2 driver must hold
the reference (and E2's rails-on review must treat "no vblank" as an abort condition). Fix: `drm_crtc_vblank_get`
before the hook, `put` after the final waits; image a4c6cef2… (test asserts the order).

## E0 result (2026-12-08, image a4c6cef2…, commit 467775e, `work/device/e0b/`) — passed

Trial 1: the owner saw no change on the panel (as expected, rails off). Rerun with the vblank reference:
| Run | Result |
|---|---|
| `verify` init_r13, gc16_up_r9, gc16_down_r9 | **pass**: FNV = manifest; 51 + 29 + 29 frames read back from the scanout buffer after scanout, all equal; idle latched, state done |
| `rt` init_r13 + gc16 up/down r7–r10 (9 runs) | **pass**: FNV = manifest; all frames + idle latched; intervals 12.127–12.134 ms; 0 underruns; copy ≤ 1.2 ms |
| restore flip, pins, power interface | ok; GPIO19/43/45 unchanged; no `/dev/b6-epd-pmic`; no kernel warnings |

E0 shows (certain for these 12 updates): the E1 core in the kernel generates byte-identical frames, the scanout
hook latches exactly one frame per vblank, and the display returns to the user's buffer afterwards.
Generation was 29.1 ms per frame in this boot (46.5 ms in trial 1; same code — likely CPU frequency, not
checked): still > 1 frame period, so E4 needs faster generation (NEON / per-row table lookup) or ≥ 3 cores.

## E2 review and plan (2026-12-08): KMS e-ink driver with the in-kernel power path

E2 turns the E0 spike into the driver of `docs/eink-engine.md`: user space sees a normal KMS display with a grey
plane, damage clips and a waveform-mode property; the engine generates the frames, owns the scanout through the
E0 hook and switches the rails through `b6-epd-pmic`. **New compared with every earlier step: the kernel, not a
test tool, decides when the rails go on**, driven by any KMS client. E2 is therefore split: E2a with the rails off
by construction (as E0), E2b with the power path, one trial per step with the owner watching.

### What is already proven (and reused unchanged)
| Item | Evidence |
|---|---|
| PMIC sequence, VCOM set/verify (never PROG), PG polling, OFF, window hrtimer (GPIO drop in hard IRQ), panic/reboot/shutdown notifiers, watchdog reset of hangs (R10) | M4-3a…d, used by every rails-on update in M4-4/M4-5 |
| Frame format, waveform tables, temperature-range rule, INIT independent of the old image, GC16/DU sequences | M4-4, M4-5 on the panel (owner) |
| E1 core and fast path byte-identical to `eink_frames.py`; in-kernel frames byte-identical; hook latches one frame per 12.13 ms vblank, 0 underruns | `test_eink_core.py`, E0 |

### Design decisions for E2
1. **Logical mode vs hardware mode (main technical risk, E2a):** user space must see the panel (1072 × 1448
   portrait, grey), the pipeline runs 432 × 1089 (DSI timing). `mtk_crtc_mode_set_nofb` programs the components
   from `crtc->mode` (the user-visible mode). Plan: in e-ink mode the connector reports the logical mode; a
   `mode_fixup` in the e-ink path gives the 432 × 1089 timing as `adjusted_mode`, and the e-ink CRTC programs the
   hardware from `adjusted_mode` (patch to `mtk_crtc.c`, only for the e-ink CRTC). Fallback: keep the hardware
   mode and let the e-ink primary plane bypass the plane-inside-CRTC check. Decided by an E2a experiment.
2. **UAPI:** primary plane formats R8 (grey) and XRGB8888 (converted, Y = (76R + 150G + 29B) / 256 like stock);
   `FB_DAMAGE_CLIPS` (no clips = full screen); plane property `eink waveform` (enum gc16, du, init, gl16, glr16,
   auto; default auto) and `eink full refresh` (bool, one-shot). `auto`: DU when the damage is all black/white in
   old and new image, else GC16 (refined in E3; stock "auto clean" variants later). A2 and HD are not offered
   (HD → GC16 internally only for the einkd mode codes). The plane's buffer is never scanned out: layer 0 belongs
   to the engine for the CRTC's whole life (hook set at enable, cleared at disable).
3. **Update path (phase 1, no real-time generation):** commit → copy damage of the new image (rotated to layer
   coordinates) → per-pixel index/last → all frames generated (fast path, 3 threads, cached memory, ≤ 72 MB) →
   checks → power on → stream (ring 3 + idle, E0 code) → idle frame latched → power off. Latency ≈ generation
   (~6 ms/frame → GC16 ~0.2 s) + update. A commit during an update is queued: one pending slot, damage united,
   newest image (per pixel consistent because `last` changes only when an update is generated). Real-time
   pipelining = E4.
4. **First update after boot is forced to INIT, full screen** (old image unknown: LK logo; INIT is valid for
   every old image, as LK itself does it).
5. **Power interface in the kernel:** `b6-epd-pmic` exports `b6_epd_power_on(window_ms, *temp)`,
   `b6_epd_power_off()`, `b6_epd_temperature()` — the existing `power_on`/`off_locked` code, unchanged. The user
   ioctl interface (`/dev/b6-epd-pmic`) is compiled out in E2 builds (one power owner: the engine). Kconfig:
   `B6_EPD_PMIC_POWER` (in-kernel API) and `B6_EPD_PMIC_UAPI` (ioctl, test tools only), never both in one image.

### Hazards and mitigations (E2b)
| # | Hazard | Mitigation |
|---|---|---|
| H1 | Scanout stops or stalls with the rails on (E0 found one: no vblank reference) | vblank reference held for the CRTC's whole e-ink life; **engine watchdog**: if no frame is latched for 2 frame periods (25 ms, hrtimer) → idle frame + power off; independent backstop: PMIC window per update = frames · 12.13 ms + 150 ms (cap 2000 ms), GPIO drop in hard IRQ |
| H2 | Frame not ready (underrun) → previous frame repeated = extra drive | phase 1 generates every frame before power on; the IRQ only switches prepared buffers; the copy (≤ 1.6 ms measured) has 10 ms slack; an underrun aborts (idle + off), counted and logged |
| H3 | Wrong frame content | the core is byte-identical (tests + E0); at waveform load every table value is checked to be 0..2 (no drive 3 anywhere); ring buffers get the control template once and only drive bytes are written afterwards (static test); E2a compares every update's FNV with `eink_frames.py` for scripted updates |
| H4 | CRTC disabled, suspend or client exit during an update | the hook's `disabled` callback (process context, before the hardware stops) powers off synchronously, then aborts; tested in E2a (rails off) and once in E2b |
| H5 | Wrong temperature range | PMIC NTC read before generation; `b6_epd_power_on` reads it again and the update is regenerated once if the range differs, else refused; outside 0..50 °C refused (stock rule; since #191 the range comes from min(PMIC NTC, battery) as stock, the 0..50 °C check stays on the PMIC reading: `docs/eink-engine.md` "Battery temperature source") |
| H6 | Wrong old image (DC imbalance across updates) | `last` per pixel exactly as stock (16 levels); forced INIT first (D4); an aborted update marks the area "unknown" → the next update there is forced to GC16 full area (stock clears with GC16 too) |
| H7 | Any KMS client can trigger updates (rate, size) | one update at a time; rails off between updates (stock keeps them on briefly; ours is the safer variant); mode set restricted to the phase-1 list; rails-on time per update bounded by the window |
| H8 | Two power owners (ioctl + engine) | UAPI compiled out (D5), static test |
| H9 | Kernel crash, hang, reboot, watchdog reset with the rails on | unchanged: panic/reboot notifiers and .shutdown (GPIO drop), watchdog ~17 s, LK powers down after a reset (F2) |
| H10 | Mode split wrong (hardware programmed with the user mode) | E2a scanout check: frames are only accepted if the RDMA size equals 432 × 1089 (debugfs read of the CRTC state and the guarded register read used in M4-1); otherwise the engine refuses to power on |

### Steps
**E2a — driver, rails off by construction** (image without `B6_EPD_PMIC_POWER`; the engine calls a stub that
logs "would power on, window N ms"):
1. Mode split (D1) and the plane/properties (D2); `modetest`-style check: connector shows 1072 × 1448, hardware
   runs 432 × 1089 (12.13 ms vblanks).
2. Test client `b6e2` (KMS atomic, dumb R8 buffer): scripted updates — INIT, GC16 white → ramp16 → white, DU
   square (partial, damage clip), GL16 and GLR16 on a text-like pattern, XRGB input, an update queued during
   another one. The driver reports per update (debugfs `b6eink/last`): mode, area, range, frames, FNV,
   latch stats, stub window. Host-side expected FNVs from `eink_frames.py` (extended for areas and the new
   images), checked in `b6e2`.
3. Fault injection (debugfs, E2a only): skip a frame copy (→ underrun abort), CRTC disable mid-update (→ "power
   off" stub called before the hardware stops), no vblank for 50 ms (→ engine watchdog). Each must end with the
   idle frame and the stub OFF.
4. Pass = all FNV equal, all faults handled, no warnings; the owner: no change on the panel.

**E2b — rails on** (image with `B6_EPD_PMIC_POWER`, without UAPI and without fault injection), the owner watching,
expected result stated before each step, `para` pre-armed:
1. `b6e2 init` → as M4-5 step 1. 2. `b6e2 gc16 ramp` / `gc16 white` → bands and back. 3. `b6e2 du square` /
   back. 4. `b6e2 gl16 text`, `glr16 text`. 5. Optional, separate approval: client killed during a GC16 update →
   rails off at once, partial bands, the next INIT clears them.
Pass = as expected; PMIC fault bits clear; no window trips; latch intervals 10..14 ms; generated FNVs equal.

**Then E3:** einkd's KMS backend on this driver.

### Open points before E2a code
- The exact way to report the logical mode (connector mode from the panel node vs. a fixed e-ink mode in the CRTC)
  — decided by the E2a experiment (D1).
- `auto` mode heuristics beyond "DU when black/white" — kept minimal in E2, einkd sends explicit modes.

## E2a build (2026-12-08, image 269d7cb7…): KMS e-ink CRTC, power stub

Built; not yet run on the device. Rails off by construction: `# CONFIG_B6_EPD_PMIC_POWER is not set`, so the
engine's power calls are a stub (counted, logged at debug level) and `b6-epd-pmic` has no power interface at all.

**Code**
- `mainline/patches/0015-drm-mediatek-eink-crtc.patch` (replaces E0's scanout-hook patch): CRTC 0 is the e-ink
  CRTC (`CONFIG_DRM_MEDIATEK_EINK`). One primary plane, formats R8 and XRGB8888, never scanned out. The engine
  attaches its ops once at KMS init (`mtk_crtc_eink_attach`: refused with shadow registers, a CMDQ channel or an
  enabled CRTC). Mode split (D1, decided): CRTC `mode_fixup` → engine replaces the user mode with the DT
  hardware timing; `mode_set_nofb` programs from `adjusted_mode` on this CRTC; `hw_init` configures layer 0
  disabled instead of the user planes (as upstream: no layer before the CRTC runs); the vblank IRQ writes layer 0
  from the engine under `config_lock`; user plane configs never reach the hardware; `atomic_disable` calls the
  engine first; `atomic_flush` hands the commit (old/new plane state) to the engine. Plane properties
  `eink waveform` (enum) and `eink full refresh` (one-shot) in `mtk_plane_state`. Kconfig
  `DRM_MEDIATEK_EINK_FAULTS` depends on `!B6_EPD_PMIC_POWER`; the engine also has an `#error` for the pair.
- `mainline/drivers/panel-b6-eink.c` (DT `bigme,b6-eink-panel`, replaces `panel-dpi`): reads the 432 × 1089
  `panel-timing` (refuses any other size), reports the logical mode 1072 × 1448 with the same clock and porches
  (28 Hz nominal; never programmed), exports the hardware mode to the engine. No supplies, GPIOs or I²C.
- `mainline/drivers/mtk_eink.c` (engine, rewritten): damage copy (rotated, XRGB → Y), one pending slot (areas
  united, stronger mode wins), worker thread (SCHED_FIFO) with one update at a time under `run_lock`; frames
  generated by 3 threads into per-frame vmalloc buffers before power on; FNV of all frames (debugfs `hash`);
  window = frames · 12.13 ms + 150 ms (cap 2000); stream with the E0 ring rule (buffer of frame f reused only
  after frame f − 1 was latched); watchdog 25 ms; power off directly after the stream or on any failure.
  Rules: first update INIT full at range 13; refused (temperature outside 0..50 °C, table missing, > 64 frames,
  CRTC not in the hardware timing) or aborted updates mark their area unknown → the next update over it is GC16
  over the union; `auto` → DU only if new and last are black/white in the aligned area. Waveform refused at load
  unless every drive value is 0..2 (`eink_wf_check`, new in the core; the real waveform passes).
  H10: at enable the engine checks `adjusted_mode` = 432 × 1089 at the DT clock, else every update is refused.
  Disable: `stopping`, wait for the running update (bounded by the watchdog), power off, vblank reference put.
  debugfs `b6eink/`: `last` (report), `state`, `hash`, `fault` (fault builds only: `skip_copy K`, `stall_ms N`).
- `b6-epd-pmic`: in-kernel interface `b6_epd_temperature()` (any build), `b6_epd_power_on(window_ms)` /
  `b6_epd_power_off()` / `b6_epd_status()` (only with `B6_EPD_PMIC_POWER`; the existing `power_on`/`power_off`
  code). D5 changed: no separate UAPI option; the ioctl device exists only with `B6_EPD_PMIC_POWER` and without
  the engine (`B6EPD_UAPI`), so an engine image never has two power owners. `the_epd` is now published after the
  window timer is set up. Shared declarations: `mainline/drivers/b6-eink.h` (→ `include/linux/`).
- `initramfs/b6e2.c` (replaces `b6e0`, removed with the E0 debugfs interface): atomic KMS client. Refuses unless
  `b6eink/state` says "power stub" and the fault file exists, and if `/dev/b6-epd-pmic` exists. Script: modeset
  (forced INIT), GC16 ramp, auto → DU, auto → GC16, GL16, GLR16, DU, full refresh, XRGB8888 whole plane, copy
  skipped (underrun) + the forced GC16 after it, 100 ms vblank stall (watchdog) + the forced GC16 after it, CRTC
  disable 120 ms into a GC16 update + re-enable, TEST_ONLY refusals (scaled plane, waveform value 9). For every
  update it compares `b6eink/last` with its own model (same rules, the core's fast generator): waveform, forced
  flag, area, range (from the reported temperature), frame count, FNV, status, latched = frames + 1, 0 underruns,
  latch intervals 12.13 ms ± 0.6 ms (also proves the hardware timing: the logical mode would give ~35 ms).
- Expected FNVs (plan: `eink_frames.py`): `tools/tests/test_b6e2.py` checks the b6e2 model independently on a
  synthetic waveform with all five slots: the engine rules re-implemented in Python, frames from the reference
  generator (`eink_host frames`, byte-identical to `eink_frames.py` per `test_eink_core.py`); all 14 steps equal.
- Not in the script: an update queued during another (the merge result depends on timing; the merge rule is
  static code). The M4 tools (`b6kms`, `b6empty`, `b6du`, `b6play`) refuse on this image: the connector offers
  only the logical mode.

**Tests:** `test_mtk_eink.py` (rewritten for E2: patch, engine, PMIC interface split, panel, DT, config),
`test_b6e2.py`, `test_eink_core.py` (+ `eink_wf_check`), `test_b6_epd_pmic.py` (conditional-nesting aware). All
self-tests pass; kernel build without warnings.

**Trial E2a** (the owner watching; `para` pre-armed; rails stay off): boot, `dmesg | grep -i "b6eink\|panel-b6"`
(engine attached, "power stub"), `cat /sys/kernel/debug/b6eink/state`, `b6e2`. Expected: PASS, every report
`status ok` except the two fault steps, power ons = offs, no kernel warnings; **no change on the panel**. Logs to
`work/device/e2a/`.

## E2a trial run 1 (2026-12-08, image 269d7cb7…, commit d0ba04b, `work/device/e2a/`): mode split and frames ok, watchdog bug

- Boot: `panel-b6-eink` "hardware 432x1089, user mode 1072x1448"; engine attached on CRTC 0, "power stub (rails
  stay off)"; `b6-epd-pmic` read-only, no `/dev/b6-epd-pmic`. Two procedural details: the reboot from V1 must be
  detached (`setsid sh -c "sleep 1; reboot"`; the backgrounded one died with the SSH session), and the test shell's
  root is p50, so `b6e2` reads the waveform from `B6E2_WF=/tmp/wf.bin` (copied from `mmcblk0p39`, sha256 equal to
  the file the kernel loaded).
- **Mode split works (certain):** user mode 1072 × 1448 28 Hz, latch intervals 12130–12131 µs (hardware timing).
- **Frames byte-identical (certain):** INIT r13, 51 frames, FNV `38fd51abc56873df` = the model's. Generation 189 ms
  for 51 frames (3.7 ms/frame, 3 threads), copy ≤ 1.05 ms/frame; damage copy from the WC dumb buffer up to 84 ms
  for a full XRGB plane.
- Faults: skip-copy → underrun abort after 5 latches; CRTC disable waited 689 ms for the running update, then power
  off; power ons = offs (+1 for the disable).
- **Bug 1 (design error, certain):** the 25 ms watchdog was applied per wait, but a wait can span up to 3 vblanks
  (first fill, final "idle latched → done"); every update ended "engine watchdog", so the first INIT never
  completed and every later update was forced INIT. Fix: timeout restarts on every handled vblank ("no vblank for
  25 ms", as specified in H1); static test.
- **Bug 2:** `adjusted_mode` without `crtc_*` fields → "Can't calculate constants, dotclock = 0" per commit. Fix:
  `drm_mode_set_crtcinfo` in `mode_fixup`.
- **Bug 3 (b6e2):** range read from the wrong field. Fixed.
- Back on V1: `para` consumed, `seccfg` 0, slot B active. Rebuilt: image 99571c68….

## E2a result (2026-12-08, image 99571c68…, commit 5246787, `work/device/e2a/`) — passed

`b6e2`: **PASS, 0 failed checks**, all 15 updates as the model (waveform, forced flag, area, range 9 at 28 °C / 13
for INIT, frame count, FNV of all frames, latched = frames + 1, intervals 12.13 ms). Faults: skip-copy → "underrun",
100 ms vblank stall → "engine watchdog (no vblank for 25 ms)", both followed by a forced GC16 over the unknown area;
CRTC disable during a GC16 update waited 604 ms for it, then power off; re-enable → whole-plane GC16; TEST_ONLY
refuses a scaled plane and waveform 9. No "dotclock" errors, no kernel warnings. Generation (3 threads): GC16 r9
29 frames 14–42 ms partial, ~107 ms full screen; INIT 51 frames 354 ms (first update incl. frame buffer setup).
Frame copy ≤ 1.09 ms. The owner: no change on the panel in runs 1 and 2. Back on V1: `para` consumed, `seccfg` 0,
slot B active. Procedure note: the reboot from V1 must be its own SSH command
(`sync; setsid sh -c "sleep 1; reboot" </dev/null >/dev/null 2>&1 &`), not chained after `b6slot`.

**Next: E2b** (rails on, image with `B6_EPD_PMIC_POWER`, no fault injection), own approval per step.

## E2b safety check and build (2026-12-08, image 01c4c0f0…): the kernel switches the rails

**What changes against E2a** (certain, from the build: `.config`, `System.map`):
- `CONFIG_B6_EPD_PMIC_POWER=y`: the engine calls the existing `power_on`/`power_off` code of `b6-epd-pmic` (same
  register writes, verify, window hrtimer first, ENABLE, PG polling, VCOM_CTRL; as M4-3c…M4-5). The only change
  to it: `b6_epd_power_on(window_ms, &temp)` returns the temperature the power on read.
- No second power owner: `b6epd_ioctl`/`b6epd_fops` are not in the kernel (`B6EPD_UAPI` = POWER without the
  engine). No fault injection: `DRM_MEDIATEK_EINK_FAULTS` cannot be selected with POWER (Kconfig + `#error`),
  `eink_fault_write` absent.
- Only `b6e2` can cause updates: the test init starts nothing but the chrooted USB shell; no fbdev/fbcon.

**Hazards re-checked with the rails on**
| # | Bound | Evidence |
|---|---|---|
| H1 stall | engine watchdog: no vblank for 25 ms → abort, rails off at once; PMIC window per update (INIT 51 frames → 768 ms, GC16 29 → 501 ms, DU 14 → 319 ms; cap 2000) drops the GPIOs in hard IRQ even if the engine thread hangs; then the hardware watchdog (~17 s) | E2a run 2 (stall fault → "engine watchdog"); M4-3a/b/d |
| H2 underrun | idle (no-drive) frame + rails off; frames are generated completely before power on, copy ≤ 1.09 ms per 12.13 ms | E2a run 2 (skip-copy fault → "underrun") |
| H3 frames | all frames generated before power on; byte-identical to the model (core verified against `eink_frames.py`); waveform refused unless every drive value is 0..2; ring buffers written only | E2a runs 1/2, `test_eink_core.py`, `test_b6e2.py` |
| H4 exit/disable | client exit → DRM removes the frame buffer: the plane is disabled, the CRTC stays on (DRM disables the CRTC only if that commit fails); a commit without a frame buffer starts no update, the rails stay off between updates. A CRTC disable waits for the running update (≤ window), rails off before the hardware stops | E2a run 2 (604 ms), E2b trial (exit after `textr`: no update, `enabled 1`), `drm_framebuffer.c` |
| H5 temperature | range from a reading before generation; the power on reads again (0..50 °C refused by the PMIC driver); a different range → rails off (only the idle frame was shown, as M4-3c), regenerate once, else abort | new, static test |
| H6 old image | first update after boot forced INIT, full screen, range 13 (as M4-5 step 1 / LK); aborted or refused areas → GC16 over them next | E2a run 2 |
| H10 mode | updates refused unless the CRTC runs 432 × 1089 at the DT clock | E2a (12.13 ms intervals) |

Residual risks (accepted as in M4-4/M4-5): if the vblank IRQ stops mid-update, the last drive frame is repeated
until the watchdog (≤ 25 ms, ~2 frames) or, if the engine thread hangs too, until the PMIC window ends (≤ 150 ms
margin, ~12 frames of the same drive values); a DC imbalance of that size is cleared by the next INIT/GC16 (guess,
no measurement). GL16 and GLR16 run on the panel for the first time (stock tables, used by the stock driver for
modes 0x20/0x40; strong evidence they are safe); the text pattern is pure black/white. Each check of the report
happens after the update (the model cannot gate the drive); b6e2 stops at the first failed check, so no further
rails-on step follows.

**`b6e2 steps`** (one process, `setsid`, log in `/tmp/b6e2.log`): refuses unless the engine reports "faults 0 power
on", and if `/dev/b6-epd-pmic` exists; first step must be full screen. Before each later step it waits for
`/tmp/b6e2.go` (Claude creates it after the owner confirmed the previous result). Per step: report vs model (as E2a),
power status not tripped and PG reached, PMIC INT1 (TSD/HOT/UVLO) and INT2 (undervoltage/VCOM) without fault bits
through the driver's read-only `registers` file (labels from the datasheet layout, strong evidence; M4-3c
baseline INT1 0x00, INT2 0x01 = EOC). Host-checked against the Python rules + reference generator.

**Trial E2b** (the owner watching; `para` pre-armed): `b6e2 steps init ramp white square unsquare text textr`
| Step | Expected on the panel | Rails |
|---|---|---|
| init | INIT flashing, ends white | ~0.65 s |
| ramp | 16 grey bands, black at the top to white at the bottom | ~0.4 s |
| white | back to white | ~0.4 s |
| square | black 200 × 200 square in the centre, nothing else changes | ~0.2 s |
| unsquare | the square back to white | ~0.2 s |
| text | text-like black pattern in the lower part (y 1080–1320) | ~0.4 s |
| textr | the pattern changes, same region | ~0.4 s |
Then the final go: b6e2 exits (plane disabled, rails stay off). Abort at any surprise: kill `b6e2` (same path as an
exit) or `reboot -f`. Pass = all steps as expected (owner), all checks ok, no PMIC faults, no window trips, latch
intervals 12.13 ms. The plan's optional step (client killed during a GC16 update) needs its own approval later.

## E2b trial (2026-12-08, image 01c4c0f0…, commit 8395918, `work/device/e2b/`): kernel-driven updates passed, H5 too strict

- Boot: engine "panel power on", `faults 0`, no `/dev/b6-epd-pmic`; PMIC baseline ENABLE 0x20, INT1/INT2 0x00/0x00,
  VCOM 0x1c/0x01.
- `b6e2 steps init ramp white square unsquare text textr`: **all 7 steps as expected on the panel (owner)** and
  every check ok: FNV = model, latched = frames + 1, intervals 12130–12131 µs, 0 underruns, PG after 9 polls,
  no window trip, PMIC INT1 0x00 / INT2 0x01 (EOC only) after every step, 28 °C (range 9; INIT 13).
  Rails on: INIT ~0.64 s, GC16 ~0.37 s, DU ~0.19 s, GL16/GLR16 ~0.37 s. GL16 and GLR16 ran on the panel for the
  first time: pattern appeared / changed in its region only. Exit after the final go: plane disabled, no update.
- Repeat of the change (new process `steps white text textr`; b6e2 now takes over the engine's `known` state and
  does not compare the first step's FNV): the `white` update was **refused safely**: reading 28 °C (range 9) →
  frames → power on read 27 °C (range 8) → rails off, regenerate → power on read 28 °C → "temperature range changed
  twice" → abort. The rails were on twice for the PG sequence only, with the idle frame on the scanout (as
  M4-3c); no PMIC fault; panel unchanged (owner). Cause: the ±1 °C jitter of the reading on a range boundary;
  my H5 rule was too strict. **Fix:** regenerate only if the power-on reading differs by more than 2 °C
  (`TEMP_TOL`; stock uses a reading up to 10 s old). Rebuilt: image 2e01a989….
- Procedure: `b6sh.py --push` failed once: inside the chroot `stty -F /dev/ttyGS0` reports "Not a tty", so the tty
  stayed in line mode (control bytes in the gzip data consumed, guess); a retry got through (md5 equal). Second candidate:
  the USB-C cable (owner: possibly broken at one end; a new one arrives 2026-12-09). Open; avoided by putting
  tools into the image; retest the push with the new cable.
- Back on V1: `para` consumed, `seccfg` 0, slot B active.

## E2b result (2026-12-08, image 2e01a989…, commit ebb8191, `work/device/e2b/`) — passed

Re-test `b6e2 steps init text textr`: **PASS, 0 failed checks**, all three as expected on the panel (owner: INIT
to white, pattern in the lower part only, GLR16 change in the same region only). FNV = model, intervals 12130–12131
µs, 0 underruns, PG after 9 polls, no window trip, PMIC INT1 0x00 / INT2 0x01 after every step, 28 °C (no
temperature regeneration needed). No kernel warnings. Back on V1: `para` consumed, `seccfg` 0, slot B active.
**E2 done**: the kernel driver turns KMS commits (damage, waveform property) into panel updates and switches the
rails itself. Not yet tried: the optional "client killed during a GC16 update" step (own approval).
Next: E3 (einkd's KMS backend on this driver).

## E3a safety check and build (2026-12-08, image `work/mainline/b6-e3a.img` 3bff25ab…, not run)

Changes against E2b (image 2e01a989):
- **Drain on CRTC disable** (`mtk_eink.c` `eink_disable`): under `run_lock` the running update ends, then the
  pending one runs, then `stopping`, rails off, vblank reference dropped. At most two updates, each inside its
  PMIC window; DRM orders commits on the CRTC, so nothing new arrives meanwhile. A client switching the display
  off (einkd sleep) gets its last image shown and the rails off when the commit returns.
- **Minimum off time 200 ms** (`b6-epd-pmic.c`): every power off and window trip stamps the time; a power on
  sleeps until 200 ms have passed. Datasheet SLVSAQ8G 8.3.1 (read 2026-12-08, certain): an ACTIVE during
  power-down first completes the strobes, then powers up, and "VB and VN may or may not be powered down and the
  discharge delay may be cut short"; stock DWNSEQ1 0xe0 = 3 + 6 + 24 + 48 ms strobes + 100 ms discharge. Without
  the gap a quick power on could poll PG while the old rails are still up and start frames during the
  re-sequencing. No minimum STANDBY time or cycle limit is stated, so frequent cycling itself is within spec;
  the gap caps it at < 5 per second. Cost: back-to-back updates wait up to 200 ms (E4 keeps the rails on).
- **einkd KMS backend** (`einkd/einkd_kms.h`): selected when `/dev/dri/card0` has a plane with `eink waveform`;
  R8 dumb buffer in screen coordinates, one blocking commit per flush (damage clip + waveform). Modes: Fast/
  Extreme → du (Bayer dither with anti_flicker), HD → gc16, Regal → glr16, clean → gc16. The enabling commit
  (start, resume) is a modeset (whole plane) and always gc16 from a fully written buffer. Sleep = CRTC off.
  No PMIC, I2C, debugfs or panel-timing access; the stock debugfs switches are not written on this backend.
- **Touch**: einkd accepts `generic ft5x06 (NN)`; touches going down at y ≥ 1448 are soft keys 1–5 by x
  (edges 256/457/650/854), never touches.
- Test init: devpts and `/dev/shm` (einkterm pty, client surfaces).

Tests: `test_einkd.py` (helpers in the self-test build: inverse rotation, mode map, Bayer, zone edges;
end-to-end zone test; static KMS rules), `test_mtk_eink.py` (drain order), `test_b6_epd_pmic.py` (off time).
The ioctl path of the KMS backend runs only on the device (no e-ink DRM device on the host).

### E3a trial plan (each device step with the owner's approval; the owner watches the panel)
Pre-arm `para`, write `boot_a`, set slot A for one try, reboot (as E2b). In the shell:
`EINKD_STATE=/tmp/policies /run/b6bin/einkd -v 2>/tmp/einkd.log &`
1. einkd start: log "KMS backend … soft-key zone on"; first update after boot forced INIT, full. Expect: INIT
   flashing, then plain white.
2. `/run/b6bin/einkterm -f /usr/share/einkd/font.psf -s 2 /bin/sh &`: expect the prompt at the top (below
   an empty 64 px bar area) and the on-screen keyboard at the bottom.
3. The owner types `echo hi` + Enter on the on-screen keyboard: expect DU updates per key, the output line, then
   after the pause the GC16 clean over the typed area.
4. Soft key 3 (middle, "back" = Up in einkterm): expect `echo hi` again on the prompt line (zone → key, no touch).
5. `einkctl sleep`: expect no visible change (no sleep screen client), einkd log "display off after N ms",
   `b6eink/state` enabled 0, PMIC status off; then `einkctl resume` and one key typed: a full GC16 (enabling
   commit), then DU.
6. Stop einkd and einkterm. Checks after every step: `b6eink/last` status ok, PMIC INT1/INT2 = baseline,
   power on/off counts equal, no kernel warnings; cycles per minute from the counters.
Abort criteria: any update status fail with the rails on, PMIC fault bits, a power-on without PG, or anything
unexpected on the panel → stop einkd, reboot to V1.

## E3a trial (2026-12-08, image 3bff25ab…, commit 40c664e, `work/device/e3a/`) — passed without touch

einkd chose the KMS backend by itself. 11 updates, all `status ok`, 0 underruns, PG after 9 polls, PMIC INT1 0x00
/ INT2 0x00–0x01 after every step, no kernel warnings. The owner watched every step:
1. einkd start: forced INIT, full screen (51 frames) → plain white. ✔
2. einkterm: focus GC16 (full) + DU over the text area → prompt at the top, keyboard at the bottom. ✔
3. `echo hi` + Enter through einkterm's input FIFO (one key per 300 ms): 7 DU updates, then one merged DU with
   the output line → both lines shown. ✔ Updates went out every ~425 ms (14 DU frames ≈ 170 ms + power on +
   200 ms off gap), so the engine merged the backlog (never more than one pending). Peak ≈ 2.4 rails cycles/s.
4. `einkctl sleep`: CRTC off 13 ms after the request (nothing queued), engine disabled, PMIC STANDBY (ENABLE
   0x20, PG 0x00). `einkctl resume` + one key: the enabling commit carried the key as one full GC16 (29
   frames) → one flash with the character. ✔
5. einkd stopped: plane off, rails off, last image stays.

Findings:
- **Touch does not probe on mainline** (`edt_ft5x06 0-0038: touchscreen probe failed`) on every boot since
  M4-3a, including E2a/E2b; it worked in M3e and M4-1-1. No touch-related DT or config change in between
  (git diff 150a907..bae3aa8). Cause unknown (guess: the controller's supply or sleep state as V1 leaves it at
  reboot). The soft-key zone and on-screen typing are therefore not yet tried on the device.
  Analysis 2026-12-08 (read-only): the probe fails in `edt_ft5x06_ts_identify`, the first I2C read after the
  reset pulse (GPIO90 low, high, 300 ms): the controller does not answer. Good boot M4-1-1 (15:20), first bad
  M4-3a (16:53); the LK patch (12:23) and all V1 changes are outside that window; no mainline change in it
  touches i2c0, GPIO0/90 or PMIC LDOs. Supply: the stock overlay names vldo28 as `vtouch-supply` (on the generic
  MTK `touch` node, not on `focaltech@38`), but on V1 vldo28 is **disabled** while touch works; vio28 (2.8 V)
  is on under both kernels, and mainline disables no regulator (`regulator_ignore_unused`). So a missing rail
  is unlikely (strong evidence against). Open: controller state the reset does not clear, reset timing, or a
  warm-reboot effect. Next: on mainline read 0x38 (chip id 0xa3) on i2c0 with b6i2cget, GPIO0/90 levels,
  rebind the driver (second reset + identify); if still silent, a cold power-on into slot A.
- **No clean after DU updates on mainline:** with `auto_clean` einkd relies on the stock driver's `clean_a2`;
  einkd's own clean runs only for `clean_every`. The E3 plan's statement "already implemented" was wrong.
  **Fixed (host, not yet on the panel):** on the KMS backend (`self_clean`), with `auto_clean` on, einkd sends
  one **GL16** over the area drawn in Fast/Extreme since the last clean once nothing was sent for 400 ms
  (Bigme's hwc clean delay); not while asleep or going to sleep, skipped when a GC16 covered the area. GL16
  instead of GC16: true greys back without flashing a white background at every typing pause (the stock
  clean's waveform is unknown).
- **Drain not exercised through einkd:** einkd waits 1.2 s after its last flush before switching off, so the
  kernel had nothing queued; covered by the static test only (a b6e2 step can force it).

## E3a-2 trial (2026-12-08, image c5f70338…, `work/device/e3a2/`)

**Auto clean (einkd GL16 after 400 ms idle) verified on the panel:** typing via einkterm's FIFO, 66 DU updates
and 5 cleans (one after each typing pause and after each command output), all `ok`, PMIC clean. The owner: "Line was
redrawn without a black flash. Text looks very crisp after the redrawing." Open (owner): on V1 the stock clean
made nicely drawn Quick Settings text (colour/sharpness) look worse; revisit the cleaning on both kernels later.

**Touch diagnostics** (mainline): the controller NACKs every read at 0x38 (chip id 0xa3, 0xa6, 0xa8, 0x00); a scan
of i2c0 (0x03–0x77 without 0x62/0x68) finds **no device at all**; reset GPIO90 output high (released), INT GPIO0
input high (idle); re-binding the driver (second 5 ms reset + 300 ms) fails the same way. LDO states (VIO18/VIO28
on, VLDO28/VFE28/VIBR/… off) equal M3, when touch worked.
V1 (stock, same evening): touch works; the stock driver gets **dummy** regulators (`vdd`, `vcc_i2c`), resets
with 200 ms and reads chip id **0x5452 (FT5452)**; vldo28 is disabled there too. So the controller is powered by
a rail nobody switches in software (or switched before Linux). GPIO72 (ICN6211 switch) as the cause is refuted:
in the good boot M4-1-1 it was also low at 0.69 s. Stock pin rows: GPIO0 `0001001111` (input, pull-up),
GPIO72 `0111010110` (out high), GPIO90 `0111000100` (out high).
i2c0 pins: GPIO82/83 (SDA0/SCL0) mode 1 on both kernels; stock adds SMT, IES and pull-up, mainline reads SMT 0 /
IES 0 / no pull. Not the cause on its own (strong evidence): SDA1 (GPIO81) of the working display bus reads the
same on mainline, and stock sets the same pulls there.
Remaining candidates (guess): a controller latch-up that only a
power cycle clears (test: cold power-on into slot A), or a rail switched by LK/another GPIO. Next: a cold power-on into
slot A (needs the power button; separate approval); if touch works then, the controller latches up across the
V1 → mainline warm reboot and the fix is a reset/power sequence or a later probe.

## Touch on mainline: cause found (2026-12-08, `work/device/touchdiag/`, `work/device/e3a2/`)

- Cold power-on into slot A (image c5f70338): touch fails the same way → no warm-reboot latch-up.
- Diagnostic image c4087c63 (TPS65185 node `status = "disabled"`, not committed): touch still fails → the PMIC
  driver and its GPIOs are not the cause.
- Correction: the "good M4-1-1" evidence was a ramoops console of an earlier boot (kernel #17 built 11:20, booted
  12:44 for the VCOM read). The last proven touch boot is before M4-1, which added the GPIO72 fixed regulator
  (no `regulator-boot-on`: driven low at registration). The earlier "GPIO72 refuted" note relied on that log.
- **Proof (certain):** in the diagnostic boot GPIO72 read `out low`; einkd's modeset enabled the bridge supply
  (GPIO72 → high; the engine refused the update itself, no PMIC node → no temperature, rails impossible); then
  `bind` of edt_ft5x06 succeeded: `input: generic ft5x06 (86)`. **GPIO72 powers the touch controller.** Stock
  keeps GPIO72 high permanently (V1 `mt_gpio` 072 `0111010110`).
- Fix (DT, image 338403b7…): the GPIO72 regulator is `regulator-boot-on` + `regulator-always-on` (as stock),
  and the touch node names it as `vcc-supply`. Static check in `test_mtk_eink.py`.

## E3a-3 trial (2026-12-08, image 338403b7…, commit c075c28, `work/device/e3a3/`) — E3a complete

Touch probes at boot (`generic ft5x06 (86)` at 0.67 s, GPIO72 high). einkd: KMS backend, soft-key zone on.
The owner, all as expected: INIT → white; einkterm; `echo hi` + Enter typed **on the on-screen keyboard**; soft key 3
(middle) brought `echo hi` back (zone → KEY_BACK → Up); GL16 auto clean after the pauses ("more redraws than on V1,
as expected"). `einkctl sleep`: display off after 17 ms, rails down (ENABLE 0x20, PG 0x00), GPIO72 stays high;
the owner tapped keys repeatedly while asleep: touch IRQs 410 → 1515, no update, nothing on the panel. `einkctl
resume` + one key: one full GC16 with the character, then the GL16 redraw. 22 updates, all `ok`, PMIC INT1
0x00 / INT2 0x00–0x01, no kernel warnings.

**E3a done.** Open from E3a: drain on CRTC disable not exercised on the device (einkd never has a queued update
at sleep; a b6e2 step can force it); typing latency (~0.43 s per update with the 200 ms off gap → E4); the owner:
cleaning quality to revisit on both kernels (V1 Quick Settings text looked worse after the stock clean).

## E3b trial (2026-12-08, boot_a dcd16311…, p42 root 8cfb15ba…, `work/device/e3b/`)

The mainline init switched to the Alpine root on p42 at 10.7 s (`mainroot: switching to /dev/mmcblk0p42`);
`b6-resize` grew it to 11.8 GiB on first boot; OpenRC started einkd, einkterm, b6-launcher, b6-overlay,
b6-statusbar, b6net, b6-time, dropbear. The watchdog pinger from the initramfs kept running (watchdog active).
SSH over b6net (`tools/b6net.py --serial …-if02`) works; clock synced from the host.
The owner: launcher and status bar shown, Settings opened, KOReader opened; book copied from V1's `/root/Books`
(p50 mounted read-only `noload`, then unmounted): text looks good, nothing cut off. Page turns run as a full-
screen DU, then ~0.9 s later einkd's GL16 auto clean: "first change is relatively quick, but looks a bit harsh,
after the cleanup it looks perfect". 47 updates, all `ok`, PMIC INT1 0x00 / INT2 0x01, no KOReader errors.
Option (not done): a KOReader policy that sends page turns directly as GL16 (one update, no harsh step).
Gaps as planned: no battery %, WiFi, frontlight, power key; MTP not set up.

## E4 design (2026-12-08): chain queued updates, rails on only while driving

Baseline (E3b, debugfs `last`, small GL16): generation 13 ms, 29 frames streamed 352 ms, power on PG after 9 polls
(~25-30 ms incl. temperature and register writes), and every back-to-back update waits up to OFF_MIN_MS 200 ms.
The owner (2026-12-08): good in all modes, safe, as fast and accurate as each mode allows.

| Item | Design |
|---|---|
| Frame sets | two (`frames[2][64]`, lazily allocated, 1.41 MB per frame; device 3.9 GB) |
| Preparation | prep thread `b6eink-prep`: while the worker streams update A, a commit arriving is taken (mode, temperature read with the rails on, range, index: `last` = its target) and generated into the other set by the 3 generation threads; one generation caller at a time (A's frames are complete before streaming) |
| Chain | at the end of A's stream (idle frame latched and scanned once): B ready within CHAIN_WAIT_MS 12 ms (between the passes of one stock job: PASS_WAIT_MS 25 ms ≈ 2 frame periods, 2026-12-13; the pass index is computed in 6 bands by 5 kthreads + the caller as in stock), A ok, chain < CHAIN_MAX 32 (2026-12-13: a Video job alone has 8 passes; each link still re-arms the window through the PMIC checks), not draining → `b6_epd_power_extend(window B)`; otherwise rails off as before and B gets a fresh power on (OFF_MIN_MS, H5 temperature rule) |
| Not chained | first INIT (panel unknown), any unknown area, CRTC disable (drain: B still shown after a fresh power on) |
| PMIC extend | only while on and not tripped, PG read good over I2C, time since power on + window <= ON_MAX_MS 10 s; window timer restarted from now (hard limit per window 2 s unchanged); no register writes, no GPIO |
| A fails | rails off; B requeued, its area unknown (next update over it GC16) |
| Rails on without drive | ~1-2 frame periods between chained updates (stock: 2 ms after each update); never a time-based linger |
| Mode accuracy | unchanged: each update keeps its own waveform, range and index; only the power cycle between them is removed |

Report (`b6eink/last`): `chain` (0 = fresh power on, k = k-th chained update), `on_us` (power on time); dmesg
marks chained updates. Static tests: `test_mtk_eink.py` (chain conditions, order, requeue, drain), 
`test_b6_epd_pmic.py` (extend checks). Trial plan: typing in einkterm and KOReader page turns with the owner
watching; `dmesg | grep b6eink` for chained updates, `underruns 0`, PMIC INT1/INT2 clean; sleep right after typing
(drain).

## E4 trial (2026-12-09, boot_a 2ded8b60…, kernel #41, `work/device/e4/`) — passed

Typing in einkterm and KOReader page turns (owner: "maybe a bit better, text itself looks good"; KOReader
unchanged: quick DU + clean). 120 updates, **71 chained** (no power cycle), 49 power ons, 0 failures, 0 underruns,
intervals 12.126–12.135 ms, PMIC INT1 0x00 / INT2 0x01, no window trip, no extend refusal. Power on 35.8 ms
(`on_us`, PG after 9 polls). Full-screen GL16 generation 107 ms (3 threads). Sleep (`einkctl sleep`): sleep screen
GC16, CRTC disabled, rails off; resume: full GC16; KOReader intact afterwards (the owner did not watch the transition).
Not exercised: a chain cap of 8, an extend refusal, requeue after a failed update (static tests only).

## Open questions

- GPIO levels between a reset and LK's power-down (~5 s incl. preloader) are unknown; LK's power-down bounds the
  exposure after any reset (F2). The kernel timer and notifiers (requirement 2, 3) stay mandatory.
- Is the TPS65185 PG pin wired to a SoC GPIO (the "tps65185int" states on GPIO25 suggest a pin used by the
  vendor driver, but as output)?
- Which MT6765 display blocks (OVL needed or RDMA-only as stock decoupled mode) and their register layout
  versus mt6768/mt8183 in mainline.

## Rails with the output off (found and fixed 2026-12-18)

Until kernel #163 the engine finished pending updates in the CRTC disable, after the DRM helper had already
switched off the panel bridge, the ICN6211 and the DSI: the TPS65185 rails were on for up to one update per
pending job (0.4–1.3 s at a sleep with a queued sleep screen) while the panel got no defined data. No damage
seen; the visible effect was a half-drawn or partly negative image. Now the queue is finished before the output
goes off and the disable path only powers off (`docs/eink-engine.md` "Display off"; static check in
`tools/tests/test_mtk_eink.py`: no `eink_update` / `eink_stream` in `eink_disable`).
