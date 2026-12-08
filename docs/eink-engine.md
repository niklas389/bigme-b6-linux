# E-ink engine for mainline: kernel driver (plan, 2026-12-08)

Goal: an e-ink engine in a mainline kernel driver that turns KMS updates (grey image, damage, waveform mode)
into waveform frames on the panel, as M4-4/M4-5 did with precomputed frames; einkd and Qt apps on top
("Target architecture"). Status: plan, nothing built. Safety rules: `docs/m4-display-safety.md` (R1–R12) stay in force.

## What exists (verified)

| Piece | State | Source |
|---|---|---|
| Frame model (index, last image, packing, template, pad overrun, area alignment) | byte-exact against 4 stock captures (GC16 full incl. ramp A → B, DU partial) | `tools/eink_frames.py`, `docs/eink-driver.md` |
| Waveform decoding (blocks, temperature ranges, tables) | certain | `tools/awf_dump.py` |
| Scanout: DRM dumb buffers, BGR888, legacy page flips with vblank-timestamped events, 12.13 ms period | M4-2 … M4-5 | `initramfs/b6play.c` |
| Streaming through a ring of buffers, write-only copy ≤ 1.1 ms per 1.4 MB frame | M4-5 | `b6play` |
| PMIC power with kernel window, panic/reboot notifiers, watchdog | M4-3 … M4-5 | `mainline/drivers/b6-epd-pmic.c` |
| Modes on the panel: DU partial, INIT, GC16 full | M4-4, M4-5 (Niklas) | |
| einkd mode codes → stock tables | certain (disassembly + measurement) | `docs/eink-driver.md` mode tables |

## Decisions (Niklas, 2026-12-08)

1. **Kernel driver** (not user space). The power safety (window, notifiers, watchdog) stays as built; the engine
   joins it in the kernel.
2. User space: the PocketBook model — einkd + Qt 6 with an own platform plugin, no Wayland (see "Target
   architecture"). Mainline first, apps afterwards.
3. Phase 1 scope agreed: GC16, DU, INIT, GL16, GLR16 (REGAL) from the waveform file; HD falls back to GC16 until
   the GLX16 builder is reverse-engineered; A2 only after a stock A2 capture.

## Kernel driver design

**UAPI: plain KMS, no custom ioctl.** User space sees one DRM device with a 1072 × 1448 (portrait) plane in a
grey format (R8; XRGB8888 accepted and converted), and draws with dumb buffers or any KMS client. The driver
learns *what changed* from `FB_DAMAGE_CLIPS` on each atomic commit and *how to refresh* from driver properties:
- plane/CRTC property `waveform mode` (enum: auto, gc16, du, a2, gl16, glr16, init; HD → gc16 for now);
- a "full refresh" (flash) request property; `auto` lets the driver choose (fast mode for small, frequent
  updates; GC16 after N fast updates, like Bigme's auto clean).
This is the model of the out-of-tree `rockchip-ebc` driver of the PineNote (Debian and GNOME/Sway run on it
there; from memory, strong evidence, to be checked before the UAPI is fixed). Any KMS client (einkd, a Wayland
compositor, KOReader through fbdev emulation) can drive the panel; e-ink awareness is optional for clients.

**Engine inside the driver**: waveform from the `waveform` partition (request through `firmware` loading or a
DT reference to the partition), per-pixel last image (16 levels), index map per damage rect, frame generation
into a ring of scanout buffers, temperature from the PMIC driver, power through the PMIC driver's in-kernel
interface (same window and notifiers), all in a kernel thread with deadlines per vblank.

**How the engine reaches the scanout — the main design question (spike E0):** the physical pipeline (RDMA0 →
DSI0 → ICN6211) is already a mediatek-drm CRTC. Options:
| | Idea | For | Against |
|---|---|---|---|
| a | own DRM device for user space; drives the mediatek-drm CRTC as an in-kernel client (dumb buffers + page flips, what `b6play` does from user space) | no change to mediatek-drm; clean split | two DRM devices; the internal CRTC must be hidden from user space; in-kernel page flip with events needs care |
| b | e-ink mode inside mediatek-drm: the CRTC seen by user space is the logical panel; the commit path runs the engine and points RDMA at frame buffers per vblank | one device; closest to Bigme's stock design (`decouple_update_rdma_config` writes RDMA per frame) | invasive in mediatek-drm; hard to upstream |
| c | engine as a DRM bridge/panel-side helper | — | bridges do not own frame buffers; does not fit |
Decision (Niklas, 2026-12-08, after the maintenance question): **(b)**, split into a hardware-independent engine
library (the bulk; unaffected by mediatek-drm changes, possible generic helper for software-TCON panels), a small
hook in mediatek-drm (DT flag marks the CRTC as e-ink; its primary plane takes the grey frame buffer; the commit
path hands frame buffer + damage to the engine; the engine points RDMA at its frame buffers per vblank through
the component interface) and power through `b6-epd-pmic`'s in-kernel interface. (a) is rejected: a second,
hidden DRM device is not how DRM is used (compositors and logind open every card). No e-ink driver exists in
mainline DRM (7.3.8, certain), so there is no in-tree model.

**Portable C core**: waveform parser, mode map, index/last, frame generator written once without kernel or libc
dependencies; compiled into the driver and into a host test binary that is checked byte for byte against
`eink_frames.py` (which matches the stock captures).

## Target architecture (Niklas, 2026-12-08): the PocketBook model, no Wayland

Goal: good-looking apps of our own, a browser, KOReader with full refresh control, small games (chess) — not a
general Linux desktop. Model: PocketBook's stack (PB1030 dump, `rootfs_a`, certain): Qt 6.10 apps (Widgets,
Quick, WebView) as separate full-screen programs, own Qt platform plugins (`libqpocketbook2*.so`) on top of an
e-ink service (`rkebc_server` / `librkebc.so`, Rockchip EBC), the C SDK `libinkview.so` with explicit refresh
calls (KOReader uses it), no Wayland. reMarkable works the same way (Qt + e-paper platform plugin; from memory,
strong evidence).

| Layer | B6 |
|---|---|
| Kernel (mainline) | this driver: KMS, damage clips, waveform-mode property (option b) |
| Display service | **einkd** (sole DRM master; surfaces, input routing, status bar; protocol v2 carries damage + refresh class). Backends: stock ioctl (V1) and KMS (mainline, step E3) |
| App SDK | **Qt 6 + own platform plugin `einkd`** (Widgets raster / Quick software scene graph into an einkd surface, refresh-hint API like inkview); software rendering (no mainline driver for the PowerVR GE8320; strong evidence) |
| KOReader | existing einkd backend (`koreader/frontend/device/b6`) |
| Browser, games, launcher, system apps | Qt apps; browser on Qt WebEngine (Debian `qt6-webengine`); Niklas's own PocketBook apps and custom launcher are candidates for reuse |
| Distribution | Debian: systemd on mainline, sysvinit on the stock kernel |

Order (Niklas): **finish mainline first**, then the app track (Qt plugin, apps, browser, launcher).

## Engine components

1. **Waveform**: read the `waveform` partition (plain AWF on this device), parse blocks and temperature ranges
   (port of `awf_dump.parse`), expand a (mode, range) table on demand to `frames × 1024` drive values; cache.
2. **Mode mapping** (stock `remap_eink_mode` + table lookup, `docs/eink-driver.md`):
   - from file blocks: INIT 0x01, DU 0x02/0xb2 ("Fast"), A2 0x10/0xb3 ("Extreme"), GC16 0x04, GL16 0x20, GLR16 0x40/0xb4 (REGAL), GC4 0x08;
   - **built by the stock driver** (`create_glx16_data`, auto-clean A2/DU, local GU16/GU4, hyper): **HD 0xb1 → 0x21**
     (einkd's "hd" mode) needs these builders reverse-engineered first; until then HD falls back to GC16 (stock's
     own fallback for unsupported modes).
3. **Image path**: the plane's grey buffer (portrait 1072 × 1448, rotated to layer coordinates 1448 × 1072) → per damage rect (aligned like `align_area`):
   index `(last >> 3) << 5 | new >> 3`, then `last = new & 0xf0`. Dithering (einkd sends dither 3 for DU/A2, 4 for
   HD): stock dither types not yet reverse-engineered → phase 1 without dithering (plain quantisation).
4. **Frame generation**: per frame `drive = table[f][index]`, 4 px per clock MSB first, control template in byte
   2, pad clocks per the model; built in cached memory, copied write-only into the ring (M4-5 path).
   Budget 12.13 ms per frame; estimate for a full frame (1.55 M pixels, one table lookup + pack each) on the
   A53 cores: ~3–6 ms single-threaded (guess; to be measured), 2–3 threads like stock if needed.
   Phase 1 generates all frames of an update before the rails go on (latency ~0.1–0.2 s, ≤ 72 MB RAM; same
   streaming as `b6play`); phase 2 pipelines generation 2–3 frames ahead of scanout (kernel thread, NEON via
   `kernel_neon_begin` if needed).
5. **Per-frame invariants** before each copy (byte 0 = 0, byte 2 = template, no drive 3, drive only inside the
   aligned area): ~1 ms in cached memory, kept in every phase.
6. **Updates in flight**: phase 1 serialises updates (einkd already coalesces damage; a new update waits for the
   running one). Stock merges overlapping updates per pixel while running (not reverse-engineered); phase 3.
7. **Temperature**: TPS65185 NTC every 10 s as stock; stock takes min(PMIC, battery), the battery temperature
   needs a mainline fuel gauge (not available) → PMIC only, documented deviation.
8. **Power**: one PMIC window per update (frames · 12.13 ms + margin), OFF directly after the idle frame, as
   `b6play`. Back-to-back updates keep the rails on in stock (`power_down_work` only when nothing is pending);
   phase 2 adds a window-extend ioctl in the driver (total cap stays).

## Verification

- **Host, every build**: the C generator against `eink_frames.py` byte for byte: synthetic waveform
  (committed test data), random images and areas, all file-block modes; with the real waveform locally from
  `dumps/` (not committed). Waveform parser against `awf_dump.py` (all blocks, all ranges, FNV of each table).
- **Device, rails off**: the engine's frames for the M4-5 updates must hash equal to the `b6play` files; frame
  timing with the template.
- **Device, rails on**: trials with Niklas watching, each with expected picture and stop criteria.

## Milestones

| Step | Content | Device |
|---|---|---|
| E0 | spike: the mediatek-drm hook (option b), the E1 core in the kernel, M4-5 updates generated and streamed in the kernel, rails off by construction; plan and safety review in `docs/m4-display-safety.md` "E0 review and plan". **Passed 2026-12-08** (12 updates byte-identical, 12.13 ms per frame, 0 underruns) | trial |
| E1 | portable C core: waveform parser, mode map, index/last, frame generator; host tests vs Python. **Done 2026-12-08**: `mainline/eink/eink_core.{c,h}` + host harness `eink_host.c`; `tools/tests/test_eink_core.py` byte-identical to `eink_frames.py` on a synthetic waveform (all tables, full / partial / full-width-band areas, last image, template, rotation, mode map, refusals; ASan/UBSan) and, with `B6_WAVEFORM`, on the real file (GC16 r8 ramp, DU r9 square); mutation checks fail as expected. Not yet built as kernel code (E2); frame generation is per pixel, not optimised | none |
| E2 | KMS driver: plane, damage clips, mode property, engine thread, PMIC in-kernel interface; E2a rails off (mode split, UAPI, scripted updates vs `eink_frames.py`, fault injection), E2b rails on (INIT / GC16 / DU / GL16 / GLR16 trials). Plan and safety review: `docs/m4-display-safety.md` "E2 review and plan". **E2a passed 2026-12-08** (rails off); **E2b passed 2026-12-08** (rails on: INIT, GC16, DU, GL16, GLR16 through KMS, Niklas watching): patch 0015 (e-ink CRTC: logical mode via `panel-b6-eink`, hardware timing via `mode_fixup`/`adjusted_mode`, engine owns layer 0), engine rewrite `mtk_eink.c`, PMIC in-kernel interface, `b6e2`; see "E2a build" | trials |
| E3 | einkd KMS backend; einkd, einkterm and KOReader on mainline | trial |
| E4 | pipelined generation, rails kept on across queued updates, latency vs stock | trial |
| E5 | HD (GLX16 builder RE), dithering RE, auto-clean variants, per-pixel merging of overlapping updates | RE first |

## Generation speed (2026-12-08, `mainline/eink/eink_bench.c`, log `work/device/e0b/bench-v1.txt`)

Budget: one frame per vblank = 12.13 ms (generation pipelined 2–3 frames ahead, E4). Stock Bigme: ring of 10
buffers, decode split over 3 threads (`decode_one_frame`, `docs/eink-driver.md`).
Full-screen GC16 white → ramp16, range 8, 29 frames, user space on V1 (stock kernel, big cores at 1.22 GHz,
little at 0.4 GHz under Android's governor; not pinned):
| Variant | Mean per frame | Max |
|---|---|---|
| `eink_frame` (E0 path: memset + per-pixel + control bytes every frame) | 19.9 ms | 24.6 ms |
| `eink_frame_rows`, 1 thread (template written once per buffer; 4 lookups per output byte) | 9.7–9.8 ms | 14.2 ms |
| 2 threads | 7.7 ms | 11.5 ms |
| 3 threads | 5.5–5.7 ms | 9.3–11.6 ms |
| 4 threads | 5.3–5.4 ms | 9.4–10.1 ms |
Output identical to `eink_frame` in every variant (FNV), and `test_eink_core.py` checks the fast path byte for byte
against `eink_frames.py` (all tables, partial areas over a dirty buffer, real waveform; mutation-checked).
E0 on mainline measured 29–47 ms for `eink_frame` in the kernel (CPU clock as LK left it; mainline has no
cpufreq for MT6765 yet — guess, not checked). Conclusion (strong evidence): real-time generation fits with 3
kernel threads on the big cores at the current clock, with a margin of ~2× in the mean but not in the max;
remaining levers: CPU clock (2.3 GHz max, cpufreq for MT6765), damage-only rows (partial updates touch only
their rows), pinning to the big cluster, NEON. GPU generation is not needed (see below).

## GPU (2026-12-08)

The MT6765 GPU is a PowerVR GE8320 (Rogue, Series 8XE; `docs/hardware.md`).
- Mainline (7.3.8 source, certain): `drivers/gpu/drm/imagination` binds GX6250 (MT8173, R-Car), GE7800 (R-Car),
  AXE-1-16M (TI AM62), BXM-4-64 (TH1520), BXS-4-64 (TI AM62P/J721S2) — no GE8xxx. It needs per-core firmware
  from Imagination (linux-firmware) and the SoC's MFG power domains/clocks, which MT6765 mainline also lacks.
- Closest related core: GE8300 (same 8XE family) in Renesas R-Car D3 — DT patches posted to dri-devel in 2026;
  Mesa lists GE8300 as "unsupported, not under active development" (driver loads, nothing guaranteed). So a
  mainline GE8320 needs Imagination firmware for our core's BVNC plus driver/Mesa work (guess: not before
  Imagination supports 8XE upstream).
- Third-party `img-pvr` (Mesa PowerVR Vulkan, tested only on a GE8320 in a Redmi 9C, a MediaTek phone) runs on
  the *downstream* DDK 1.11 kernel driver — the kind of driver our stock 4.19 kernel has. A possible GPU path
  for V1 (guess: DDK version of the stock driver not checked).
- Frame generation on the GPU: not worth it — the CPU path fits (above), Bigme does the same on the CPU, and a GPU
  job per frame adds latency and buffer copies. The GPU would matter for app rendering (Qt Quick / WebEngine),
  which can start with software rendering.
Sources: Mesa PowerVR docs (docs.mesa3d.org/drivers/powervr.html), Imagination open-source driver page,
dri-devel R-Car D3 GPU patches (2026), github.com/JimVulkan/img-pvr.

## Open questions

1. A2 on the stock kernel uses a separate fast path (8-bit code, frame-table entries 0–3 forced to fixed
   black/white shortcuts, `docs/eink-driver.md`): our model covers it only through the general index path. A
   stock A2 capture (b6trace on V1, read-only module, approval) is needed before A2 on mainline.
2. Frame deadlines in a kernel thread under load (one frame per 12.13 ms vblank); measured in E2.
4. UAPI details against `rockchip-ebc` (property names, auto mode) before E2 fixes them.
3. Battery temperature on mainline (fuel gauge) — separate mainline item.
