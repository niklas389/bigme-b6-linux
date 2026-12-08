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
| F2 | LK skips the panel on `boot_reason(4)` boots (4 of 10 stored logs: software reboot / watchdog bypass). After a reset that happens **while the rails are on**, nothing in LK powers them down. | certain (log); consequence strong evidence |
| F3 | LK's register dump after power on: VCOM1/VCOM2 = 0x1c/0x01 → 0x11c × 10 mV = **2.84 V (−2840 mV)** = `vcom` partition; REVID 0x66; PG 0xfa; ENABLE reads 0x3f after writing 0xaf (ACTIVE bit self-clears). | certain |
| F4 | Control pins (overlay pin states, pinmux = GPIO << 8): **GPIO19 PWRUP**, **GPIO45 WAKEUP**, **GPIO43 VCOM_CTRL**, GPIO25 ("tps65185int" states, output). Stock idle: GPIO19 out low, GPIO45 out **high** (chip awake in STANDBY, temperature read every 10 s), GPIO43 out low, GPIO25 in mode 3 (not GPIO; the int states are unused at idle). GPIO20 = frontlight enable (LM3630A), next to PWRUP. | certain |
| F5 | Mainline so far: i2c1 (ICN6211, TPS65185, SYV776A) not described; no node references GPIO19/25/43/45; the overlay's TPS65185 pin states land on the real `pio` but are unreferenced (never applied); pinctrl-paris and EINT init do not change GPIO outputs. Mainline boots therefore leave the panel power exactly as LK left it (STANDBY). | strong evidence (code + DT); pin levels under mainline not yet read |
| F6 | Mainline has **no MT6765 display support** (no mmsys routing, no OVL/RDMA/DSI/MIPI-TX compatibles); only the `mm` clock driver. | certain |
| F7 | `chipone,icn6211` supports I²C configuration but computes its registers from the mode; the stock board uses a fixed table (`docs/eink-driver.md`, 432 × 1089, PLL, 0x5c/0x56/0x6b/0x69/0x10/0x11/0xb6/0x51/0x09 values). Equality is not given. | certain (code); mismatch strong evidence |
| F8 | Upstream `regulator/tps65185.c`: writes only VCOM2 bit 0 and VCOM1 (never PROG = EEPROM); probe sets WAKEUP high, PWRUP low, VCOM_CTRL low (= stock idle), enables the TMST interrupt; power on via PWRUP pin or ACTIVE bit, power off via STANDBY bit; **requires a `pwr-good` GPIO** (stock polls the PG register over I²C; whether PG reaches a SoC pin is unknown). A VCOM voltage constraint in DT makes the regulator core write VCOM at boot. | certain (code) |
| F9 | Unused-regulator cleanup would switch V3P3 (ENABLE bit 5, on after LK) off unless claimed or `regulator_ignore_unused` (set on our command line). | certain |

## Safety requirements for every M4 step

1. **Rails only with a running, verified scanout.** Stock order: rails on → PG → VCOM_CTRL high → scanout;
   after the last waveform frame one idle frame (all zero) → scanout stop → VCOM_CTRL low → STANDBY.
2. **Kernel-enforced on-time limit.** The rails may not stay on longer than the longest update (GC16: 29 frames
   ≈ 0.35 s at 85 Hz); a timer in the kernel forces STANDBY (cap ~2 s), independent of user space.
3. **Fail-safe on panic, reboot, shutdown, watchdog.** Notifiers that set VCOM_CTRL low and WAKEUP low (GPIO
   only, safe in panic context; WAKEUP low = SLEEP, the chip sequences all rails down). F2 means LK will not
   clean up after a reset; until the GPIO reset defaults are known, the watchdog path stays a software duty.
4. **VCOM is never written.** No constraints on the `vcom` regulator; before the first power on read VCOM1/2 and
   refuse to continue unless they equal 0x1c/0x01 (−2840 mV). PROG is never set.
5. **Frames only from the verified generator model** (`tools/eink_frames.py`, byte-exact against four stock
   captures); same control-line template and DT timing (432 × 1089, 85 Hz). Every new frame path is first
   checked with the rails off (scanout dump compared to the generator).
6. **ICN6211 register set equal to the stock table** (patch or verify by read-back) before any rails-on step.
7. **Temperature** from the TPS65185 NTC / battery as stock (min, clamp 1..48 °C); no update outside 0..50 °C.
8. **Bus discipline**: i2c1 gets the ICN6211 first; the TPS65185 node only in the step that may power the panel;
   `b6i2cget` keeps refusing 0x68/0x62 and the display bus. SYV776A (0x62) is not handled: if the TPS65185 does
   not answer at 0x68, stop.
9. Every rails-on step is a separate trial with Niklas watching the panel, an escape (power key long press =
   hardware reset) and the expected result stated beforehand.

## Proposed M4 sequence

| Step | Content | Rails |
|---|---|---|
| M4-0 | Read-only: pin levels of GPIO19/25/43/45 under mainline (pinctrl debugfs) after a reboot from V1 and after a cold boot; tells whether GPIO state survives reset + LK (input to requirement 3) | off, untouched |
| M4-1 | MT6765 display path in mainline: mmsys routes, RDMA0 → DSI0, MIPI-TX PHY, clocks (port from mt6768/mt8183 + stock DT/disassembly); ICN6211 on i2c1 with the stock table; 432 × 1089 @ 85 Hz all-zero frames (= idle frame: no control lines) | off (no TPS65185 node) |
| M4-2 | Frames with the control-line template and zero drive data; verify the scanout buffer against the generator | off |
| M4-3 | TPS65185 probe without enabling anything: REVID, VCOM check, temperature; PG wiring resolved (GPIO or a patch that polls PG over I²C) | off |
| M4-4 | First rails-on update: one small DU area with the kernel timer, notifiers and idle frame; Niklas watches | on ≤ 0.2 s |
| M4-5 | Full GC16, then the update interface for einkd (frames from user space or in-kernel generator: decide after M4-4) | on per update |

## Open questions

- GPIO reset defaults of GPIO45/43/19 after a watchdog or software reset (M4-0 answers part of it).
- Is the TPS65185 PG pin wired to a SoC GPIO (the "tps65185int" states on GPIO25 suggest a pin used by the
  vendor driver, but as output)?
- Which MT6765 display blocks (OVL needed or RDMA-only as stock decoupled mode) and their register layout
  versus mt6768/mt8183 in mainline.
