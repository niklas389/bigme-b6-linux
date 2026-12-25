# Stock e-ink driver

All findings from strings in the kernel `Image` (`analysis/kernel-eink-strings.txt`),
the DT and the LK binary; disassembly of the stock `Image` with kallsyms where noted.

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

### Waveform format (reverse engineered 2026-12-08)

Sources: disassembly of the stock `Image` with kallsyms (`decrypt_waveform`, `eink_init_waveform_from_lk`,
`get_waveform_data`, `get_mode_virt_address`); checked against our partition copy with `tools/awf_dump.py`
(every table ends inside the file, sizes add up exactly); debugfs `machine_waveform` reports the same file name.

| Item | Finding | Confidence |
|---|---|---|
| "Decryption" | byte i ^= key[i mod 11] ^ 0x80, key = an 11-byte ASCII constant in the kernel's rodata (kept in `work/re/wf_key`, not committed). Applied only when the version byte is not 4/5 (e.g. an OTA `/data/waveform.bin`); success = version byte 4/5 afterwards | certain |
| Our `waveform` partition | **plain** (version 5): no decryption needed; the earlier "low entropy" note is explained | certain |
| Header | 0x00 version; 0x01..0x7f name; 0x80..0x9f temperature breakpoints (0,3,…,50 °C, 16 values); **0xa0..0xd7: one u32 block offset per mode slot**: INIT, GC16, GC4, DU, A2, GC16_LOCAL, GC4_LOCAL, A2_IN, A2_OUT, GL16, GLR16, GLD16, GCC16, GCCU16 (names from `print_wavefile_mode_mapping`; 0 = not in the file) | certain |
| Mode block | 32 × u32 offsets, one per temperature range (14 used); the driver picks the range from the breakpoints and the measured temperature (OED panels: index capped at 14) | certain |
| Table | u16 frame count, u16 bit width of that count, then frames of **1024 bytes = [old level × 32 + new level]** (5-bit gray, 0 black … 31 white); value 0 = no drive, 1 = toward black, 2 = toward white | certain (layout); strong evidence (polarity: 31→0 ends in 1s, 0→31 in 2s) |
| Blocks in our file | INIT (51–111 frames, one sequence for all transitions); GC16 (29–103, every pixel driven = flash); GL16 (every pixel except white); GC16_LOCAL (changed pixels only); GLR16 (changed pixels + white→white with an alternating 1/2 pattern = Regal edge cleanup); A2 (8–28, black/white); **GC4, DU and GC4_LOCAL are the same data** (black/white, 10–53); A2_IN, A2_OUT, GCC16 absent; GLD16 a 1-frame null table | certain (`tools/awf_dump.py`) |

#### Driver mode number → waveform (from `get_mode_virt_address`, jump tables resolved; certain)

Flag bit 0 (second argument; set by the auto-clean path) selects the driver-built "auto clean" variants where
they exist. "built" = a table the driver computes at init from the file's blocks (`create_*_data`), not stored.

| Mode | Table used | | Mode | Table used |
|---|---|---|---|---|
| 0x01 INIT | INIT | | 0x20 GL16 | GL16 |
| 0x02 DU | DU (flag: built auto-clean DU) | | 0x21 (HD) | built GLX16 (`create_glx16_data`) |
| 0x03 | built auto-clean DU 4-bit | | 0x40 GLR16 | GLR16 |
| 0x04 GC16 | GC16 | | 0x80 GLD16, 0xb4 REGAL | GLD16 slot; colour panel types: built regal table |
| 0x05 | DU | | 0x84 GU16, 0x06, 0xff | built from GC16_LOCAL (`create_local_data(4)`), else GC16_LOCAL |
| 0x07 | built GC16 4-bit | | 0x88 GU4 | built from GC4_LOCAL (`create_local_data(8)`), else GC4_LOCAL |
| 0x08 GC4 | GC4 | | 0x89 INPUT, 0x10 A2 | A2 (flag: built auto-clean A2) |
| 0x11 | built auto-clean A2 4-bit | | 0x90 | built auto-clean DU3, else DU |
| 0xa0 | GCC16 (absent here) | | 0xa1, 0xa2 | built (GCCU / local variants) |
| 0xb5 | as DU | | 0xb7 | built hyper table (`create_*` at init) |
| other | "This mode is not support", falls back to GC16 | | | |

Note: einkd's REGAL (0xb4) is translated to 0x40 before this lookup (`map=0x40`, measured 2026-12-06), so it uses
GLR16, not the null GLD16 slot.

Frame rate for timing: 85 Hz (`eink_fresh_hz`), so GC16 at 21–24 °C (34 frames) ≈ 0.40 s and at 15–18 °C (47 frames) ≈ 0.55 s (frame counts certain; corrected 2026-12-19: 47 frames is range 5, not 21–24 °C).
Helper for further disassembly: `work/re/kdis.py SYMBOL` (stock Image + kallsyms, not committed: it reads only local files).

## Output path to the panel (reverse engineered 2026-12-08)

Sources: disassembly of `init_eink_ctrl_data_std`, `calc_wavedata_single`, `sw_calc_regular_index_5bit`,
`decode_one_frame`, `write_rdma`, `write_rdma_idle_frame`, the ICN6211 `lcm_get_params`/`lcm_init`; DT `/eink`
timing. Helper `work/re/kdis.py`. Confidence certain for the values read, unless marked.

**The SoC display engine is a plain scanout; the e-ink TCON is software.** Every panel frame is a CPU-built
RGB888 image that the display engine (RDMA, decoupled mode) sends over DSI video mode; the ICN6211 turns it into
the parallel bus, and the panel's source/gate control lines are bits inside the image.

| Item | Value |
|---|---|
| DSI mode (`lcm_get_params`, ICN6211 board) | active **432 × 1089**, RGB888, HSA/HBP/HFP 6/10/10, VSA/VBP/VFP 6/10/10, 2 lanes, PLL 273 MHz; 85 Hz → ≈ 43.4 MHz pixel clock, ≈ 521 Mbit/s per lane (strong evidence for the rate) |
| ICN6211 init (I²C, `lcm_init`) | 0x20=0xb0 0x21=0x41 0x22=0x41 (432/1089), 0x23..0x29 = 10,6,10,0,10,6,10 (porches), 0x34=0x80 0x36=0x0a 0x86=0x29 0xb5=0xa0 0x5c=0xff 0x2a=0x01 0x56=0x90 0x6b=0x71 0x69=0x36 0x10=0x45 0x11=0xa8 0xb6=0x20 0x51=0x20 0x09=0x10, after 100 ms |
| Panel timing (DT) | line = lsl 18 + lbl 12 + ldl 362 + lel 40 = **432 clocks** (LTL); frame = fsl 1 + fbl 4 + fdl 1072 + fel 12 = **1089 lines** (FTL); 362 data clocks × 4 px = 1448 |
| Image byte 1 | source data: **4 pixels per clock, 2 bits each, MSB first** (pixel x in bits 7..6 … x+3 in bits 1..0); value = waveform drive (0 none, 1 black, 2 white) |
| Image byte 0 | unused with the 8-bit bus (`__calc_wavedata_5bit_8data`); the 16-bit variant (8 px per clock) uses bytes 0+1 |
| Image byte 2, bits 0..5 | control lines from a template (`init_eink_ctrl_data_std`), per line y and clock x: 0x04 = x < lsl in data lines (source latch, likely SDLE); 0x08 = x in [lsl+lbl, +ldl) in data lines (source data enable, likely SDCE/SDOE); 0x10 = x in [lsl+gdck_sta, +lgonl) for y < fsl+fbl+fdl (gate clock, likely GDCK); 0x20 = start pulse around lines 0–2 (likely GDSP); 0x02, 0x01 = output enables switched at the frame end (likely GDOE/SDOE). Positions certain, signal names **guesses** from standard EPD TCON signals |
| Per-pixel index | u16 per pixel, bits 0..9 = `old5 << 5 | new5` (both quantized 8→5 bit, `sw_calc_regular_index_5bit`); drive in frame f = waveform table[f][index]. The general decoder (`__calc_wavedata_5bit_8data`, unrolled, 32 px per pass) masks the index with 0x3ff and packs 4 px per clock MSB-first into byte 1, byte 0 = 0 (certain for the index, strong evidence for the pixel order). The "last image" keeps the new value quantized to 16 levels (`& 0xf0`). A separate A2/DU fast path uses an 8-bit code (bits 8..15 + bit 4) with frame-table entries 0–3 forced to 31→0, 0→31, 31→0, 31→31 (black/white shortcuts) (certain) |
| Mask | per pixel byte, 0x03 = keep the pixel's previous drive bits (pixels outside the update) |
| Frame output | ring of 10 frame buffers (`frame % 10`) + an idle frame (buffer 11, written between updates); each frame `decouple_update_rdma_config` points the RDMA at the next buffer; decoding is split over 3 threads (`decode_one_frame`) |

| Idle frame | buffer 11 is all zeros: no drive data **and no control lines** (only buffers 0–10 get the control template). After the last waveform frame the frame thread sends one idle frame, then calls `power_down_work` unless another update is pending (certain) |
| DC balance | only a counter threshold is active (`dc_count`: `dc_threadhold=100,cnt1=54000,cnt2=108000,cnt3=…`); the per-pixel DC functions (`update_dc_balance_neon`, `calc_dc_for_du/a2`, `search_index_from_dc`) have no direct callers in this build and the `dc_balance` file is not created. Balance comes from the waveforms themselves (strong evidence; a trace on the stock kernel would confirm) |
| Temperature | `eink_get_temperature_thread`, every 10 s: TPS65185 NTC (TMST1 0x0d = 0x80 starts a conversion, poll for 0x20, read TMST_VALUE) and battery temperature; panel temperature = min(PMIC, battery), battery alone if the PMIC reads 0; clamped to 1..48 °C (OED panels 1..40); a value written to debugfs `temperature` overrides it. The "x6 board" path (2200×1650, estimated room temperature) does not apply to the B6. Measured 2026-12-08: PMIC 27, battery 26.7 → driver 26 (certain) |

Consequence for a port (strong evidence): no special display hardware is needed. A standard DSI video mode
(432×1089 @ 85 Hz) through the ICN6211 plus CPU-built frames reproduces the stock output; in mainline this is the
MediaTek DSI/DRM driver + `chipone-icn6211` + an e-ink engine (kernel or user space) that page-flips one frame
per refresh. Before a first own run: compare against the stock kernel (frame buffers and TPS65185 traffic
during an update), which needs a small read-only kernel module (no `/dev/mem`: `CONFIG_DEVMEM` is off).

### Panel power (TPS65185), reverse engineered 2026-12-08 — reference only, never driven from user space

Sources: disassembly of `papyrus_probe`, `papyrus_hw_power_req`, `papyrus_hw_send_powerdown`,
`tps65185_module_*`, `set_eink_power_state`, `power_down_work`, `wait_for_eink_power_off`; DT pin states
(`dtbo_a.dts` `tps65185int/wk/pwr/vcom`). The driver is Rockchip's EBC PMIC driver (`papyrus_*`,
`register_ebc_pwr_ops`; Rockchip's GPL `tps65185.c` is a public reference) (strong evidence). Register names from the
TI TPS65185 datasheet.

| Step | What the stock driver does | Confidence |
|---|---|---|
| Probe | pin sequence wake/pwrup with 2/110/2/50/2 ms waits; reads REVID (0x10); defaults VADJ (0x02) = 0x03, UPSEQ0 (0x09) = 0xe1, UPSEQ1 (0x0a) = 0x00, DWNSEQ0 (0x0b) = 0x1e, DWNSEQ1 (0x0c) = 0x00; power-down delay thread (SCHED_FIFO 95) | certain (values); register meaning per datasheet |
| Power on (per update) | write VADJ, UPSEQ0/1, DWNSEQ0/1; ENABLE (0x01) = **0xaf** (ACTIVE, V3P3, VDDH, VPOS, VEE, VNEG; VCOM via pin); poll PG (0x0f) every 2 ms, up to 100 times, until `(PG & 0x5a) == 0x5a`; 2.5 ms; VCOM pin state; then `primary_display_start` (DSI scanout) | certain |
| Power off | `power_down_work` after the last frame: clear frame buffers, release pipes, `primary_display_stop`, then TPS65185 power down: pin state, ENABLE = **0x6f** (STANDBY instead of ACTIVE), 2 ms; waiters time out after 500 ms ("power off timeout") | certain |
| VCOM | `tps65185_module_vcom_set`: pin toggles with waits, then VCOM1/VCOM2 (0x03/0x04); our value −2840 mV (`vcom` partition) | certain (path); register encoding per datasheet |

**Observed on the device (trace module `kmod/b6trace`, 2026-12-08, two runs; logs in `work/device/b6trace-{1,2}/`)**
— confirms the tables above:

| What | Observed | Confidence |
|---|---|---|
| Power on (GC16 full refresh) | `set_eink_power_state(1)` → `power_req(1)` → SET 0x02=0x03, 0x09=0xe1, 0x0a=0x00, 0x0b=0x1e, 0x0c=0x00, 0x01=0xaf → GET PG 0x0f: 0x20, 0xa0, 0xa0, 0xa8, 0xa8, 0xaa, 0xba, 0xfa (~2.6 ms apart; total ~26 ms after ENABLE) → pin `tps65185_vcom_pins_oh` → first frame. The sequence registers are rewritten on every power on. | certain |
| Power off | idle frame (buffer 11) → `set_eink_power_state(0)` (2 ms later) → `power_req(0)` (10 ms) → pin `tps65185_vcom_pins_ol` → SET 0x01=0x6f | certain |
| Temperature read | SET TMST1 0x0d=0x80 (start conversion) → GET 0x0d=0x20 (done) → GET TMST_VALUE 0x00=0x1b (27 °C), every ~10 s, also while the rails are off | certain |
| Frames | 85 Hz (11.5–13.5 ms apart); ring buffer `frame % 10`; GC16 at 26–27 °C: 29 frames, dominant drive per frame = waveform table GC16/temperature index 8, white→white sequence exactly; DU partial update: 15 drive frames + 1 empty, each of the 116 changed pixels follows the DU table (61 white→black, 55 black→white), no other pixel driven | certain |
| Frame encoding | byte 2 (control lines) equal to the template from `init_eink_ctrl_data_std` + DT timing in every frame; byte 0 always 0; idle buffer all 0; no drive value 3 (`tools/b6trace_check.py`) | certain |
| Line length | the driver fills **368** clocks per line (1472 px = 1448 rounded up to 46×32), 6 clocks after the data-enable window; never latched | certain (observed); harmless (strong evidence) |
| Temperature range | index i for breakpoint i < t ≤ breakpoint i+1: at 27 °C (NTC 27, battery 27.5–27.6, three runs) the driver used index 8 (24..27), the known-image run excludes index 9 completely. Code (`get_waveform_data`, decompiled 2026-12-19): first i with t ≤ breakpoint i, table i − 1 (i = 0 → 0; the first empty table slot ends the search): 24 °C → 7, 25 °C → 8 | certain |

**Frame model, checked byte-exact against all four captured updates (2× GC16 full, 2× DU partial; RE step 3,
`tools/eink_frames.py verify`)** — certain unless marked:
- Layer row = DSI data line, layer column = pixel along the line, no mirroring (reconstructed GC16 image is the
  Settings screen, readable after einkd's rotation); 4 px per clock MSB first (the reversed order breaks glyphs).
- Index `(last >> 3) << 5 | new >> 3` with `last = new & 0xf0`: steady white is 30→31, black 0→0.
- The decoder emits 1472 px per line at index stride 1448: pad clocks (px 1448..1471) carry the next row's first
  24 px; last row: memory after the buffer. Only for full-width updates; in partial updates the pad clocks are 0.
- Update area: `align_area(…, 8)` → left & ~7, right | 7 (einkd 517..572 → 512..575, observed drive from 512);
  pixels outside the aligned area get no drive (buffers cleared at power off) (strong evidence: only drive-0
  pixels outside were observed).
- Known images (run 3, `work/device/b6trace-3/`): einkd full-screen GC16 from a horizontal grey ramp (A) to a
  vertical ramp (B), all 16×32 old/new level pairs: the frames built from A.pgm/B.pgm alone (einkd rotation,
  `last = A & 0xf0`, `new >> 3`, GC16 index 8) equal the capture byte for byte in all 29 frames + idle,
  except the last row's 6 pad clocks (memory after the buffer). The REGAL follow-up einkd sends (0xb4 → map
  0x40) equals the file's GLR16 table the same way (8 frames captured). So the generator is checked
  independently of the reconstruction (certain).

External cross-reference (2026-12-08): the Bigme HiBreak (MT6765) Android GSI project's HWC shim
(github.com/abhifx/Hibreak_S_BW_GSI, `hwc-shim/README.md`) uses the same update ioctl `0x40444fe4` and 68-byte
`eink_update_config` (mode +0x00, area +0x04..+0x10 inclusive in the landscape controller buffer, fd +0x28,
stride +0x38) and the same mode values (0xb1, 0xb2, 0xb3, 0x11, 0x10, HD256 = 0x800000b1): same Bigme driver
family (strong evidence). It covers the userspace commit path only (no waveform, frame or PMIC details).

Probe note: `papyrus_hw_setreg/getreg/power_req` exist twice in kallsyms (static copies of the same source in two
PMIC drivers); the TPS65185 path uses the second copy (offset from `tps65185_module_power_on`).

## Licence key

`/vendor/system/eink_key` (5,493,408 bytes, on the read-only vendor partition) is **not a cryptographic key** but a
data file in waveform format (header: `470_VSF009_HM7F01_EC103KH2C1_SC1452-KCD_TC.awf 2023.05.11.13:51`,
entropy 1.6 bit/byte) (certain for size/header).
- `eink_regal_verify` (kernel) opens the file, reads it completely into vmalloc memory and passes it to
  `EInk_Init`, which checks the header (length > 0x64, `.awf` name pattern, panel string `EC103KH2`, company
  `SYNTECH`) and loads it (strong evidence, disassembly). `is_regal_support` then reports REGAL as available.
- Missing file → "eink verify key fail" on every update; normal modes keep working, only REGAL is unavailable
  (certain, tested 2026-12-06).
- **With the file present (copied from the device's own vendor partition to `/vendor/system/eink_key` in our
  RAM rootfs): `verify eink regal ok`, mode 0xb4 → `map=0x40` (GLR16)** (certain, 2026-12-06,
  `work/device/2026-12-06_linux1/eink_regal_key.txt`).
- Assessment: a licence gate for the Regal tables (supplier check), not protection against the device owner;
  the file ships in the firmware image, presumably identical on every B6 with this firmware (guess; not
  per-device like nvdata/proinfo). Proprietary data: never commit or bundle it; our rootfs copies it from the
  device's own vendor partition at install/boot time.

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
| 28,32,36 | 0 | saturation/contrast/brightness; `eink_pre_process` overwrites each only when its debugfs global is non-zero (disassembly 2026-12-07); used only for RGB layers |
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
Names: see "Waveform mode names" below (Bigme's own constants; replaces the earlier Allwinner-based guess).
`remap_eink_mode` translates Bigme's preset codes 0xb0–0xb6 into these modes.

Buffer: legacy ION (`/dev/ion`): `ION_IOC_ALLOC` 0xc0204900 {u64 len, u64 align, u32 heap_mask, u32 flags,
u32 handle}, `ION_IOC_SHARE` 0xc0084904 {handle, fd}, `ION_IOC_FREE` 0xc0044901 (certain). libminiui uses
heap mask 0x400, flags 3 (cached), align 0x1000, then `mmap` of the shared fd.

First update (`eink_pre_process`): loads the waveform (`/data/waveform.bin`, else flash), reads
`/vendor/system/eink_key` → `eink_regal_verify`; **on failure it logs "eink verify fail" and continues**
(strong evidence) — likely only REGAL is affected. Sets VCOM through its own TPS65185 driver.
Before each update libminiui writes `1` to `/sys/kernel/debug/eink_debug/clean_a2`.

## First panel tests from our Linux (2026-12-06)

Tool: `initramfs/eink-test.c` (pushed with `tools/b6sh.py --push`), logs `work/device/2026-12-06_linux1/eink_test*.txt`.

| # | Update | Driver log | Panel (owner) |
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

**Y8 result 2026-12-06 (certain, the owner):** `frame` → black border on all four sides, box at top right; `bars` →
grey steps visible. Uniform black/white were clean before. → The panel works from our Linux with the stock driver:
ION buffer, Y8, format 1, mode 0x04, one ioctl.

## Bigme refresh presets and modes (2026-12-06)

Sources (strong evidence unless marked):
- Decompiled with jadx: `XrzSettings.apk` (`com.xrz.settings.eink.EinkCenterDialog`, `EinkHelper`),
  `/system/framework/xrz.framework.server.jar` (`DisplayPolicyService`, `DisplayPolicyController`,
  `DatabaseHelper.getPolicyByColorMode`), `framework.jar` classes5.dex (`xrz.framework.manager.EinkRefreshMode`,
  `XrzEinkManagerInternal`). Pulled to `work/apk/`, output in `work/jadx/` (both gitignored).
- Logcat while switching presets (`work/device/2026-12-06_android_logcat_modes.txt`); properties
  (`work/device/2026-12-06_android_props_{xrz,presets}.txt`).
- Kernel `remap_eink_mode` (disassembly; jump table for 0xb0–0xb6 at Image offset 0x113cd4c).

### Waveform mode names (Bigme's own constants, `EinkRefreshMode`)

| Value | Name | | Value | Name |
|---|---|---|---|---|
| 0x01 | INIT | | 0xb0 | CLEAN (kernel → 0x04) |
| 0x02 | DU | | 0xb1 | HD |
| 0x04 | GC16 | | 0xb2 | NORMAL ("Fast" in the UI) |
| 0x08 | GC4 | | 0xb3 | FAST ("Extreme" in the UI) |
| 0x10 | A2 | | 0xb4 | REGAL |
| 0x20 | GL16 | | 0xb7 | "Hyper" (UI only; kernel accepts it only if hyper is supported) |
| 0x40 | GLR16 (= Regal) | | 0x89 | INPUT |
| 0x80 | GLD16 | | 0x405 / 0x406 | HANDWRITE / RUBBER |
| 0x84 | GU16 | | 0x400 | RECT flag |
| 0x88 | GU4 | | 0x8000 | AUTO flag |

hwcomposer flags in the upper bits: 0x80000000 = DITHER_256_EFFECT (so "HD 256" = 0xb1 | 0x80000000),
0x40000000 / 0x60000000 = dither picture 1/2, 0x20000000 = dither text, 0x00020000 = force refresh,
0x00800000 = auto dither, plus flags for handwriting, home, input method, logo, overlay, cursor.
This corrects the earlier Allwinner-based guesses (0x88 is GU4, not CLEAR).

### Image processing: contrast, brightness, colour enhance (SurfaceFlinger, 2026-12-13)

Not in the kernel: Bigme's SurfaceFlinger (`SkiaImageProcesser`, called at the end of `drawLayersInternal`)
draws a runtime shader over the whole composed frame when `vendor.xrz.enable_gpu_image_process` > 0 and one of
`vendor.xrz.global_contrast` / `global_color_enhance` / `global_brightness_level` > 0 (code, certain; that every
frame is GPU-composed on the B6 is strong evidence, not checked on screen). Shader (`colorMode` 0 on the B6):
contrast c > 0: `g = mix(1.5 b, b, lum)` with `b = max(0.5, 1 − c/100)`, `rgb = 1 − (1 − rgb)^g`; brightness
k > 0: `rgb = rgb^(1.001 − k/100)`; colour enhance ("saturation") > 0: HSL step (no-op on grey), then the
64³ colour table `/system/etc/g_c001` (512×512 BMP, 8×8 tiles, nearest samples, linear between two blue
tiles; `g_c002` only for colorMode 2). The driver converts to grey with (306 R + 601 G + 117 B + 512) >> 10.
`DisplayPolicyController.applyDisplayPolicy`: contrast only with `isContrastSetting` = 1 (set for every app by
the Eink Center and the initial policy); colour enhance forced 0 in refresh modes 178/179 (Default, Video).
Effective: Magazine colour enhance 80, Comic contrast 90 + colour enhance 90, Default/Video nothing. Model
`tools/bigme_image.py` (grey 128: Magazine → 111, Comic → 63); einkd applies the same table per app
(`policy_lut`; table from `/usr/share/b6/g_c001`, Bigme data, not in git; negative contrast/brightness and
dark/bleach are own extensions).

### Eink Center: two levels

1. **Preset** (`DisplayPolicy` "colour mode", per app): Default / Comic / Magazine / Video / Custom.
   `DatabaseHelper.getPolicyByColorMode` takes the values from system properties:

| Preset | Refresh mode | Contrast | Colour enhance | Anti-flicker | Auto clean | Source |
|---|---|---|---|---|---|---|
| Default | per-app default; system default 178 = NORMAL ("Fast") | 0 | 70 | 1 | 1 | default policy list, `ro.vendor.xrz.default_*` |
| Magazine | 0x800000b1 = HD 256 | 0 | 80 | 0 | 0 | `sys.maga_*` |
| Comic | 180 = REGAL | 90 | 90 | 0 | 0 | `sys.comic_*` |
| Video | 179 = FAST ("Extreme") | 0 | 80 | 1 | 1 | `sys.video_*` |
| Custom | user choice (below) + all sliders | | | | | per-app database |

2. **Refresh mode** (only selectable under Custom; `checkRefreshMode` allows exactly these five):

| UI name | Value | UI description | Kernel mode (`remap_eink_mode`, panel type 0) |
|---|---|---|---|
| HD 256 | 0x800000b1 | Static Reading/Image Viewing (Sharp Display + Slight Flicker) | 0x21 (if `disable_glx16` = 0), else GU16 0x84; plus delayed GC16 clean |
| Regal | 0xb4 | Tap-to-Turn/Static Magazines (Sharp Display + Partial Flicker) | GLR16 0x40 |
| Fast | 0xb2 | Scrolling/Web/Comics (Minor Ghosting) | DU 0x02 |
| Extreme | 0xb3 | High-Freq Scrolling/Videos (Light Ghosting + Fast Speed) | A2 0x10, or 0x11 if `is_support_4bit_mode` |
| Hyper | 0xb7 | High-Speed Videos/Ultra-High-Freq Switching (Moderate Ghosting + Fastest Speed) | 0xb7 unchanged (guess: driver-internal fast mode) |

Measured hwcomposer commits (logcat, certain): Fast → `mode=b2,dither=3`; HD 256 → `mode=b1,dither=4` and
after a few s "handle delay clean" → `mode=4` (GC16) full screen; Regal → `mode=b4,dither=0`;
Extreme → `mode=b3,dither=3`. All commits were full screen (`update_area=(0,0,1447,1071)`), `format=0`; the
kernel only drives changed pixels. The order the owner remembered (Default, Comic, Magazine, Default, Custom)
does not match the logged order (Default → Magazine → Comic → Video → Default, both rounds); the code mapping
above is authoritative.

**Regal needs the licence key** (strong evidence): the kernel's `is_regal_support` checks
`/vendor/system/eink_key` ("eink verify key fail" on our Linux). Without the key in our rootfs, Regal/GLR16 may be
unavailable or fall back. Key handling: `docs/safety.md` (never commit).

#### Modes compared on the panel from our Linux (2026-12-06)

`eink-test -m <mode> -d <dither> -p rbars`, then `-p bars` (every pixel changes), eink_key present.
Logs: `work/device/2026-12-06_linux1/eink_mode_*.txt`, `eink_regal_key.txt`. Observations by the owner.

| Bigme mode | Sent | Kernel `map=` (certain) | Observed |
|---|---|---|---|
| Regal | 0xb4, dither 0 | 0x40 GLR16 | 16 grey bands correct |
| HD 256 | 0xb1, dither 4 | 0x21 (so `disable_glx16` = 0) | ≤ 1 s; bands update individually, each flashes white then settles; 16 levels |
| Fast | 0xb2, dither 3 | 0x02 DU | much faster, whole screen at once, no white flash; darkest two and lightest two bands look identical (DU = black/white + dither) |
| Extreme | 0xb3, dither 3 | 0x10 A2 (so no 4-bit mode) | looks like Fast for a single still image; difference expected in latency and ghosting during scrolling/video (owner, from Android use) |
| Hyper | 0xb7, dither 3 | 0xb7 → `[Eink]This mode(0xb7) is unsupport`, update rejected (`ret = -1`) | no change; Hyper is not supported by this kernel/panel (whether Android hides or rejects it: not checked) |

With Fast/Extreme the log shows `auto_clean(0, 1, 0)`; no kernel-initiated clean was seen within 6 s, so the
delayed GC16 clean seen on Android comes from hwcomposer ("handle delay clean"), not from the driver
(strong evidence). Per-update frame statistics (`total=`) only appear at higher `print_level` (currently 0).

## How Bigme cleans the screen (analysis 2026-12-07)

Sources: `hwcomposer.mt6765.so` disassembly (symbols present: `CommitPolicy::*`, `OverlayEngine::triggerEink`),
`libXrzFramework_runtime.so`, kernel `Image` + kallsyms, Android logcat `work/device/2026-12-06_android_logcat_modes.txt`.

- **"Auto clean" is the driver's `clean_a2` switch**, not a delayed GC16. `XrzEinkManagerInternal.setAutoCleanEnable`
  sets `vendor.xrz.auto_clean_enabled` and calls `nativeSetAutoCleanEnable`, which writes 1/0 to
  `/sys/kernel/debug/eink_debug/clean_a2` (strong evidence: the writer at 0x4fe0 opens that path; its JNI name is
  inferred from the order). Kernel: the write stores a flag (`set_clean_a2_mode`); `get_clean_a2_mode(mode)` is
  on for kernel mode 0x21 (HD) always, otherwise flag && `is_clean_mode(mode)` = DU 0x02/0x03, A2 0x10/0x11,
  0x89/0x90/0xb7 (certain). The clean itself is driver-internal (`create_auto_clean_data*`, `sw_calc_clean_a2_*`,
  `eink_clean_thread0`; not read further). `__queue_image` forces the flag on for modes 0xb6 and 0x89 (INPUT).
  On our Linux `clean_a2=0` (never set).
- In hwcomposer, auto clean only matters for layer modes 0xb2/0xb3 (Fast/Extreme): then partial-rect commits
  are disabled ("disable rect commit, reason: auto clean"), so every commit is full screen (certain).
- **Delayed GC16 ("trigger clean delay" / "handle delay clean") happens only after a mode change from a fast mode
  (0xb2/0xb3/0xb7) to another**: armed in `triggerEink`, fired via a Looper message after the frame's delay (400 ms
  if none). Logcat: 3 occurrences, each right after Fast → HD/Regal, GC16 full screen 415–431 ms later; hundreds
  of Default (0xb2) commits with no GC16 at all (certain for that log).
- **Refresh every N (`vendor.xrz.clean_frequency`)**: `needCleanScreen` counts a commit only if its dirty area is
  ≥ 40 % of the screen (`countFlushLimit`, constant 0.4) and ≥ 800 ms after the last counted one; clean when the
  count reaches N; a GC16 commit resets it (strong evidence).
- Magazine/Comic: no hwc clean. HD gets the driver clean anyway (0x21); Regal (0x40) gets none.
- App refresh hints: hwcomposer commits per layer mode; Android apps cannot request GC16 flashes this way.

## Where the other settings go (`DisplayPolicyController.applyDisplayPolicy`)

| Setting | Goes to | Notes |
|---|---|---|
| Refresh mode | `nativeSetLayerRefreshMode(pkg, mode)` → hwcomposer per layer | only if `is_refresh_setting` = 1 |
| Full refresh frequency | `vendor.xrz.clean_frequency` | hwcomposer: GC16 clean every N updates (guess) |
| Contrast | `vendor.xrz.global_contrast` | only if `is_contrast_setting` |
| Colour enhance | `vendor.xrz.global_color_enhance` | forced 0 in Fast/Extreme |
| Brightness level | `vendor.xrz.global_brightness_level` | |
| Dark level | `persist.vendor.xrz.global_dark_level` | |
| Text enhance | `vendor.xrz.global_text_enhance` | 0 in Extreme |
| Anti-alias | eink manager (native) | only in Fast (0xb2) |
| Auto clean | `vendor.xrz.auto_clean_enabled` + native | |
| Anti-flicker ("Smart refresh") | `vendor.xrz.anti_flicker_enabled` → hwcomposer → `eink_debug/anti_flicker` | |
| Scroll flip | `vendor.xrz.scroll_flip_type` | `vendor.xrz.is_scrolling` set from touch tracking |
| Bleach (bg / icon / text) | settings provider → app rendering | Android-only UI feature |

Contrast, colour enhance, brightness, dark level and text enhance are image processing before the update
ioctl. They are not in hwcomposer's strings; the consumer is probably SurfaceFlinger/RenderEngine on the
system partition (`vendor.xrz.enable_gpu_image_process` = 1) — not verified. For our Linux these are
optional and can be done on the CPU in the display service.

## Display service einkd (2026-12-06)

**Superseded 2026-12-07 by einkd v2, a display server with surfaces, composition and input routing
(`docs/user-environment.md`, "einkd v2").** The panel path below (merging, modes, profiles, delayed clean,
double buffering) is unchanged in v2. Kept for the record:

`einkd/` (static C, no dependencies): shared portrait canvas `/dev/shm/einkd.canvas` (1072×1448, Y8, soft keys
at the bottom), update requests over the datagram socket `/run/einkd.sock` (`einkd/einkd.h`), CLI `einkctl`.
einkd merges requests (20 ms quiet / 100 ms max), rotates the region into one of two alternating ION buffers
and sends one update ioctl with Bigme's codes (fast 0xb2/3, extreme 0xb3/3, hd 0xb1/4, regal 0xb4/0, gc16 0x04/0).
Profiles after the presets: default = fast, magazine = hd, comic = regal, video = extreme; delayed GC16 clean of
the area drawn since the last clean after 2 s (default, magazine) / 3 s (video) / off (comic). Regal falls back
to hd without `/vendor/system/eink_key`. Self-test: `tools/tests/test_einkd.py`.

Verified on the panel 2026-12-06 (owner, `work/device/2026-12-06_linux1/einkd_first.txt`): startup GC16 white;
`einkctl fill 0 100 100 400 300` → black box at the top left in portrait, correct size; erase/redraw in fast, then
the automatic clean ~2 s later (box briefly white, then back). Canvas orientation confirmed (certain).

### einkterm (2026-12-06)

`einkd/einkterm.c`: runs a command (default `/bin/sh`) on a pty, VT100 subset (cursor movement, erase,
insert/delete, scroll region, inverse, DSR/DA replies, UTF-8), draws into the einkd canvas with a PSF1/PSF2
console font scaled by an integer factor; one einkd update per batch over the changed rows (mode = profile).
Input for now: FIFO `/run/einkterm.in` (`printf 'ls\n' > /run/einkterm.in`) or stdin if it is a tty.
Font: not committed; e.g. `zcat /usr/share/kbd/consolefonts/Lat2-Terminus16.psfu.gz` (8×16, ×2 = 16×32 →
67 columns × 45 rows). Larger native fonts: `terminus-font` package (`ter-v32n`).
Verified on the panel 2026-12-06 (owner): BusyBox banner, `uname -a` and `ls -l /` output readable at scale 2.

### einkkbd: on-screen keyboard (2026-12-06)

(Since v2 part of einkterm: `einkd/kbd.h`; einkd delivers the touches.) `einkd/einkkbd.c`: keyboard in the bottom 416 px (4 rows of 104 px, from y = 1032), layers abc / 123 / #+=,
one-shot Shift and Ctrl, auto-repeat for Bksp and arrows; soft keys (left → right) Esc, Tab, Up, Down, Ctrl-C.
Writes into einkterm's FIFO; einkterm runs with `-H 1024` (67 × 32). Key press shown inverted for 150 ms (fast).
Touch: `fts_ts_b6` reports X 0..1072, Y 0..1448 (EVIOCGABS) = canvas pixels 1:1 (certain). It **repeats
`ABS_MT_TRACKING_ID` in every report (~10 ms) while the finger is down**; a new touch is the change from −1 to
≥ 0 (the first version counted each report: 7 characters per tap). Verified by the owner 2026-12-06: typing works,
one character per tap.

## Stock A2 and dither type 3 (trace 2026-12-13)

Captures: `b6trace` on V1, `eink-test -p file:` with known layer images (A = grey ramp, B = 90° ramp, C =
black/white checker), logs and frames in `work/device/2026-12-13_a2cap/` (not in git). Disassembly:
`dither_process`, `dithering_Y8_to_Y1`, `thread_para_init`, `d_thread_0`, `err_dither_final`, `need_dither_again`.

| Finding | Confidence |
|---|---|
| A2 (0xb3 → map 0x10, `clean_a2` = 0): 8 frames at 27 °C. The frames equal the general model (index `(last >> 3) << 5 \| new >> 3`, the file's A2 table) **after** the new image is dithered; no separate fast path is visible in the frames. Byte-exact for three full-screen updates (ramp → ramp, ramp → checker, checker → ramp; `tools/eink_frames.py verify --dither3`) | certain |
| `dither_process` types: 1 = threshold 160; 2 = 512 × 512 blue-noise table; 3, 4, 6, 7, 8 = `dithering_Y8_to_Y1` (jump table: 3 = 1-bit, 4 = 16-level for HD, others not read). A2's default type is 3 (`dither=0(def=3)` in the log: dither 0 still dithers) | certain |
| Type 3 without anti-flicker: Atkinson in layer order, `v = pixel + err` (int16), white (written as **240**) if `v >= 150`, `e = (v - out) >> 3` to x+1, x+2 / x−1, x, x+1 (next row) / x (row after). Error buffer: flat int16, `3·1448 + 48` entries, row r at `(r % 3)·L`, `L = x1 − x0 + 17`, pixel x at `x + 1` (absolute x: rows overlap for partial areas). Every pass starts 3 rows early (error only) | certain |
| Full-screen areas: four threads, row bands `[y0, y0+h/4)`, `[…, y0+h/2)`, `[…, y0+3h/4)`, `[…, y1]`, each with a zeroed buffer; the seam pass `err_dither_final` does not reach the frames. Other areas: one pass | certain (full screen); strong evidence (partial: code read, frames not matched, below) |
| With anti-flicker on, type 3 takes a second branch: `v = s/2 + s/4 + (s + t)/8 + err` with a second image t (not identified) | certain (code), not modelled |
| GC16 after a dithered update: full-screen GC16 updates (dither 0) after a dithered full-screen update came out black/white. Mechanism (2026-12-13, certain): a mode-4 job inherits the last job's dither (`do_effect_process`, see "Stock mode pipeline"), not `need_dither_again` | certain |
| Partial A2 (area (101,203)–(700,650), `clean_a2` 0, anti-flicker 0, after a dithered GC16): 29 frames, not the A2 table. Explained 2026-12-13: the dither history requeued it as 0x84 with dither 6 ("Stock mode pipeline") | certain |
| `clean_a2` = 1: A2 maps to 0x11 (built auto-clean A2, 30 frames) | certain |

Mainline (state 2026-12-21): einkd sends its updates as "eink stock" requests and the kernel's stock engine
(`mainline/eink/eink_stock.c`) does the rest as the stock driver: dither types incl. the anti-flicker variants of
3 and 8, the dither history (`need_dither_again`: A2 inside a GC16 entry with the same dither → GU16, the
29-frame "partial A2" above), clean modes dropping to the plain path for a partial area, the built auto-clean
tables (`test_eink_stock_c.py`: C = Python model = stock snapshots). einkd's own type-3 dither is used only on
kernels without the property (waveform `a2` / `du`). Not ported: the 5-bit A2 clean core (no preset reaches it;
einkd sends clean Fast/Video updates as whole-layer jobs, as Bigme's hwcomposer does); not exact: a partial
type-3 dither with anti-flicker (model ~80 %, needs a clean-off + anti-flicker custom policy).

## Stock mode pipeline (decompiled + traced 2026-12-13)

Sources: Ghidra headless decompile of the stock `Image` with kallsyms labels (666 functions, `work/re/decomp/`,
not in git); read-only V1 traces: `kmod/b6wftab` (the driver's own tables through `get_mode_virt_address` /
`get_mode_data_size`, `work/device/2026-12-13_wftab/`), `kmod/b6pathtrace` (kprobe call order of 125 driver
functions, `work/device/2026-12-13_pathtrace{,2}/`). Reference model: `tools/eink_stock.py`.

### Path per Bigme preset (traced, certain)

| Preset (layer mode, dither) | `clean_a2` | Kernel mode | Per-pixel path | Table |
|---|---|---|---|---|
| Default (0xb2, 3) | 1 | 2 | `sw_calc_clean_mode_mp` → `sw_calc_clean_du_slow_5bit`, **several passes** of the same job | 2 with clean flag (built) |
| Default, partial area | 1 | 2 | plain index (`sw_calc_index_for_5bit_neon` / overlap path) | 2 (file DU) |
| any 0xb2 | 0 | 2 | plain index | 2 (file DU) |
| Video (0xb3, 3) | 1 | 0x11 | `sw_calc_clean_mode_mp` → `sw_xrapid_4bit_af` (anti-flicker 1) / `sw_xrapid_4bit` (0), several passes | 0x11 (built, 4 bit) |
| Video, partial area | 1 | 0x10 | plain index | 0x10 (file A2) |
| any 0xb3 | 0 | 0x10 | plain index | 0x10 (file A2) |
| Magazine (0xb1, 4) | any | 0x21 | `sw_calc_clean_mode_mp` → `sw_calc_glx16_mode`, one pass | 0x21 (built GLX16) |
| Comic (0xb4, 0) | any | 0x40 | `xrz_eink_regal_process`, then plain index | 0x40 (file GLR16) |
| 0xb0 | any | 4 | plain index | 4 (file GC16) |
| 0xb7 (Hyper) | any | — | rejected before `__queue_image` | — |

`sw_calc_clean_mode_mp` splits the area into 6 row bands (5 worker threads + caller), each through
`sw_calc_clean_mode_core_func`, which dispatches by mode: 2 → `du_slow_5bit` (or `core_func_v4_fast` when
`is_fast_update`), 3 → `core_func_v4[_fast]_4bit`, 0x10 → `xrapid_mode_v4[_fast]`, 0x11 → `sw_xrapid[_fast]_4bit
[_af][_clr]` (`_af` = anti-flicker byte of the job, `_clr` = format 6), 0x21 → `glx16_mode`, 0x89 →
`clean_input_mode_b`, 0x90 → `du3_index_core_func` (certain, code + trace). The B6 driver runs with max fps 15
(`+0x84`), so these are the branches taken (strong evidence: trace shows `du_slow_5bit`, `xrapid_4bit_af`).

### Built tables (certain: all frames byte-exact vs the stock driver, `tools/eink_stock.py tables`)

At waveform load the driver builds from the file's DU block: A2 auto clean (0x10 clean, 5 bit), DU auto clean
(2 clean), the same two as 4-bit tables (0x11, 3), DU3 (0x90 clean); from GC16: GLX16 (0x21). Frame counts per
temperature range n of DU: A2 variants `max(2n/7, 4)`, DU variants `max(7n/10, 7)`, the header one less (the last
written frame is empty); DU3 `3n/5 + 1` (min 4). Drive per cell (old a, new b) and frame f: direction 1 if b < a
else 2, active while `f < ((|a−b|)·m + 15) / 30` (4 bit: `+7 >> 4`), capped at m−1. GLX16 = GC16 with the
diagonal changed: (i,i) = 0 for even i, = (i, i−1) for odd i. Every other mode reads the file block unchanged
(0x84/6 share one block; 5/8/0x88/0x90 = DU; 0x89 = A2; 0xa0 = GC16).

### Mode and dither rules (certain unless marked)

- `remap_eink_mode`: 0xb0 → 4; 0xb1 → 0x21 (0x84 with `disable_glx16`); 0xb2 → 2; 0xb3 → 0x11 with 4-bit
  support, else 0x10 (traced: 0x11 when `clean_a2` = 1, 0x10 when 0); 0xb4 → 0x40; 0xb6/0x89 → 0x10 with auto
  clean, else 2. Timers: a job of mode 5/6/0x10/0x89 arms a 3 s "fast" window in which 0x21/0x40/0xb4/0x80 become
  0x484 (GU16 slot of 0x84); 5/6 arm a 3 s window in which 0x11 → 0x10 and 3 → 2.
- Clean modes with a partial area drop to the 5-bit file table: 3 → 2, 0x11 → 0x10 (traced).
- Default dither (`get_default_dither_type`): 2/3/0x10/0x11 with dither 0 → 3; 0x89 → 3; 0x90 → 8 with auto
  clean, else 3; `global_dither` overrides.
- **Dither history → GU16 instead of A2** (`need_dither_again` + `eink_pixel_process_thread`; code + capture): the
  driver keeps the last 10 updates (area, mode, dither). A job of mode 0x10/0x11 whose area lies inside an entry
  with the same dither whose mode was GC16 (4 or 7) is **requeued as mode 0x84** with the job's own dither (6
  only when the job had dither 0; type 6 is a no-op on this panel type), clean flag cleared; 0x90 jobs get dither
  8 instead. Capture (V1 2026-12-13): first Video update after a GC16 with dither 3 → one 0x84 pass, index =
  plain 5-bit index of `dither3(new)`, byte-exact on every pixel. This explains the 29-frame "partial A2" above.
- **GC16 inherits the last dither** (`do_effect_process`, code + capture): a mode-4 job takes the dither of the
  last processed job (global `cc60`) instead of its own when that is non-zero. Bigme's delayed GC16 clean after a
  Default/Video page is therefore dithered like the page (type 3). Captures sent as GC16 with dither d after one
  dither-1 update all came out as type 1.
- First update after boot: forced to mode 4 full screen (`__queue_image`).
- DC counter (`sw_calc_index`): every clean-path pass counts; at 54000 the job is forced to GC16 (mode 4), at
  108000 to INIT (mode 1), then the counter restarts (`dc_threadhold=100,cnt1=54000,cnt2=108000`).

### Per-pixel clean paths (verified against the stock driver 2026-12-13)

Oracles: `kmod/b6idxsnap` (kretprobe on `sw_calc_index`: per pass the finished index buffer, "last", the new image
and both clean-state buffers; `work/device/2026-12-13_vidsnap/`, `2026-12-13_hdcap/`), `kmod/b6trace` frame
captures. Models: `tools/eink_stock.py` (Python, stdlib) and `mainline/eink/eink_stock.c` (the kernel's fast path,
same results; `tools/tests/test_eink_stock_c.py`).

- **Pass count** (`__queue_image`, certain: code + captures): a job is run as N passes of the same image; N = 4 for
  modes 2/3 with the clean flag (Default), 8 for 0x10/0x11 with clean (Video), 1 for 0x21 (HD), 10 for 0xb7 with
  clean. Every pass recomputes the index from the previous pass's codes and outputs the whole table (0x11 at range
  7: 4 frames), so a Video update is 8 × 4 frames, a Default update 4 × 11. The count is fixed: passes run even when
  no pixel is mid-sequence (capture: passes 5–8 of a second Video update all 0x00/0xff).
- **Index buffers**: two, toggled per pass (`cur` = byte +0x35c); a pass reads the other buffer as "prev" (the last
  pass's codes). Default writes 5-bit u16 indices, Video one byte per pixel (old4 << 4 | new4, in the first W·H
  bytes of the u16 buffer).
- **HD (`sw_calc_glx16_mode`)**, byte-exact (interior 1545080/1545080 in 3 captures, as drive-sequence classes):
  4-bit grey of old and new; unchanged grey with a changed 4-neighbour → odd 5-bit target `2n+1` (re-drive through
  the GLX16 diagonal), else `2n`; "last" stored as target << 3, written in place while the bands run. Columns
  x < 2, x > W−3 and rows 0, H−1 are not written: they replay the index of 2 updates earlier (ping-pong buffers,
  `sync_last_index_buffer` / `backup_ping_pong_index_buffer`; border 7176/7176). Dither type 4 (Magazine) =
  Atkinson on 4-bit levels (`tools/eink_stock.py dither4`), verified the same way.
- **Video (`sw_xrapid_4bit_af`, af = anti-flicker byte of the job; `sw_xrapid_4bit` without the blend)**,
  byte-exact (codes, "last", 4-byte state; every interior pixel from pass 5 of a capture on, all passes of a
  capture whose rings were settled):
  - Dither per pass, inline: `v = n/2 + err + n/4 + (last + n)/8` (af; plain: `n + err`), white (0xf0) if
    `v > 0x95`, error `(v − out) >> 3` to right, right+2, the three below and two below (s16 arithmetic). Error
    ring per row band: 3 rows of W+16 s16 in a buffer that lives across calls; each call clears only 2 rows, and
    the current row's pending errors are kept in registers and never written back, so the uncleared row carries
    state from the band's previous pass. Bands start 3 rows early (warm-up: dither only); the warm-up reads the
    band above's "last" before that band rewrites it (the threads run in parallel: model = bands bottom-up).
  - State machine on code = `last | out nibble` (0x00, 0x0f, 0xf0, 0xff), the previous pass's code at the pixel
    (S) and its 4 neighbours, 4 bytes per pixel at +0x3d8: [0] signed DC accumulator (± `dc_threadhold` 100),
    [1] direction run (+ towards white, − towards black), [2] direction flips (cleared when the job's 5 s pause
    flag is set; < 11 flips → fixed ±20 instead of the table's net drive), [3] two nibble counters (pending
    clean steps). Cleaning codes: 0xf2/0x2f (one more pulse after a transition), then 0xf1/0x1f; 0xf4/0x8f when
    a 4-neighbour is in 0xf2/0x2f. The accumulator adds the table's net drive of the chosen code
    (`get_valid_Q_from_index`: +1 per frame towards black, −1 towards white; range 7: 0xf0 +4, 0x0f −4, 0x3f −4,
    0xf3 +4, 0x8f −2, 0xf4 +3); past ±100 the pixel holds (0x00 / 0xff).
  - Effect: each of the 8 passes re-dithers the same picture with the previous output blended in, a temporal
    dither that settles within the update; pixels that changed get one extra pulse, and their neighbours too.
- **Default (`sw_calc_clean_du_slow_5bit`)**, byte-exact (every interior pixel of every pass, 2 captures): no
  dither in the pass (the input is already dithered type 3); "last" := new; 5-bit code `old4 << 6 | new4 << 1`.
  White→black 0x3c0 adds net(0x3c0) unless the accumulator is above +100 (then 0: hold); black→white 0x1e likewise
  (reset to 0 at ≥ +100, 0x3de hold below −100). Unchanged black (0) with prev 0x3c0 → 0x280 (one more pulse),
  with a 4-neighbour in 0x3c0/0x1e → 0x1c0; unchanged white (0x3de) with prev 0x1e → 0x15e, neighbour → 0x21e.
  Net drives at range 7 (table 2 clean): 0x3c0 +11, 0x1e −11, 0x15e −8, 0x280 +8, 0x21e −6, 0x1c0 +6. Grey
  transitions keep their plain index.

- **Comic (0xb4 → 0x40, `xrz_eink_regal_process` = `eink_process_neon` on the B6)**, byte-exact on all
  1,552,256 pixels: on the raw 8-bit new image, for pixels ≥ 0xe8 in both last and new (rows 1..H−2,
  columns 1..W−2): more than 2 of the 4 directions with a dark (< 0xe8) neighbour in last or new → 0xe8; else no
  dark new-image neighbour but a dark last-image neighbour → 0xf8. Then the image is masked to 4 bits
  (`eink_regal_process`: `& 0xf0`), plain index on the GLR16 table, last := result. (`restore_regal_index` has
  no caller.) Model `tools/eink_stock.py regal`.
- **Dither types** (`dither_process` / `dithering_Y8_to_Y1`; GL16 captures, A ↔ B, full screen, all byte-exact
  where marked): 0 none (index of `new & 0xf0`, exact); 1 threshold `< 0xa0 → 0, else 0xff` (exact); 3 = the
  Atkinson-like A2 dither (exact); 3 with anti-flicker (`eink_debug/anti_flicker` = 1, Default and Video):
  `v = b/2 + err + b/4 + (hist + b)/8`, white if `v > 0x95`, the output also written to a global history image
  (zero at boot, kept across updates; exact for full-screen updates with a known history); 4 = Magazine (exact);
  6 = only an error message on this panel type (no dither). 2, 7, 8 (2026-12-13, captures g2/g7/g8 byte-exact,
  `tools/eink_stock.py dithercheck`): 2 = shift (v+8 for 0x80..0xf7, v−8 for 9..0x7e), then for 0x10..0xf0
  white if `map[(y&511)*512 + (x&511)] <= v`, else `v & 0xf0`; the map is 512×512 bytes in the stock kernel
  (each value 1024 times; `tools/b6_dither2.py`, firmware `b6/dither2.bin`, never in git). 7 = error diffusion
  to 4 levels (`(v>>6)*80`, 0xff → 0xf0), one call with an exclusive end row (last row raw). 8 = 3 levels
  (≤ 0x66 → 0, < 0x9a → 0x70, else 0xf0), full screen 4 bands, partial one call; with anti-flicker the
  register loop of type 3 without warm-up rows. Partial areas: type 3 one call, last row raw (g3p exact);
  type 4 threads take their bands from the update rect but the main thread always starts at row 804 (g4p
  exact; an area starting below 804 races in stock). Partial type 3 *with* anti-flicker is not resolved
  (~80 % match); Bigme never produces it (anti-flicker presets commit full screen), einkd neither.
  Bigme's UI never selects 2/7/8: the Eink Center offers only the five refresh modes, the hwcomposer sends
  the mode's dither (3/4/0) and clears 4 outside GC16/GU16/HD. On Debian they are an own per-app setting
  (einkd `dither=1..8`, overlay row "Dither").
  **Refinements over stock on mainline (2026-12-18, "eink stock" bits 20/21, `mainline/drivers/mtk_eink.c`):**
  bit 21 = a GC16 keeps the dither sent with it (`own_dither` in `eink_stock_plan`; the stock rule gives a GC16
  the last job's dither, so a full refresh after Fast/Default updates is drawn 1 bit, Atkinson: the "black/white
  GC16" finding above). einkd uses it for the sleep screen: one GC16 with dither 4 (16 greys, error diffusion),
  whatever mode the app is in (`EINKD_SLEEP_MODE=gc16|hd|regal|app` in `/etc/default/einkd`; hd/regal = flash and
  a pass in that mode; app = as the app sends it; since 2026-12-19 also `einkctl sleep-mode` and Settings →
  Display and light, stored in einkd's policy file as `!sleep`, which wins over the environment). Checked on the device: `b6eink/last` "stock 0x200404 mode 0x4
  dither 4". Bit 20 = flash-then-mode as one request (GC16 flash of the area, then the request's mode, chained):
  einkd's full refresh in a grey content mode (HD, REGAL) was two commits, and the mode pass was lost when the
  flash was still waiting (a pending flash is never replaced by a non-flash request).
- **Video without anti-flicker** (`sw_xrapid_4bit`): byte-exact from the second pass of a capture (range 8).
- **Passes vs new updates** (code read, strong evidence; not traced): after each pass the pixel thread calls
  `eink_ring_buffer_release_node`, which decrements the job's pass count (node +0x1c) and leaves the job queued
  until the count is below 2. `__get_current_image` walks the queue and calls `try_to_merge_image` on neighbours:
  the newer job (higher sequence number) absorbs the older one when both have the same mode word and the same
  anti-flicker byte (+0x7a), the mode is not 4/5/6, the areas pass `rect_merge_check` (or the older mode is 2/5)
  and the newer area includes the older (`rect_include_judge`). The merged job keeps the newer job's full pass
  count, its area becomes the union, collision bits are ORed; the older job is freed with its remaining passes.
  Without a merge the older job runs its remaining passes first. Effect: while content keeps changing (scrolling,
  video) each new picture starts at the next pass boundary and the clean tail only completes once the content
  stops; there is no separate repaint.

Open: the 5-bit A2 core (`sw_calc_clean_a2_core_func`, mode 0x10 clean, not used by the presets on the B6); a
trace of the merge rule under rapid updates.


## Ghosting and stray images (2026-12-07)

Logs: `work/device/2026-12-07-einkd-zones-v.log`, `-restart-dmesg-full.log`, `-reboot-koreader.log`,
`-cleana2-ab.log`. Photos (gitignored, project folder).

- **Many small updates in a row:** a GC16 request in a gray content mode (REGAL/HD) queued its follow-up
  right behind it; the mode switch flushed every rect alone. One Settings list page = ~12 GC16 + 12
  REGAL updates, each a black flash (certain, einkd log). Fixed in einkd: GC16 rects merge, one
  follow-up for their union. A grey block with part of a button, shifted ~300 px, appeared in a strip
  no update ever covered (certain from the log): the driver drew it itself; with the merged updates it
  is gone (panel, the owner 2026-12-07). Cause inside the driver unknown (guess: many queued updates).
- **Stretched copies of KOReader's UI after its start:** einkd's focus GC16 showed the new app's surface
  before its first frame; KOReader's unfinished frame (stretched ~1.35x across, ≈ 1448/1072: laid out for
  the other orientation, guess) stayed as a ghost under the first real frame in DU. Fixed: the focus
  GC16 waits for the app's first damage (at most 2 s). Verified on the panel.
- **M4U translation faults** (`port=DISP_RDMA0, mva=0x0`) come during e-ink updates, about one per app
  switch, also right after a fresh boot and with `clean_a2` on or off (certain, A/B log). Our dma-bufs
  are not among the mapped areas (copied in the ioctl). Not linked to any visible fault: after both
  fixes the panel is clean with the faults still there (strong evidence). Unknown whether Android shows
  them too.
- `anti_flicker` and `clean_a2` (both on in Default) are not the cause: with both fixes the panel is clean
  with them on (panel 2026-12-07). Bigme's hwcomposer still sends only full-screen commits while auto
  clean is on; einkd sends partial rects. No visible problem from that so far.

## Open questions

1. ~~`eink_update_config` layout and ioctl numbers~~ recovered and **verified on the panel** 2026-12-06 (Y8).
2. Does the driver refresh on its own from the framebuffer, or only on explicit
   update ioctls? (Explicit ioctl works; fb0 path untested.) Number of distinct grey levels per mode: not measured.
3. What `eink_key` contains; enforcement: verify failure is non-fatal in `eink_pre_process` (strong evidence).
4. Waveform "decryption" scheme (only needed for a non-stock kernel).

## How Bigme draws the Eink Center dialog (analysis 2026-12-07)

Sources: jadx `com.xrz.settings.eink.EinkCenterDialog`, its layout `dialog_eink_center.xml` and drawables,
Android logcat `work/device/2026-12-06_android_logcat_modes.txt` (20:24:41–46, a `com.xrz.settings` window of
type 2003 over the launcher).

- An ordinary Android dialog window: `TYPE_SYSTEM_ALERT` (2003), gravity bottom, closes on a tap outside
  (certain). No refresh call on open or close; only the "refresh" icon (`FrameworkHelper.forceRefresh`) and the
  auto-clean switch (`forceGlobalRefresh(4)`) request one (certain).
- Open and close are each one normal hwcomposer commit: `mode=b2` (Fast = DU, dither 3), full screen (auto clean
  disables rect commits), dirty ratio 0.52 on open; no GC16 before or after (certain for that log; the app below
  was the launcher in Default). The cleaning comes from the driver's `clean_a2` (auto clean on).
  Over a Comic/Magazine app (auto clean off) not observed.
- Look: white panels with thin gray (#808080) or black outlines and 15 dp rounded corners; a selected tab is
  filled #00ffff (light gray on the panel) with a black outline; a selected option gets an underline. No large
  black areas (certain, from the drawables). This keeps DU ghosting low; our overlay marks the selection with a
  solid black fill, which shows ghosting much more.
