# Bigme B6 Linux

Research into running a native Linux userland on the **Bigme B6** e-ink reader
(MediaTek MT6765 / Helio P35, Android 14, 6" 1448×1072 E Ink panel).

**Status:** first test image (stock kernel + own initramfs) builds; untested on the device. See [docs/first-boot.md](docs/first-boot.md).

## Key findings so far

- The stock kernel is a **non-GKI Linux 4.19.191** vendor kernel. The complete
  **e-ink driver is compiled into the kernel image** (not a module): all
  waveform modes, temperature compensation, EPD PMIC control, CPU pixel processing.
- No dedicated e-ink controller: MT6765 DSI → **ICN6211** DSI-to-RGB bridge →
  panel source/gate drivers. The kernel acts as a software timing controller (85 Hz).
- EPD power: **TI TPS65185** (alternative board variant: **SYV776A**).
  Frontlight: **TI LM3630A** (warm/cold). Touch: **FocalTech FT5x46**. Pen: SPI digitizer (`xrz_ws8100`).
- The driver appears to be a port of **Allwinner's e-ink driver** (`twi_id`
  properties, `.awf` waveform, timing parameter names).
- The waveform is **"decrypted"** by both LK and the kernel; a licence key file
  `/vendor/system/eink_key` is checked by the kernel driver.

Details: [docs/](docs/). Current state and next steps: [docs/STATUS.md](docs/STATUS.md).

## Most promising approach

Keep the stock kernel `Image` + DTB, replace the Android ramdisk/rootfs with a
Linux userland (postmarketOS "downstream" style). This keeps the display,
suspend, charging and touch working without kernel source. Open question: the
userspace interface (ioctls) of the e-ink driver — see
[docs/porting-options.md](docs/porting-options.md).

## Layout

| Path | Content |
|---|---|
| `docs/` | Findings: hardware, partitions, e-ink driver, porting options, safety |
| `analysis/` | Derived, non-sensitive artefacts: kernel config, decompiled DTS, driver strings |
| `tools/` | Extraction tools (stdlib Python + bash), with self-tests |
| `work/`, `dumps/` | Local only, gitignored — raw partition dumps and extracted images |

## Never commit

Raw partition dumps, `hwparam.json` (device identifiers), `nvram`/`nvdata`/
`proinfo`/`otp`/`seccfg`/`frp`/`protect*` (unique IDs, calibration, keys),
the waveform and `eink_key` (proprietary/licence material). `.gitignore` covers
the usual paths.
