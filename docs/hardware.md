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

### Input, measured from our Linux (2026-12-06, `initramfs/evdump.c`, logs `work/device/2026-12-06_linux1/input_*.txt`)

Physical controls: 5 soft keys below the screen + power button, nothing else (owner). Certain unless marked.

| Device | Node | Events |
|---|---|---|
| `hall_key` | event0 | cover sensor (GPIO5, closed = low; mainline: `cover-switch`) |
| `mtk-pmic-keys` | event1 | power button: KEY_POWER (116) press/release |
| `fts_ts_b6` | event2 | touch + the 5 soft keys |
| `gpio_keys` | event3 | no physical key found; probably a platform leftover (guess) |

Soft keys (left → right), reported by the touch controller as press+release in the same event (icons:
library, AI, notes, apps, settings; their actions are configurable, `docs/user-environment.md` "Soft keys"):
KEY_MENU (139), KEY_HOME (102), KEY_BACK (158), KEY_VOLUMEDOWN (114), KEY_VOLUMEUP (115).
Note: LK treats the right-most key as "Vol-Down" at boot; Linux reports it as KEY_VOLUMEUP.

Touch: multi-touch protocol B (ABS_MT_SLOT 47, TOUCH_MAJOR 48, POSITION_X 53, POSITION_Y 54, TRACKING_ID 57) +
BTN_TOUCH (330); two simultaneous contacts seen. Coordinates are **portrait and physically aligned**: top-left tap
(63,85), bottom-right tap (1010,1432) → X 0..~1072 left→right, Y 0..~1448 top→bottom (strong evidence).
Mapping to the e-ink image (see `docs/eink-driver.md`): image x = touch Y, image y = 1071 − touch X.
Axis ranges (EVIOCGABS, 2026-12-06): X 0..1072, Y 0..1448 → touch = portrait canvas pixels 1:1 (certain).
The driver repeats `ABS_MT_TRACKING_ID` (same value) in every report while touching (~10 ms); detect a new
contact by the change from −1 (certain, `input_touch.txt`).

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
| Panel is black-and-white only | The owner | certain |
| Frontlight driver chip **LM3630A** at I²C 0x36, enable pins `fl_enable_output0/1`; kernel driver with warm/cold channels (`LM3630a_warm_light_set`, `LM3630a_cold_light_set`, `LM3630A_SET_COLD_LIGHT`) | `dtbo_a` DTS fragment@69, kernel strings | certain (presence); interface (ioctl vs. sysfs) unknown |
| LK drives the panel via an **ICN6211** MIPI-DSI→RGB bridge (I²C writes `icn6211_write_bytes`), 2 DSI lanes | LK log in `expdb` | certain |
| `/sys/class/leds` exists but is not readable from the adb shell (unrooted) | adb | certain |
| Our Linux (2026-12-06): LM3630A probes OK; it is a **misc device `/dev/lm3630a`** (ioctl interface, not in `/sys/class/leds` or `/sys/class/backlight`). `/sys/class/leds`: `lcd-backlight` (0–255, not the frontlight: init's blink was invisible), `mt6370_pmu_led1–4`, `vibrator` | `work/device/2026-12-06_linux1/` | certain |
| Frontlight ioctls (driver `drivers/misc/mediatek/lm3630a/lm3630a.c`): open `/dev/lm3630a` O_WRONLY, `ioctl(fd, cmd, &int)`: **0x7901** cold, **0x7902** warm (Bigme app values 0..210, 0 = off; slider curve in `docs/settings-app.md`, measured 2026-12-07), **0x7905** screen state; no read-back. `initramfs/b6light.c`; cold, warm and both lit, off again |
| Mainline (2026-12-08): upstream `lm3630a_bl`, `/sys/class/backlight/frontlight-cold`/`-warm`, value = brightness register; `b6light` uses it when present. Same scale as the stock ioctl assumed (not compared side by side); the owner: brightness, warmth, presets, sliders, KOReader work | `work/device/e3b/`, visual | certain (works); scale: guess | `system/lib64/libXrzebook_jni.so` disassembly (`nativeSetColdLight`/`WarmLight`/`ScreenState`), dmesg, seen on the device 2026-12-06 | certain |
| Framebuffer: `/dev/fb0` = `mtkfb`, mode `1448x1072`, virtual 1472x3264, 32 bpp; ICN6211 probes OK (`icn6211 init ok`); debugfs `/sys/kernel/debug/eink_debug/` (read-only: `global_mode`, `panel_type`, `machine_waveform`, `frame_data`, `sys_update`, …; rw: `print_level`, `save_level`) | same | certain |
| USB device controller name `musb-hdrc` | adb `/sys/class/udc` | certain |
| `/sys/class/udc/musb-hdrc/state` stays `configured` after unplugging the cable; `power_supply/mt6370_pmu_charger/online` (and `mtk-master-charger`) is 1 plugged into the laptop, 0 unplugged. The status bar's USB icon needs both | Linux 2026-12-07 (`work/device/2026-12-07-usb-unplugged.log`), 2026-12-06 power log | strong evidence |

## Battery and suspend, measured from Alpine (2026-12-06, `work/device/2026-12-06_alpine1/power_readonly.txt`)

| Finding | Source | Confidence |
|---|---|---|
| `/sys/class/power_supply/battery`: status, voltage_now (µV), current_now, temp (0.1 °C), charge_full 2946000 µAh are valid; **capacity = -1** | sysfs | certain |
| The percentage comes from MediaTek's GM3.0 gauge algorithm in the userspace daemon `fuelgauged` (`vendor/bin`, **32-bit** bionic, `/system/bin/linker`; `fuelgauged_nvram` is 64-bit); without it dmesg shows `soc:0 uisoc:0 … gm3:0`. Kernel has `CONFIG_COMPAT` | vendor init rc, readelf, dmesg | strong evidence |
| Chargers: `mt6370_pmu_charger` (USB, online), `mtk-master-charger` (RT9465), `mtk-slave-charger` | sysfs | certain |
| `/sys/power/state` = `freeze mem`, `mem_sleep` = `s2idle [deep]`, kernel has `PM_WAKELOCKS` (`/sys/power/wake_lock`) | sysfs | certain |
| Input: `mtk-pmic-keys` = event1 (power), `hall_key` = event0 (cover), `fts_ts_b6` = event2, `gpio_keys` = event3 | /proc/bus/input/devices | certain |
| **`cmdq_wake_lock` (display command queue) is held from boot on** and blocks suspend ("active wakeup source: cmdq_wake_lock") | debugfs wakeup_sources, dmesg | certain |
| `fb0/blank` = 4 (POWERDOWN) runs `mtkfb_early_suspend` → `primary_display_suspend` (icn6211 `lcm_suspend`, DSI ULPS) and releases `cmdq_wake_lock`; 1 (NORMAL) has no effect; 0 resumes | dmesg `work/device/2026-12-06_alpine1/blank4_test.txt` | certain |
| Deep sleep (`mem`, SPM) enters and resumes: `suspend_stats success=1`; woken after 9 s by `mtk_charger_alarm_timer_func` (RTC alarm, USB charging) | `suspend1.dmesg` | certain |
| On battery (USB unplugged): slept 65 s until a short power-key press, `Resume caused by IRQ 325/327, mtk-pmic-keys`; SPM `26M_off_pct = 99` (26 MHz clock off: deepest SoC state; 0 in the 9 s USB test); panel and on-screen keyboard work after resume | `suspend2.log`, `suspend2.dmesg` | certain |
| Wake sources seen on battery: `mt6397-rtc` (alarms), `mtk_gauge_zcv` (gauge measurement) within ~1 min of sleep; plugging USB in wakes with `type_c_port0-IRQ`, the charger reports online ~4 s later. Suspend blockers after unplugging: `tcpc_detach_wake_lock`, `alarmtimer` (~5 s, earlier >19 s); after plugging in: `tcpc_attach_wake_lock` | `work/device/2026-12-07_alpine/plugwake2.txt` (b6-suspend log) | certain |
| `fuelgauged` runs under Alpine in a chroot with the Android 32-bit linker and libraries (no linker config, no properties needed): GM3 version check OK, battery profile 2946 mAh, `capacity` 81 | `fuelgauged_run1.txt` | certain |

## Connectivity and other hardware, survey from Alpine (2026-12-07, `work/device/2026-12-07_alpine/hw_survey.txt`)

Sources: device (`/dev`, `/proc/asound`, `/sys/bus/iio`), stock kernel config (`work/boot/kernel.config`),
vendor partition (`work/super/vendor`: `lib/modules`, `firmware`, `etc/init/*.rc`).

| Part | Finding | Confidence |
|---|---|---|
| WiFi/BT/GPS/FM (connsys, MT6765 "CONSYS_6765", `soc1_0`) | Drivers are **modules in `vendor/lib/modules`**: `wmt_drv`, `wmt_chrdev_wifi`, `wlan_drv_gen4m`, `bt_drv_connac1x`, `gps_drv`, `fmradio_drv_mt6631`; not loaded under our Linux (no `wlan0`, no `/dev/wmt*`). vermagic `4.19.191 SMP preempt mod_unload modversions aarch64` = our kernel; no `CONFIG_MODULE_SIG` → insmod should be accepted | certain (files, config); loading untested |
| WiFi bring-up on Android | `init.wmt_drv.rc`: `insmod wmt_drv.ko` on boot; `wmt_loader` + `wmt_launcher` (bionic daemons, firmware `vendor/firmware/soc1_0_*`, `WIFI_RAM_CODE_soc1_0_1_1.bin`, `WMT_SOC.cfg`) set `vendor.connsys.driver.ready`; then `init.wlan_drv.rc` loads `wmt_chrdev_wifi.ko` + `wlan_drv_gen4m.ko` and starts `wlan_assistant`. gen4m registers with cfg80211/nl80211 (`CONFIG_CFG80211=y`) → Alpine's wpa_supplicant/iwd should work once `wlan0` exists | strong evidence (rc files, config) |
| Bluetooth | `bt_drv_connac1x` exposes HCI as a char device (Android-style `/dev/stpbt`), not as a kernel HCI device; `CONFIG_BT=y` but no `CONFIG_BT_HCIVHCI` → BlueZ needs a userspace bridge | strong evidence (config); guess for the bridge effort |
| Audio | ALSA card `mt-snd-card` (MT6357 codec, ~34 PCMs); playback needs the mixer routing of the Android audio HAL (`audio_device.xml`/mixer paths). The B6 has a speaker, probably a microphone (owner) | certain (card, speaker); guess (mic) |
| Accelerometer | Silan SC7A20 at 0x18 on I²C2 (WHO_AM_I 0x11, read 2026-12-13), EINT 76. Stock: `/dev/gsensor`, MTK sensor framework (`CONFIG_MTK_SC7A20`, direction 4). Mainline: `st_accel` (IIO), mount matrix diag(−1, 1, −1) measured; auto-rotate in `b6-system` (`docs/system-app.md` Q7) | certain |
| Hall sensor | input `hall_key` (event0) + misc `hall_det` on V1; GPIO5 / EINT 5, driven by the hall IC: open 1, closed 0 (mainline #135, pinctrl debugfs); mainline: gpio-keys `cover-switch` SW_LID (1 = closed), wakes on opening (#136) | certain |
| **WiFi under Alpine (2026-12-07)** | **works**: `b6-wifi up` (1.7 s) → `wlan0` (MAC 00:08:22:…), firmware/patch 2023-08-22 (`soc1_0_ram_{mcu,wifi,bt}_1_1_hdr.bin`), calibration OK; `iw` scan: 13 networks, 2.4 GHz ch 1–13 and 5 GHz (36–64, 100+ with DFS), HT20/HT40; also `p2p0` and `ap0` (AP mode). Needs: `wmt_loader`/`wmt_launcher` in the Android chroot with the property shim `rootfs/android/b6prop.c` (the launcher waits for `vendor.connsys.driver.ready`), launcher running **before** the first WiFi power-on: powering on without it leaves connsys half on ("already powered on", "STP Not Ready") until reboot. Logs `work/device/2026-12-07_alpine/wifi*.txt` | certain |
| IIO | `iio:device0` = SoC AUXADC, `iio:device1` = PMIC AUXADC (no sensors) | certain |
| Modem, GPS, FM, cameras | not present on the B6 (owner); drivers/nodes are platform leftovers, to be dropped in a mainline port | certain |
| NFC, fingerprint | only in the shared MTK config/DT, no hardware expected | guess |
| GPU | PowerVR GE8320, Android (bionic) drivers only → software rendering | certain |

## ICN6211 datasheet (Chipone "ICN6211 Specification V0.4", read 2026-12-21; the PDF stays out of git)

- No register map and no status register in the document: only how registers are accessed (I²C; DSI generic
  write 0x23/0x29, generic read 0x24). Whether the chip passes data cannot be read from it (certain for this
  document; undocumented registers unknown).
- No frame memory: the RGB timing (HSYNC/VSYNC) is rebuilt from the DSI sync packets, so the RGB output follows
  the DSI stream directly and stops with it.
- EN low = chip reset. Reset time min 10 ms; enable time from EN or ULPS max 1 ms; disable time to standby
  0.1 ms. The driver's 10 ms after EN high and the 10 ms warm wait before the init table (patch 0011) are inside
  these figures; the board's 100 ms is not required by the datasheet.
- Limits: pixel clock 20/25–154 MHz (B6: 43.4 MHz), DSI HS clock 40–500 MHz (B6: about 260 MHz), supply
  1.65–3.66 V, I²C up to 400 kHz.
- BIST mode: a configuration register makes the chip output five built-in full-screen patterns in turn (white,
  black, red, green, blue; interval about 2 ms by default). On this board that would be drive data on the panel:
  never write registers outside the stock table (`docs/safety.md`).
