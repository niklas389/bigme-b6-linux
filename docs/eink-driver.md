# Stock e-ink driver

All findings from strings in the kernel `Image` (`analysis/kernel-eink-strings.txt`),
the DT and the LK binary. No disassembly done yet.

## Architecture (certain unless marked)

- **Built into the kernel** (`CONFIG_MODULES=y`, but no eink module; strings in `Image`).
- Software timing controller: frames are computed on the CPU in worker threads
  (`eink clean thread0..4`, `eink aie manager`, `eink pixel process thread`) and
  scanned out through the normal MTK display path (DSI → ICN6211).
- Buffers via ION (`create eink ion client`).
- Temperature thread: env / board / eink temperature for waveform selection.
- Power: TPS65185 power-up / VCOM / wakeup GPIOs from DT pinctrl states.
- Waveform modes: A2, DU, GC16, GLX16, GU16, GU4, auto-clean A2/DU (4-bit variants),
  REGAL (gray and colour), "hyper mode", OED panel variant.
- Version string: `Eink driver version %s%s` (value not yet read).

## Waveform

- Partition `waveform`: 0x200-byte MTK header, then `.awf` file
  `520_VSH146_HR7801_ED060KC6C1_VD1405-FOG_TC.awf`, built 2025-12-06.
- Temperature breakpoints at payload+0x80: 0,3,6,…,30,33,38,43,48,50 °C.
- Both LK and kernel log `decrypt waveform ok/fail` and contain `decrypt_waveform`.
  Chunk entropy is only ~0.6–1.5 bit/byte, so the "encryption" is at most weak
  obfuscation or covers a small part (**likely**, not verified).
- OTA override path: `/data/waveform.bin`.

## Licence key

- Kernel reads `/vendor/system/eink_key` and logs `eink verify key fail` /
  `verify eink regal fail`. Unknown whether a failed check disables the display
  or only REGAL. **Has to be tested / disassembled.**
- Implication for a Linux rootfs: provide the same file at the same path.

## Origin: Allwinner (strong evidence)

- `twi_id` properties on TPS65185/SYV776A nodes — TWI is Allwinner's name for I²C.
- `.awf` waveform format and timing parameter names (`lsl, lbl, ldl, lel,
  gdck_sta, lgonl, fsl, fbl, fdl, fel`) match Allwinner sunxi e-ink BSP naming (moderate).
- Allwinner B288/B300/A133 e-ink BSP sources circulate publicly and could serve
  as a readable reference for the algorithm and ioctl interface (not yet checked).

## Userspace interface (from `b6_vendor_eink.tgz`, 2026-12-06)

- The e-ink code is woven into MediaTek's legacy fbdev display driver
  ("videox"): kernel strings reference `drivers/misc/mediatek/video/mt6765/videox/mtk_disp_mgr.c`,
  `set_eink_update_processing`, `compat_get_disp_eink_update_config`, `eink_update_num`. **certain**
- Android path: `hwcomposer.mt6765.so` opens `/dev/mtk_disp_mgr` and uses MTK's
  `DISP_IOCTL_*` session ioctls (CREATE_SESSION, FRAME_CONFIG, TRIGGER_SESSION, …)
  plus the Bigme addition **`DISP_IOCTL_RELOAD_WAVEFORM`**; e-ink update parameters
  travel inside the frame config (`eink_update_config`). **strong evidence**
- Simple path: `libminiui.so` (recovery/factory UI) draws to `/dev/graphics/fb0`
  ("refresh background test in fbdev", "commit buffer to eink failed"). This is the
  most promising entry point for a minimal Linux framebuffer test. **strong evidence**
- `libminiui.so` also has a DRM backend with `DRM_IOCTL_EINK_UPDATE`, but the kernel
  has `CONFIG_MTK_FB=y` and no MediaTek DRM driver, so that path is likely dormant
  shared code from another Bigme platform. **guess**
- Debug knobs: `/sys/kernel/debug/eink_debug/` (`anti_flicker`, `clean_a2`), SELinux type `xrz_debugfs`.
- Key file: SELinux context lists `/system/eink_key` (`xrz_system_file`); kernel string says
  `/vendor/system/eink_key` → `/system` here is relative to vendor. **strong evidence**
- `libaal_mtk.so` has `enterPartialUpdateInkMode` / `PartialUpdateInkEn` (MTK AAL adapted for ink).

## Update interface (recovered 2026-12-06)

Sources: `libminiui.so` `mtk_commit`, `hwcomposer.mt6765.so` `mtk_commit(eink_update_config)` /
`DispDevice::triggerEinkCommit` (May 2026 vendor), stock kernel `Image` disassembled with `/proc/kallsyms`
from our running Linux (`work/device/2026-12-06_linux1/kallsyms.txt`; Image file offset = VA − `_stext` + 0x800).

Call chain (certain): `ioctl(/dev/mtk_disp_mgr, 0x40444fe4 = _IOW('O',0xe4,68), &cfg)` → `_handwrite_frame_config`
→ `primary_display_handwrite_frame_cfg` (`dma_buf_get(cfg.fd)`, `dma_buf_kmap`) → `eink_pre_process`
→ `ring_buffer_manager` op `__queue_image` → `convert_rgb2gray_for_gray_panel` → e-ink worker threads.
The ioctl handler always returns 0; errors only appear in dmesg.

`eink_update_config`, 68 bytes (strong evidence: both userspace users agree, kernel reads match):

| Off | Field | Notes |
|---|---|---|
| 0 | mode | waveform mode; userspace clears bit 0x400 |
| 4,8,12,16 | update area x0,y0,x1,y1 | inclusive (right−1, bottom−1); clipped to the layer |
| 20 | dither | `eink_dither_type`; hwc sets it only for modes 4, 0x84, 0xb1 |
| 24 | 0 | |
| 28,32,36 | 0 | kernel overwrites with system saturation/contrast/brightness |
| 40 | buffer fd | **dma-buf** (ION) |
| 44 | format | from gralloc (hwc) / caller (miniui); not read by the gray-panel conversion |
| 48,52 | layer start x,y | |
| 56,60 | layer width,height | |
| 64 | 1 | |

Pixel data: **with format = 1 the driver reads 8-bit gray (Y8), 1 byte/pixel, row pitch = width** (certain: tested
2026-12-06, see below). The RGB888 converter (`eink_convert_rgb888_gray_neon`, Y = (76R+150G+29B)/256) exists, but
is not the path used for format 1; which format value selects it is unknown.
Panel 1448×1072 (fb mode; kernel e-ink buffer 0x5ec000 = 1448×1072×4).

Valid modes (`check_valid_waveform_mode`, certain): 0x01–0x08, 0x10, 0x11, 0x20, 0x21, 0x40, 0x80, 0x84, 0x88,
0x89, 0x90, 0xa0, 0xa1, 0xb4, 0xb5 (rate-limited to 250 ms, handwriting), 0xb7 (hyper, if supported), 0xff.
Names by analogy with Allwinner's `upd_mode` (guess): 0x01 INIT, 0x02 DU, 0x04 GC16, 0x08 GC4, 0x10 A2,
0x20 GL16, 0x40 GLR16, 0x84 GU16, 0x88 CLEAR. `remap_eink_mode` may change the mode (REGAL, A2 4-bit).

Buffer: legacy ION (`/dev/ion`): `ION_IOC_ALLOC` 0xc0204900 {u64 len, u64 align, u32 heap_mask, u32 flags,
u32 handle}, `ION_IOC_SHARE` 0xc0084904 {handle, fd}, `ION_IOC_FREE` 0xc0044901 (certain). libminiui uses
heap mask 0x400, flags 3 (cached), align 0x1000, then `mmap` of the shared fd.

First update (`eink_pre_process`): loads the waveform (`/data/waveform.bin`, else flash), reads
`/vendor/system/eink_key` → `eink_regal_verify`; **on failure it logs "eink verify fail" and continues**
(strong evidence) — likely only REGAL is affected. Sets VCOM through its own TPS65185 driver.
Before each update libminiui writes `1` to `/sys/kernel/debug/eink_debug/clean_a2`.

## First panel tests from our Linux (2026-12-06)

Tool: `initramfs/eink-test.c` (pushed with `tools/b6sh.py --push`), logs `work/device/2026-12-06_linux1/eink_test*.txt`.

| # | Update | Driver log | Panel (Niklas) |
|---|---|---|---|
| 1 | mode 0x04, white, full | VCOM programmed (−2840 mV), key fail (non-fatal), TPS65185 power good, 29 frames, but 30× "dsi is closed now" + "Fatal error … display path already busy" | **cleared to white** |
| 2 | 0x04, `frame` pattern | 29 frames, no warnings | border top/bottom/right + box visible; top/bottom/box **grey**, right border black; left border missing |
| 3 | same as 2 | 29 frames, clean | no change (expected if the driver only drives changed pixels) |
| 4 | 0x01 white (75 frames, ~1 s), then 0x04 frame | both clean | **no change at all** |

- Orientation (strong evidence): image (0,0) = physical top-right with buttons at the bottom; image x runs
  downward (1448 px side), image y right→left (1072 px side). The 20 px at image y ≥ 1052 were not visible.
- VCOM: `tps65185_module_vcom_set` writes VCOM1/2 (regs 3/4) and sets PROG (reg 4 bit 6) → stored in the PMIC's
  non-volatile memory at the first update of each boot (stock behaviour). Power-down writes reg 1 = 0x6f.
- debugfs after the tests: `version v4.76_20260303`, `vcom -2840`, `temperature 27`, `sys_update 1`,
  `dc_count dc_threadhold=100,cnt1=54000,cnt2=108000,cnt3=0 3` (meaning unknown — possibly DC-balance tracking).
- **Explained (photo `work/photos/2026-12-06_eink_frame_test.jpg`):** the driver read our RGB888 buffer as **Y8**.
  Each 1448×3-byte image row became three 1448-px panel lines → 3× stretched, striped shapes ("grey" = 1 of 3 lines
  black), only image rows 0–357 on the panel (left border missing), fully black rows 0–19 → solid black bar.
  `halves`: 2/3 vs 1/3 black lines = dark/light grey. Matches every observation.
- Tests 3–4 showing no change: not reproduced after a reboot (all three timed updates arrived); most likely the
  driver only drives changed pixels and its view matched the (wrongly converted) target. Not investigated further.
- The first update after boot logs "Fatal error … already busy" + "dsi is closed" per frame, but is shown.

**Y8 result 2026-12-06 (certain, Niklas):** `frame` → black border on all four sides, box at top right; `bars` →
grey steps visible. Uniform black/white were clean before. → The panel works from our Linux with the stock driver:
ION buffer, Y8, format 1, mode 0x04, one ioctl.

## Bigme refresh presets (measured 2026-12-06)

Source: Android logcat while switching presets in the launcher and in Settings
(`work/device/2026-12-06_android_logcat_modes.txt`, hwcomposer `[normal commit]` + `DisplayPolicyService`),
system properties (`work/device/2026-12-06_android_props_xrz.txt`), and disassembly of the kernel's
`remap_eink_mode` (jump table for 0xb0–0xb6 at Image offset 0x113cd4c).

| Preset (name from `sys.*_refresh_mode`) | Policy `refreshMode` | hwcomposer sends | Kernel maps to (`remap_eink_mode`, panel type 0) |
|---|---|---|---|
| Default (`ro.vendor.xrz.default_refresh_mode`) | 178 = 0xb2 | mode 0xb2, dither 3 | **0x02** |
| Magazine (`sys.maga_refresh_mode`) | 0x800000b1 | mode 0xb1, dither 4, + delayed clean | **0x21** (if `disp_get_eink_disable_glx16()` = 0), else 0x84 |
| Comic (`sys.comic_refresh_mode`) | 180 = 0xb4 | mode 0xb4, dither 0 | **0x40** (panel type 0; else 0xb4) |
| Video (`sys.video_refresh_mode`) | 179 = 0xb3 | mode 0xb3, dither 3 | **0x10**, or 0x11 if `is_support_4bit_mode()` |
| Delayed clean ("handle delay clean") | – | mode **0x04**, dither of the active preset, full screen, a few s after the last update in Magazine/Default | 0x04 |

Further `remap_eink_mode` cases: 0xb0 → 0x04; 0xb5 stays 0xb5 (rate-limited, see above); 0xb6 → 0x10 if
auto-clean is enabled, else 0x02. Bits above 0xff are kept. The kernel logs the result as `mode=…(map=…)`.

Confidence:
- hwcomposer values per preset: certain (logcat). Both recorded rounds show the same order:
  Default → Magazine → Comic → Video → Default.
- Preset names: strong evidence (they match the `sys.*_refresh_mode` values). Niklas remembered the order as
  Default, Comic, Magazine, Default, Custom, so the UI labels may differ from the property names. "Custom"
  produced no mode of its own.
- Kernel mapping: strong evidence (static disassembly). The runtime flags `disable_glx16` and `4bit_mode` are
  unknown; check with `eink-test -m 0xb1/0xb3` and the `map=` value in dmesg.
- All commits were full-screen (`update_area=(0,0,1447,1071)`), `format=0` (SurfaceFlinger output, presumably
  RGBA). So Bigme does not send partial rectangles here; the kernel only drives the pixels that changed.
- Policy fields seen per app: `refreshMode`, `refreshFrequency`, `appContrast`, `appBleach*`, `appDarkLevel`,
  `appColorEnhance=70`, `appAutoClean=1`, `appAntiFlicker=1`, `appAntiAlias=1`, `appTextEnhance`, `appScrollFlip`.
  These are image processing in hwcomposer/kernel, not separate waveforms.

### Eink Center app (2026-12-06, string/class tables only, no decompiler)

Source: `/system/app/XrzSettings/XrzSettings.apk` (`com.xrz.settings.eink.EinkCenterDialog`, `EinkHelper`,
`EinkConfigBean`), pulled to `work/apk/`; `vendor/lib64/hw/hwcomposer.mt6765.so` strings; kernel kallsyms.
Chain: app → `displayPolicy` system service (per-app `DisplayPolicy`, in system_server) → `vendor.xrz.*`
properties / hwcomposer → update ioctl + `eink_debug` debugfs.

Options in the dialog (English UI strings; mapping to codes not yet decoded):
- Refresh mode, five descriptions: "Static Reading/Image Viewing (Sharp Display + Slight Flicker)",
  "Tap-to-Turn/Static Magazines (Sharp Display + Partial Flicker)", "Scrolling/Web/Comics (Minor Ghosting)",
  "High-Freq Scrolling/Videos (Light Ghosting + Fast Speed)", "High-Speed Videos/Ultra-High-Freq Switching
  (Moderate Ghosting + Fastest Speed)". Further strings name an "HD mode", "regal mode", "Fast Mode" and
  "Extreme Mode". Only four modes were measured (above); the fifth is probably 0xb5 or 0xb6 (guess).
- Smart refresh (= anti-flicker, "prevents flickering when sliding pages in HD and regal modes"), anti-alias,
  auto clean, full refresh frequency, contrast, dark colour enhancement, text enhancement, vivid enhancement
  ("invalid in Fast Mode, Extreme Mode"), bleach (background/icon/text), colour mode, DPI, scroll flip,
  clock refresh interval. Per-app settings and shared "user configs" (download/upload) exist.
- hwcomposer properties: `vendor.xrz.global_refresh_mode`, `force_global_refresh_mode`, `gray_256_dither`,
  `anti_flicker_enabled` (→ `/sys/kernel/debug/eink_debug/anti_flicker`), `auto_clean_enabled`,
  `clean_frequency`, `driver_color_enhance`, `color_restoration_enabled`, `is_scrolling` ("force normal mode for
  scrolling"), `disable_eink_vsync(_for_fast)`, `fps_limit`, `update_waveform`.
- Kernel debugfs handlers (`eink_debug/`): anti_alias, anti_flicker, brightness, clean_a2, contrast, dc_balance,
  frame_data, global_dither, global_mode, manual_refresh, panel_type, print_level, saturation, save_level,
  sys_update, temperature, vcom, version, waveform, wf_ota. All are stock-driver interfaces; `vcom` and `wf_ota`
  must not be written (`docs/safety.md`).

## Open questions

1. ~~`eink_update_config` layout and ioctl numbers~~ recovered and **verified on the panel** 2026-12-06 (Y8).
2. Does the driver refresh on its own from the framebuffer, or only on explicit
   update ioctls? (Explicit ioctl works; fb0 path untested.) Number of distinct grey levels per mode: not measured.
3. What `eink_key` contains; enforcement: verify failure is non-fatal in `eink_pre_process` (strong evidence).
4. Waveform "decryption" scheme (only needed for a non-stock kernel).
