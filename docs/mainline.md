# Mainline Linux on the B6 (path C)

Decision (Niklas, 2026-12-08): path C, a recent kernel.org kernel instead of the EOL 4.19 vendor kernel.
Base: **latest kernel.org stable** (7.3.8 at the start) + our own MT6765/B6 device tree + only the patches we need.
No UART: early bring-up works through ramoops and the automatic slot fallback (below). Slot A is the test slot,
slot B keeps the working V1 system.

## Upstream state for MT6765 (Linux 7.3.8, checked 2026-12-08)

| Area | Upstream | For the B6 |
|---|---|---|
| SoC device tree | **none** (no `mt6765*.dts*`) | own `mainline/dts/mt6765.dtsi`, values from the stock DT |
| Clocks, pinctrl, PMIC wrapper, timer, sysirq, UART, SPI, auxadc, CQDMA | MT6765 drivers/compatibles exist | usable |
| eMMC (`mtk-sd`), I²C (`i2c-mt65xx`), watchdog, power domains, DSI | compatibles for sibling SoCs (mostly MT8183, same IP generation) | try sibling compatibles, patch where registers differ |
| USB device | `musb` MediaTek glue (`mediatek,mtk-musb`) | to try (M2) |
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

## M1 procedure (each device-changing step approved by Niklas when it runs)

1. `mainline/build.sh` → `work/mainline/b6-mainline-m1.img`.
2. On the running V1 system (slot B): copy the image, write it to the `boot_a` partition, read back and compare.
3. `b6slot set-active -t 1 _a`, `reboot`.
4. Slot A boots once (no visible output: the panel keeps the last image), init logs for ~20 s, reboots; LK falls
   back to slot B. If nothing happens within ~2 min: long power press, power on (slot B).
5. In slot B: save `/sys/fs/pstore/console-ramoops-0` and the LK log of that boot (`expdb`,
   `tools/logstore_extract.py`) to `work/device/`.

| Observation | Meaning |
|---|---|
| ramoops log with `b6-m1:` lines | M1 reached: kernel and init ran |
| ramoops log without `b6-m1:` | kernel ran, init failed or initramfs not found: read the panic in the log |
| no ramoops log, LK log shows the jump to the kernel | kernel died before the console was registered (DTB, memory map, misaligned load): next try with `earlycon`-free debugging, e.g. `pstore` early or a smaller config |
| LK log shows an overlay/DTB error | adjust the DTB (labels, `__symbols__`) |
| boot loop, warning screen invisible | watchdog timeout: right-most soft key at power-on, then `para`+0x1000 = 1 |
