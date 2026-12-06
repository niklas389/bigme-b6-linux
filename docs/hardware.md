# Hardware

Sources: `analysis/boot_a-dtb.dts` (base DT), `analysis/dtbo_a.dts` (board
overlay), `analysis/kernel-4.19.191.config`, strings from kernel and LK.
Confidence: **certain** = read directly from the dumps; **likely** = inferred.

## SoC

| Item | Value | Confidence |
|---|---|---|
| SoC | MediaTek MT6765 (Helio P35/G35), `hwcode 0x766` | certain |
| CPU | 8× Cortex-A53, 16 OPPs in DT | certain |
| PMIC | MT6357 family (MediaTek reference) | likely |
| Charger | Richtek RT9465 (`richtek,rt9465`), MT6370 sub-PMIC/PD nodes present | certain (DT) |

## Display pipeline (no dedicated EPD controller)

```
MT6765 DISP/DSI ──MIPI DSI──▶ ICN6211 (I²C 0x2C) ──parallel RGB──▶ E Ink source/gate drivers
                                                   ▲
                       TPS65185 (I²C 0x68) ── VPOS/VNEG/VGH/VGL/VCOM ┘
```

| Item | Value | Confidence |
|---|---|---|
| Panel | 1448×1072, 5-bit waveform, 85 Hz scan (`eink_fresh_hz = 0x55`) | certain |
| Panel model | ED060KC6C1 (from waveform file name) | likely |
| DT node | `/eink` `compatible = "mediatek,eink"`, timing `eink_lsl/lbl/ldl/lel/gdck_sta/lgonl/fsl/fbl/fdl/fel` | certain |
| Bridge | Chipone ICN6211 @0x2C (`CONFIG_CUSTOM_KERNEL_LCM` also lists `tc358867_mipi_to_dpi`, Toshiba TC358867 @0x0F, likely alternative board revision) | certain |
| EPD PMIC | TI TPS65185 @0x68; alternative `SYV776A` @0x62 (LK log: "SYV766A") | certain |
| VCOM | −2840 mV (ASCII in `vcom` partition) | certain |
| Frontlight | TI LM3630A @0x36, cold/warm channels (`LM3630A_SET_COLD_LIGHT/WARM_LIGHT`) | certain |

Note: the DTBO still contains MediaTek reference-board leftovers (LCM name
`nt35695B_fhd_dsi_cmd_auo_rt5081_drv`, cameras, NFC, fingerprint, `atag,videolfb-vcom = 0x6D6`).
Treat nodes without a matching driver string in the kernel as unverified.

## Input

| Item | Value | Confidence |
|---|---|---|
| Touch | FocalTech FT5x46 @0x38 (`CONFIG_TOUCHSCREEN_FTS_FT5X46`), max 2 points, coords 1072×1520 | certain (DT/config) |
| Second touch node | `goodix,touch` in base DT | probably unused |
| Pen | `mediatek,mtk_xrz_ws8100`, SPI (`SPI_cs/clk/data/int/reset` in overlay) | likely EMR digitizer on SPI |
| Pen charging | `xrz,xrz-pen-charger`, hall sensor, `pen_det_eint` | certain |
| Keys | MediaTek PMIC keypad + `gpio_keys` | certain |

## Mainline driver availability (for a later mainline effort)

| Part | Mainline | Confidence |
|---|---|---|
| ICN6211 | `drm/bridge/chipone-icn6211.c` | strong evidence |
| LM3630A | `drivers/video/backlight/lm3630a_bl.c` | strong evidence |
| FT5x46 | `edt-ft5x06` family, compatibility to verify | guess |
| TPS65185 | no mainline driver known | moderate |
| MT6765 SoC | partial (see porting-options.md) | strong evidence |
| E-ink waveform engine | none; needs a DRM driver | certain |

## Frontlight and panel (added 2026-12-06)

| Finding | Source | Confidence |
|---|---|---|
| Panel is black-and-white only | Niklas | certain |
| Frontlight driver chip **LM3630A** at I²C 0x36, enable pins `fl_enable_output0/1`; kernel driver with warm/cold channels (`LM3630a_warm_light_set`, `LM3630a_cold_light_set`, `LM3630A_SET_COLD_LIGHT`) | `dtbo_a` DTS fragment@69, kernel strings | certain (presence); interface (ioctl vs. sysfs) unknown |
| LK drives the panel via an **ICN6211** MIPI-DSI→RGB bridge (I²C writes `icn6211_write_bytes`), 2 DSI lanes | LK log in `expdb` | certain |
| `/sys/class/leds` exists but is not readable from the adb shell (unrooted) | adb | certain |
| Our Linux (2026-12-06): LM3630A probes OK; it is a **misc device `/dev/lm3630a`** (ioctl interface, not in `/sys/class/leds` or `/sys/class/backlight`). `/sys/class/leds`: `lcd-backlight` (0–255, not the frontlight: init's blink was invisible), `mt6370_pmu_led1–4`, `vibrator` | `work/device/2026-12-06_linux1/` | certain |
| Framebuffer: `/dev/fb0` = `mtkfb`, mode `1448x1072`, virtual 1472x3264, 32 bpp; ICN6211 probes OK (`icn6211 init ok`); debugfs `/sys/kernel/debug/eink_debug/` (read-only: `global_mode`, `panel_type`, `machine_waveform`, `frame_data`, `sys_update`, …; rw: `print_level`, `save_level`) | same | certain |
| USB device controller name `musb-hdrc` | adb `/sys/class/udc` | certain |
