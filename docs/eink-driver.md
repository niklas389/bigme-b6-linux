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

## Open questions

1. Userspace interface: device node, ioctl numbers, update-mode/region structs.
   Answer will be in vendor libs (hwcomposer / gralloc / a Bigme service) —
   extract via `tools/collect_vendor.sh`.
2. Does the driver refresh on its own from the framebuffer, or only on explicit
   update ioctls?
3. What `eink_key` contains and how strictly it is enforced.
4. Waveform "decryption" scheme (only needed for a non-stock kernel).
