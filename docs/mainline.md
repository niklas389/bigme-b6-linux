# Mainline Linux on the B6 (path C)

Decision (owner, 2026-12-08): path C, a recent kernel.org kernel instead of the EOL 4.19 vendor kernel.
Base: **latest kernel.org stable** (7.3.8 at the start, 7.4 since 2026-12-22) + our own MT6765/B6 device tree + only the patches we need.
No UART: early bring-up works through ramoops and the automatic slot fallback (below). Slot A is the test slot,
slot B keeps the working V1 system.

## Upstream state for MT6765 (Linux 7.3.8, checked 2026-12-08)

| Area | Upstream | For the B6 |
|---|---|---|
| SoC device tree | **none** (no `mt6765*.dts*`) | own `mainline/dts/mt6765.dtsi`, values from the stock DT |
| Clocks, pinctrl, PMIC wrapper, timer, sysirq, UART, SPI, auxadc, CQDMA | MT6765 drivers/compatibles exist | usable |
| eMMC (`mtk-sd`), I²C (`i2c-mt65xx`), watchdog, power domains, DSI | compatibles for sibling SoCs (mostly MT8183, same IP generation) | eMMC works with `mediatek,mt8183-mmc` (M2); others: try sibling compatibles |
| USB device | `musb` MediaTek glue (`mediatek,mtk-musb`) + `mediatek,generic-tphy-v1` | works (M2, PIO only) |
| MT6357 PMIC | mfd core, regulators, keys, RTC | usable (M3) |
| Touch (FT5x46), frontlight (LM3630A), charger (MT6370), DSI bridge (ICN6211) | `edt-ft5x06`, `lm3630a_bl`, `mt6370-charger`, `chipone-icn6211` | M3/M4 |
| TPS65185, e-ink engine | none | own work: `docs/eink-driver.md` spec + `tools/eink_frames.py` reference (byte-exact vs. stock) |
| Suspend, fuel gauge, WiFi (connsys) | none | long-term gaps (`docs/porting-options.md`) |

## Milestones

| | Goal | Proves |
|---|---|---|
| M0 | build: Image + DTB + initramfs as a slot-A boot image (`mainline/build.sh`) | toolchain, LK image format |
| M1 | kernel boots, logs what it found to ramoops, reboots; log read back from slot B | LK handoff (load address, DTB + overlay, cmdline), memory, CPUs, GIC, timer, watchdog |
| M2 | eMMC + USB serial shell (our initramfs tools) | storage, USB gadget, interactive debugging without reflashing |
| M3 | PMIC, power key, touch + soft keys, frontlight, charger status | input and power basics |
| M4 | DSI → ICN6211 → e-ink engine (+ TPS65185 driver) | panel; **panel-safety review before the first power-on** |

## Boot facts that shape the images (certain unless marked)

- LK boots `boot_x` (Android header v2): kernel = gzip Image loaded at 0x40080000, DTB from the image's DTB
  section, cmdline from the header (LK needs `bootopt=64S3,32N2,64N2` for a 64-bit kernel), AVB hash footer
  required (`tools/avb_footer.sh`, test key accepted on the unlocked device).
- 0x40080000 is not 2 MiB aligned; mainline arm64 takes the low 21 bits of its virtual offset from the physical
  load address (`arch/arm64/kernel/pi/map_kernel.c`), so the misaligned load works with `RANDOMIZE_BASE`
  (strong evidence; M1 checks it).
- LK replaces `/memory`, adds its `mblock-*` carve-outs under `/reserved-memory` and appends to the command line,
  including `ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 ramoops.console_size=0x40000
  ramoops.pmsg_size=0x10000` (live stock boot). A mainline kernel with `PSTORE_RAM` + `PSTORE_CONSOLE` uses the
  same region; the stock kernel of slot B shows it as `/sys/fs/pstore/console-ramoops-0` after the next boot
  (same record format; strong evidence).
- LK applies the stock `dtbo_a` overlay to any DTB it boots: 282 fragments on 55 labels. Our DTB is built with
  `dtc -@`; `/chosen` is real, the other 54 labels are empty nodes under `/dtbo-sink` (nothing binds to them).
  Unknown: what LK does when an overlay does not apply (avoided rather than tested).
- Trial boot: LK decrements `tries_remaining` of a slot not marked successful on every boot and falls back to
  the other slot at 0 (`docs/bootloader.md`). `b6slot set-active -t 1 _a` = exactly one boot of slot A; any
  outcome (panic → reboot, hang → long power press, LK failure) ends in slot B, which marks itself successful.
- dm-verity loop: LK re-arms it only on a watchdog **timeout** (boot reason 4) (`docs/boot-flow.md`). Mainline
  reboots (PSCI / `mtk_wdt` restart) are software resets (strong evidence for the rule, guess for the reset
  type). The test kernel includes `mtk_wdt` with `WATCHDOG_HANDLE_BOOT_ENABLED` (pings a watchdog LK left
  running) and `panic=10`. Remaining risk: a hang with the watchdog running → loop → right-most soft key at
  power-on, or `para`+0x1000 = 1.

## LK requirements for a kernel DTB (trial boots 2026-12-08, certain)

LK edits the kernel DTB before it jumps and **asserts** (panic → watchdog reset → fallback to slot B) when:
- `/chosen` has no `bootargs` property (`app/mt_boot/bootargs.c:106`, trial 1); LK appends to it;
- the SCP node is missing (`platform_fdt_scp`, `mt_boot.c:996`, trial 2).
Missing EMI/PLL info only logs errors. Our DTB therefore carries `mainline/dts/mt6765-lk-stubs.dtsi`: the stock
nodes LK looks up (strings in `lk_a`: eink, scp, scp_dvfs, scp_infra, gpio@10005000, sleep, apmixed, kp, lk_charger,
memory-ssmr-features, radio_md_cfg, mt6370_pmu_dts), copied from the stock DT, disabled, phandle references
removed; the watchdog sits at `/toprgu@10007000` and `odm` at the root (LK looks both up by path). Trials 1 and 2
ended in a watchdog reset (boot reason 4) without re-arming the dm-verity loop.

## M1 result (2026-12-08, trial 3 and 4): reached

Linux 7.3.8 boots from slot A with LK unchanged: misaligned load at 0x40080000 works (KASLR off: no seed), all
8 CPUs (PSCI 1.0), GICv3 (640 SPIs), arch timer 13 MHz, 4 GiB RAM with LK's 28 reserved regions (incl.
`mblock-15-waveform`, `eink0..2`, `vcom`, `pstore`), ramoops from LK's cmdline parameters, `mtk-wdt` takes over
LK's running watchdog (31 s). init runs, logs, reboots; LK falls back to slot B; the log is in
`/sys/fs/pstore/console-ramoops-0` (logs: `work/device/mainline-m1-{3,4}/`). The panel keeps showing the boot
logo during the test boot (no display driver). LK overwrites the DT `model` with "MT6765".
`/dev/kmsg` is rate-limited by default (10 lines / 5 s): the image passes `printk.devkmsg=on`.

## M2 result (2026-12-08): reached

Test init (`mainline/init-test.c`): M1 report, eMMC report, then a configfs CDC ACM gadget (`1d6b:0104`,
product "B6 mainline test") with a busybox shell on `ttyGS0`; `tools/b6sh.py /dev/ttyACMx` works unchanged.
Without a USB host configuring the gadget within 120 s it reboots (back to slot B). Leave with `reboot -f`.

- **eMMC** (certain, trial M2a): `mediatek,mt8183-mmc` (has the `top` block MT6765 has at 0x11cd0000), clocks
  `msdc50_0_sel` + `ifr_msdc0`, SPI 79. Since #140: 8 bit **HS400** at 192 MHz DDR (MSDCPLL 384 MHz / 2; stock 200 MHz
  from 400 MHz); #123–#139: HS200 at 192 MHz; before: HS 52 MHz. The I/O rail is fixed 1.8 V, no vqmmc: the voltage
  switch is a no-op. HS400 needed two fixes: (1) pin drive: the pio register bases in mainline/dts/mt6765.dtsi were in
  ascending order, but pinctrl-mt6765.c indexes them rt/rr/rb/lt/lm/lb/bl, so every drive/pull field mapped to the
  wrong block (read on the device: lt+0 holds the MSDC0 drive fields at the stock bits, lb+0 the MSDC1 fields;
  only pin modes, in the correct gpio block, had been used so far); with the fix the stock HS values apply (4 on
  DAT/CLK/DSL, 3 on CMD/RSTB; LK leaves 1). (2) data strobe: DLY3 fixed at 20 as stock (`ds_dly3_hs400`, V1 log
  `DS [DLY1:13 DLY2:0 DLY3:20]`); without it no DLY1 value passed (#139: card not initialised, nothing written).
  mtk-sd tunes DLY1 at every card init and after resume (EXT_CSD reads only): 14 at boot, 13 after an SPM sleep.
  Verified #140: 7 untouched partitions (365 MiB) bit-exact against the backup, 1 GiB write/read-back equal, 0 eMMC
  errors; direct reads 198–210 MB/s (HS200 147 MB/s), direct writes 171 MB/s (`work/device/emmc-hs400-ml140.txt`).
  `vmmc` = fixed-regulator stand-in for the PMIC rail LK left on. All 50 GPT partitions, boot0/1, RPMB; `p50`
  (Alpine) mounts read-only (`noload`). Upstream's mt6765.dtsi pio order not checked yet (possible upstream bug).
- **USB** (certain, trial M2b-2): MUSB at 0x11200000 (SPI 73), clocks `ifr_icusb`, `usb_top_sel`, `univpll3_d4`
  (mapped from the stock clock enable counts). Needs `MUSB_PIO_ONLY` (or Inventra DMA, untested): without a DMA
  backend `musb_init_controller` fails with -ENODEV (trial M2b-1). Enumerates high-speed.
- **USB PHY** (strong evidence): tphy v1 port bank at 0x11cc0800. The stock `usb_phy_poweron` (disassembled from
  the stock Image via `/proc/kallsyms`) writes base+0x818/0x820/0x868/0x86c = ACR6/ACR4/DTM0/DTM1 with the same bits
  as mainline's u2 power-on, plus ACR6[31:30] = 1 (= `mediatek,pre-emphasis`). No force-device-mode bit (unlike
  MT6735). The shared frequency-meter bank is not described: its offset is unverified, and with `mediatek,eye-src`
  set the slew-rate calibration never touches it. Tuning = stock live values (debugfs `usb20_phy`): eye-src 5,
  eye-vrt 4, eye-term 4.
- Command line adds `clk_ignore_unused pd_ignore_unused`: clocks/domains LK left on stay on (display path, e-ink).
- Logs: `work/device/mainline-m2a-1/`, `mainline-m2b-{1,2}/`.

Next (M3): MT6357 PMIC via pwrap (regulators described with the stock voltages and `regulator-always-on` where LK
leaves rails on; no regulator may be switched off before its consumer is known), power key, touch, soft keys,
frontlight, charger status. Before that: a persistent workflow (init that mounts `p50` and switches root, so the
shell has the Alpine tools) is worth more than further reports.

## M3 progress (2026-12-08)

- **Shell in Alpine**: the test init chroots the USB shell into `p50`, mounted read-only (`noload`); V1 state is
  never written. Alpine has `strace`, not `i2c-tools`/`evtest`/`python3`.
- **pinctrl/EINT** (certain): register bases in the stock order + EINT block 0x1000b000 (SPI 171). The stock
  overlay targets `pio` with pin-state children only (incl. TPS65185/VCOM states); none is referenced, pio has
  no `pinctrl-0`: nothing applied.
- **PMIC** (certain): pwrap probes after `mainline/patches/0001` (reset optional: only `pwrap_init` uses it,
  skipped because LK initialized the wrapper). The PMIC interrupt is EINT 144, which has no GPIO; mainline's EINT
  code wants one: `mainline/patches/0002`. MT6357 core, RTC, `mtk-pmic-keys` (stock long-press settings: mode 1,
  debounce 0 = hardware long-press reset stays enabled) work.
- **Regulators**: registered without constraints (no `regulators` node) = read-only view; the core never
  switches or sets them; `regulator_ignore_unused` on top. On at boot (LK): VEMC 3.0 V (eMMC; the fixed
  stand-in matches), VCORE, VPROC, VMODEM, VSRAM_*, VIO18, VIO28, VUSB33, VXO22, VS1, VAUX18, VAUD28. VDRAM reads
  "disabled" (hardware-controlled; never touch). `work/device/mainline-m3a-1/regulators-mainline.txt`.
- **RTC year base** (certain, M3d-1): the stock kernel and LK store YEA = year - 1968 (2026 = 58). Upstream
  `rtc-mt6397` reads YEA as years since 1900 and windows 0..67 to 2028..2095 (128-year offset in seconds), hence
  2086-12-07 for 2026-12-08 (reproduced exactly). `mainline/patches/0003` adds `mediatek,year-base = <1968>`
  (constant offset, range 1968..2095, time and alarm). Verified: mainline time = stock time = host UTC, alarm
  2026-05-13 15:50:15 on both. **Write verified (M3f-1)**: `hwclock -w -u` on mainline at 10:18:41 UTC, V1 read
  10:19:38 one reboot later (host 10:19:39); alarm untouched. `RTC_SYSTOHC` back to the defconfig value.
- **Sound off**: defconfig's MediaTek sound drivers select the MT6357/MT6358 codecs, which program PMIC
  registers.
- **I²C** (live stock map, certain): i2c0 0x11007000 touch 0x38; i2c1 0x11008000 ICN6211, **TPS65185**, SYV776A;
  i2c2 0x11009000 LM3630A 0x36, sensors, cameras; i2c3 0x1100f000 RT9465 charger; i2c5 0x11016000 MT6370 0x34,
  Type-C. Register layout v2 = `mediatek,mt8183-i2c` (stock dump strings LTIMING/DMA_FSM_DEBUG/MCU_INTR; strong
  evidence, confirmed on i2c0 and i2c2). **i2c1 is not described** (no controller, no traffic near the EPD PMIC).
- **`clock-div` = 1** (certain, trials M3c-1..4): the stock value 5 means something else to mainline (it divides
  the source rate it calculates with, then programs its own internal divider): the bus ran ~5x too fast; touch
  reads NACKed 39/40 or returned wrong data. With 1: 40/40 on i2c0 and i2c2. The stock driver logs its bus setup
  at probe (`[I2C]id:N,freq,div,ch_offset,offset_dma,offset_ccu`); stock i2c0 runs push-pull (IO_CONFIG 0).
- **i2c2 shared channel** (certain, M3c-7): the controller is shared with the camera CCU (stock `ch_offset_default`
  0x100, `ch_offset_ccu` 0x200). Mainline: register base 0x11009100 (= base + ch_offset), DMA channel
  0x11000180 (stock `offset_dma` 0 per the probe log). 0x11000200 and 0x11000280 left the transfer hanging (START
  set, no interrupt). Stock `MCU_INTR` = 1 needs no handling (tested without: M3c-8). Same clock gates as i2c0
  (stock clk ftrace: ifr_i2c_ap, ifr_ap_dma, i2c_ck/i2c_sel/univpll3_d2).
- **Frontlight** (M3c-7/8): `lm3630a_bl` probes; `/sys/class/backlight/frontlight-cold` (bank A) and
  `frontlight-warm` (bank B), 0..255, start at 0. Registers after init: CTRL 0xc6, CONFIG 0x18, BOOST 0x38 (stock
  0x78: differs in bit 6, by the datasheet the over-voltage select; to check), BRT 0/0, I_A/I_B 0x1f (= stock),
  FILTER 0x03. Boost now the stock 0x78 (`mainline/patches/0005`, `ti,boost-ctrl`). **Verified visually (M3e-1,
  the owner)**: cold 64/128/255 dim → brighter → very bright, warm the same, both at 128 a mix: bank A = cold,
  bank B = warm (certain), full range works.
- `b6i2cget` (`initramfs/b6i2cget.c`, in the mainline initramfs at `/run/b6bin` in the chroot): read-only SMBus
  byte dump; refuses 0x68/0x62 and any bus whose controller is 0x11008000 (display bus) or cannot be resolved.
- The stock overlay targets `i2cN` with its own clients (e.g. `focaltech,fts` at 0x38, merged before ours):
  real controllers are labelled `i2c_apN`, the `i2cN` labels stay on sink nodes, bus settings copied (i2c0:
  400 kHz, push-pull).
- **Touch**: FT5x46 = `focaltech,ft5426` (edt-ft5x06), EINT 0 / GPIO0 level low, reset GPIO90; touch area
  1072 x 1520, the five soft keys below the display (y >= 1448) arrive as touches. **Verified (M3e, the owner
  tapping in a known order)**: raw axes are reversed (`touchscreen-inverted-x/y`); afterwards corners TL (106,57),
  TR (1008,85), BL (87,1398), BR (996,1411); soft keys at y 1498..1519, x centres 160 / 352 / 562 / 739 / 970
  left to right. Soft-key keycodes are left to userspace (einkd); stock maps 0x8B, 0x66, 0x9E, 0x72, 0x73 (order
  along the row: guess).
- **Power key** (M3e): upstream `mtk-pmic-keys` handles MT6357 without the release interrupt; here the press IRQ
  fires on press only, so the key stayed "down". `mainline/patches/0004` enables `powerkey_r`/`homekey_r` (same
  register layout as MT6358): press and release arrive (short press 0.26 s). Long press not tested (hardware reset).
- Frontlight switched on for the first time (cold 30, then warm 30, each a few seconds) as the recording signal.

## M4 display

Panel-safety review, requirements and step plan: `docs/m4-display-safety.md`.

## Charger plan (analysis 2026-12-08, not run)

Chip: DEV_INFO 0xf4 = vendor ID 0xF = **MT6371** (mainline `mt6370` MFD handles it like MT6370; certain from the
register, mainline table). PMU at i2c5 0x34, Type-C at 0x4e; interrupt GPIO3 / EINT 3 (stock `mt6370,intr_gpio`).
Stock registers read on V1 (`work/device/mainline-m3e-0/stock-mt6370-regs.txt`, read-only, config registers only)
against what mainline writes at probe:

| Field (reg) | Stock running | Stock DT | Mainline probe |
|---|---|---|---|
| ICHG (0x17) | 500 mA | 2 A | **writes 900 mA** ("ICHG/IEOC workaround") |
| IAICR input limit (0x13) | 500 mA, AICR on | 500 mA | untouched |
| VOREG charge voltage (0x14) | 4.40 V | cv 4.35 V | untouched |
| VMIVR (0x16) | 4.4 V | 4.4 V | untouched |
| IPREC / IEOC (0x18/0x19) | 150 / 150 mA | ieoc 150 mA | untouched |
| IINLMTSEL, ILIM_EN, USBCHGEN | 2, 0, 0 | | writes the same values |

- Since #195 (2026-12-21) the fuel gauge driver sets VOREG 4.40 V and IEOC 150 mA as stock and applies the stock
  charging temperature window (`docs/battery-gauge.md` "Stock charging profile").
- 900 mA is inside the stock configuration (2 A) and ~0.3 C for the 2946 mAh cell; the 500 mA input limit stays.
  Acceptable (strong evidence; the vendor charging algorithm, JEITA/temperature steps, is not replicated).
- **Not enabled**: `REGULATOR_MT6370` (the `mt6370-regulator` cell has no compatible and is always created; it
  would register the display-bias DSV rails), `BACKLIGHT_MT6370`, `LEDS_MT6370_*`, `TYPEC_TCPCI_MT6370` (would
  take over CC/VBUS handling of our only access port).
- Config: `MFD_MT6370`, `MT6370_ADC` (charger io-channels), `CHARGER_MT6370`; DT: `pmic@34` on i2c5 with
  `adc` and `charger` children only, interrupt `<&pio 3 IRQ_TYPE_LEVEL_LOW>`.
- Risks: on attach the driver runs BC1.2 detection (USBCHGEN=1), which briefly takes over D+/D- and may drop
  the USB shell (guess; the init's 120 s fallback covers a lost gadget). The RT9465 slave charger (i2c3) has no
  mainline driver and stays as LK left it. If the stock driver armed the charger watchdog, the registers fall back
  to hardware defaults without a kick (guess; safe direction).
- Separate step with the owner's approval; first trial with the charger cable as only power source change, values
  read back via `power_supply` sysfs.

### Charger result (M3e-1, 2026-12-08)

- `mt6370` MFD (MT6371), ADC and charger probe; interrupt EINT 11 level low works (attach event at boot).
  `power_supply/mt6370-charger`: USB online, Charging/Fast, 900 mA, 4.35 V, input limit 500 mA, precharge
  150 mA, termination 250 mA. Charging continued under mainline (status "Charging").
- Registers after LK + mainline probe vs. stock running (`work/device/mainline-m3e-1/charger.txt`): VOREG 4.35 V
  (stock 4.40 V; stock DT cv 4.35 V), ICHG 900 mA (stock 500 mA), IEOC 250 mA (stock 150 mA; not written by
  mainline: LK value), CHG_CTRL2 0x0b vs 0x1b: bit 4 = **charge termination enable** (certain: the stock
  `mt6370_enable_te` updates register 0x12 mask 0x10). Off after LK; `mainline/patches/0006` +
  `mediatek,charge-termination-enable` set it: M3f-1 reads 0x1b, status "Full" on the nearly full battery. CV-limited either way; the vendor charging
  algorithm (JEITA, temperature steps, termination handling) is not replicated.
- Mainline bus numbering: i2c0 = 0, i2c2 = 1, i2c5 = 2 (`b6i2cget 2 0x34 ...`).

## Kernel version update: 7.3.8 → 7.4 (2026-12-22, #220/#221, certain)

Procedure (done by hand; the model for the later automated build):

1. Source: `linux-X.tar.xz` from cdn.kernel.org, SHA-256 from `sha256sums.asc`, unpacked to
   `work/src/mainline/linux-X` (keep the tarball outside the `linux-*` name pattern, `work/src/mainline/dl/`:
   the self-tests take the last `linux-*` entry as the tree).
2. Dry run of every patch (`patch -p1 -N -f --dry-run`). 7.4: 31 of 33 applied, 4 of them with fuzz
   (0003 rtc, 0013 Kconfig part, 0018 watchdog, 0025 nvmem Makefile, 0015 `mtk_dsi.c`; each hunk read: all in the
   right place). Rejects: 0013 (`drivers/misc/Makefile`: a new last line upstream) and 0014 (upstream now
   calls `mtk_wdt_start()` for a watchdog the boot loader left enabled; our start-at-boot branch re-added
   behind it).
3. The six patches rewritten against 7.4 (before/after copies of each file per patch); check: all 33 apply to
   a fresh tree without fuzz and give the same files as the working tree. `work/src/mainline/pristine` (for
   `tools/patch_regen.py`) refreshed from the tarball.
4. `KVER` in `mainline/build.sh`, tree path in `tools/patch_regen.py` and `test_mt76_mt6765.py`.
5. Build: own drivers compile unchanged, no warnings. Boot log compared with the 7.3.8 boot before it: same
   error lines, one new warning (`system_wq` is deprecated: `mtk_eink.c` now uses `system_percpu_wq`, #221).
   uname now shows `PREEMPT_DYNAMIC` (full preemption as before).
6. Reader (trial boot, fallback slot kept on the old kernel until the checks passed): system "running", SPM
   firmware, cpufreq, EEM, thermal, HS400, WiFi, sleep screen GC16, one deep system sleep (`rtcwake -m mem`,
   b6pm count 1 failed 0) with WiFi back, wake update. Not checked on 7.4: MTP, long sleeps, the gauge across a
   charge, the cover sensor. Last 7.3.8 image: `work/mainline/b6-mainline-7.3.8-219.img`.

## Kernel updates: automation (plan, the owner 2026-12-12, not built)

Goal: kernel updates without manual flashing, for the later Debian base system (V1 and Alpine unchanged).
- **CI** (GitHub Actions on the repo; Forgejo Actions works the same way): on a tag, build `mainline/build.sh`
  in a container (kernel.org tarball checked by sha256, cross toolchain), run `tools/tests/`, publish a
  `linux-image-b6` `.deb` (Image.gz, DTB, modules if any) + the boot image as release artifacts / apt repository.
- **Signing:** the AVB test key must not sit in CI in plain form: either a CI secret, or the device signs
  (`tools/avb_footer.sh` on the device with its own key; LK accepts any key while unlocked). Open.
- **Device:** a kernel install hook (like Debian's `flash-kernel` for Android bootloaders) repacks the boot image,
  writes it to the **inactive** slot only, checks the read-back hash and arms a trial (`b6slot set-active -t 1`);
  the next boot marks it successful (`b6slot` service) or LK falls back to the old slot. Never other partitions.
- Before: the watchdog must run from early boot in every image (a hanging trial must reset), and the hook must
  pre-arm `para` like the manual procedure.

## Trial-boot procedure (each device-changing step approved by the owner when it runs)

1. `mainline/build.sh` → `work/mainline/b6-mainline.img`. One-off debug build: `B6_EXTRA_CONFIG=FILE` appends a
   config fragment (not checked like `b6.config`), e.g. `CONFIG_FTRACE=y` + `CONFIG_DYNAMIC_DEBUG=y` gives tracefs
   with the `musb` and `gadget` events (used for MTP, #124–#126). Arm trials from V1: one armed from mainline did
   not boot (#119).
2. On the running V1 system (slot B): copy the image, write it to the `boot_a` partition, read back and compare.
3. `b6slot set-active -t 1 _a`, `reboot`.
4. Slot A boots once (no visible output: the panel keeps the last image), init logs, offers the USB shell
   (host: new `ttyACMx`, product "B6 mainline test"), or reboots after 120 s without a host; LK falls back to
   slot B. If nothing happens within ~2 min: long power press, power on (slot B).
   USB cable: since #129 the MT6371 charger sets the musb role from VBUS/BC1.2 (patches 0027/0028, DT
   `usb-role-switch`): device on a computer port, none on unplug or a wall charger (PHY off, UDC "not attached");
   unplug/replug verified (MTP back without a manual step). Before #129 VBUS was forced valid and the UDC never
   saw an unplug. A cable absent at boot and plugged in later: did **not** work until 2026-12-30 (certain, `work/device/2026-12-30_usb/`):
   role device and gadget bound, but UDC "not attached", DEVCTL 0x80, no musb interrupt, nothing on the host. The PHY's VBUS
   comparator sees nothing on this board; the session bits in U2PHYDTM1 (0x11cc086c) count only with their force bits,
   and those were set by the boot loader alone, only with a cable at power-on (0x3f2f; without 0x226). Writing 0x3f2f on the running
   reader brought USB up at once. Patch 0034 (DT `bigme,force-vbus` on `u2port0`) forces them in the PHY driver: verified by
   clearing the bits in role none, then role device: 0x3e2e, enumerated. Open: a real boot without a cable.
   Open: after an s2idle resume with a computer connected the host lost the device until a replug (#128;
   `b6-suspend` does not sleep on a computer port by default). SPM sleep with a computer connected works since
   2026-12-13 (patch 0029: glue interrupt mask and PHY restored after the wake; umtprd `endpoint-shutdown.patch`;
   `docs/power-mainline.md` "Endurance run"). Cold boot: unplug USB first (otherwise off-mode charging), power off from V1 over WiFi, then a
   **short** power press (1–2 s); the screen stays unchanged for ~6 s before the logo, holding longer triggers
   the long-press reset. Without USB the init logs to ramoops and returns to V1 after 120 s.
5. In slot B: save `/sys/fs/pstore/console-ramoops-0` and the LK log of that boot (`expdb`,
   `tools/logstore_extract.py`) to `work/device/`.

| Observation | Meaning |
|---|---|
| ramoops log with `b6-m1:` lines | M1 reached: kernel and init ran |
| ramoops log without `b6-m1:` | kernel ran, init failed or initramfs not found: read the panic in the log |
| no ramoops log, LK log shows the jump to the kernel | kernel died before the console was registered (DTB, memory map, misaligned load): next try with `earlycon`-free debugging, e.g. `pstore` early or a smaller config |
| LK log shows an overlay/DTB error | adjust the DTB (labels, `__symbols__`) |
| boot loop, warning screen invisible | watchdog timeout: right-most soft key at power-on, then `para`+0x1000 = 1 |

## SD card (2026-12-25, slot in the running kernel, no card tried yet)

Stock device tree (certain): msdc1 0x11240000 (top block 0x11c90000), SPI 80, 4 bit, up to SDR104, pins GPIO 29-34 in
function 1, card detect GPIO12, supplies VMCH and VMC. Mainline: `&mmc1` with the same data, VMCH fixed at
3.0 V, VMC 1.8-3.0 V; aliases keep the internal storage `mmcblk0` and the card `mmcblk1`; the init looks for the root
only on `mmcblk0`.

Card detect: GPIO12 reads low with an empty slot (certain, reader 2026-12-25), so the device tree has it active high;
the stock `cd_level` 0 therefore does not mean "low = card". A card inserted = high is still to be seen.

User space: udev starts `b6-sdcard@.service`, `b6-sdcard` mounts the first file system (FAT, exFAT, ext4) at
`/media/sdcard` (nosuid, nodev, noexec; FAT and exFAT owned by user `b6`) and links it as "SD card" into the books
folder. FAT is mounted with `flush`; before taking a card out, wait for the end of a copy. Self-test
`tools/tests/test_b6_sdcard.py`.
