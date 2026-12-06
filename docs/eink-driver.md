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

Next step: disassemble `libminiui.so` fb0 path and `hwcomposer` frame-config
building to recover the `eink_update_config` struct and ioctl numbers.

## Open questions

1. Exact `eink_update_config` layout and ioctl numbers (node and path known, see above).
2. Does the driver refresh on its own from the framebuffer, or only on explicit
   update ioctls?
3. What `eink_key` contains and how strictly it is enforced.
4. Waveform "decryption" scheme (only needed for a non-stock kernel).
