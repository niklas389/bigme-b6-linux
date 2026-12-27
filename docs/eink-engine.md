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
| Modes on the panel: DU partial, INIT, GC16 full | M4-4, M4-5 (owner) | |
| einkd mode codes → stock tables | certain (disassembly + measurement) | `docs/eink-driver.md` mode tables |

## Decisions (owner, 2026-12-08)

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
Decision (owner, 2026-12-08, after the maintenance question): **(b)**, split into a hardware-independent engine
library (the bulk; unaffected by mediatek-drm changes, possible generic helper for software-TCON panels), a small
hook in mediatek-drm (DT flag marks the CRTC as e-ink; its primary plane takes the grey frame buffer; the commit
path hands frame buffer + damage to the engine; the engine points RDMA at its frame buffers per vblank through
the component interface) and power through `b6-epd-pmic`'s in-kernel interface. (a) is rejected: a second,
hidden DRM device is not how DRM is used (compositors and logind open every card). No e-ink driver exists in
mainline DRM (7.3.8, certain), so there is no in-tree model.

**Portable C core**: waveform parser, mode map, index/last, frame generator written once without kernel or libc
dependencies; compiled into the driver and into a host test binary that is checked byte for byte against
`eink_frames.py` (which matches the stock captures).

## Target architecture (owner, 2026-12-08): the PocketBook model, no Wayland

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
| Browser, games, launcher, system apps | Qt apps; browser on Qt WebEngine (Debian `qt6-webengine`); the owner's own PocketBook apps and custom launcher are candidates for reuse |
| Distribution | Debian: systemd on mainline, sysvinit on the stock kernel |

Order (owner): **finish mainline first**, then the app track (Qt plugin, apps, browser, launcher).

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
7. **Temperature**: as stock, min(TPS65185 NTC, battery NTC) since #191 (2026-12-20; before: PMIC only). The
   PMIC value is read per update, the battery value (`mt6357-fg`, power supply "battery") at most every 10 s;
   see "Battery temperature source" below.
8. **Power**: one PMIC window per update (frames · 12.13 ms + margin), OFF directly after the idle frame, as
   `b6play`. Back-to-back updates keep the rails on in stock (`power_down_work` only when nothing is pending);
   phase 2 adds a window-extend ioctl in the driver (total cap stays).

## Verification

- **Host, every build**: the C generator against `eink_frames.py` byte for byte: synthetic waveform
  (committed test data), random images and areas, all file-block modes; with the real waveform locally from
  `dumps/` (not committed). Waveform parser against `awf_dump.py` (all blocks, all ranges, FNV of each table).
- **Device, rails off**: the engine's frames for the M4-5 updates must hash equal to the `b6play` files; frame
  timing with the template.
- **Device, rails on**: trials with the owner watching, each with expected picture and stop criteria.

## Milestones

| Step | Content | Device |
|---|---|---|
| E0 | spike: the mediatek-drm hook (option b), the E1 core in the kernel, M4-5 updates generated and streamed in the kernel, rails off by construction; plan and safety review in `docs/m4-display-safety.md` "E0 review and plan". **Passed 2026-12-08** (12 updates byte-identical, 12.13 ms per frame, 0 underruns) | trial |
| E1 | portable C core: waveform parser, mode map, index/last, frame generator; host tests vs Python. **Done 2026-12-08**: `mainline/eink/eink_core.{c,h}` + host harness `eink_host.c`; `tools/tests/test_eink_core.py` byte-identical to `eink_frames.py` on a synthetic waveform (all tables, full / partial / full-width-band areas, last image, template, rotation, mode map, refusals; ASan/UBSan) and, with `B6_WAVEFORM`, on the real file (GC16 r8 ramp, DU r9 square); mutation checks fail as expected. Not yet built as kernel code (E2); frame generation is per pixel, not optimised | none |
| E2 | KMS driver: plane, damage clips, mode property, engine thread, PMIC in-kernel interface; E2a rails off (mode split, UAPI, scripted updates vs `eink_frames.py`, fault injection), E2b rails on (INIT / GC16 / DU / GL16 / GLR16 trials). Plan and safety review: `docs/m4-display-safety.md` "E2 review and plan". **E2a passed 2026-12-08** (rails off); **E2b passed 2026-12-08** (rails on: INIT, GC16, DU, GL16, GLR16 through KMS, the owner watching): patch 0015 (e-ink CRTC: logical mode via `panel-b6-eink`, hardware timing via `mode_fixup`/`adjusted_mode`, engine owns layer 0), engine rewrite `mtk_eink.c`, PMIC in-kernel interface, `b6e2`; see "E2a build" | trials |
| E3 | einkd KMS backend; einkd, einkterm and KOReader on mainline | trial |
| E4 | pipelined generation, rails kept on across queued updates, latency vs stock | trial |
| E5 | HD (GLX16 builder RE), dithering RE, auto-clean variants, per-pixel merging of overlapping updates. **A2 + dither type 3 done 2026-12-13** (host; panel trial pending) | RE first |

## E3 plan (2026-12-08, not started): einkd on the KMS driver

Goal: the existing einkd (composition, refresh policies, merging, delayed clean, input, sleep) drives the panel on
mainline through the E2 driver; einkterm, the LVGL status bar/launcher and KOReader run unchanged on top (their
einkd socket protocol does not change). One einkd binary for both kernels.

### What einkd needs from the hardware layer (from `einkd/einkd.c`)
`hw_send(buf, code, dither, rect)` per flush (stock: ION double buffer in landscape layer coordinates + update
ioctl), two debugfs switches (`anti_flicker`, `clean_a2`), the touch device `fts_ts_b6` (soft keys as key
events), and a fixed 1200 ms settle before sleep. Everything above it (screen composition in portrait, merging,
GC16 clean after fast modes, follow-up rects, policies) stays.

### Design
1. **Backend selection at start:** `/dev/dri/card0` with a plane that has the `eink waveform` property → KMS
   backend; else `/dev/mtk_disp_mgr` → stock backend (today's code, unchanged). `-F` (fake) stays for host tests.
2. **KMS backend:** einkd is DRM master; one R8 dumb buffer in screen coordinates (1072 × 1448 portrait, no
   rotation in user space: the driver rotates); modeset once at start. A flush writes the rect into the buffer and
   makes one **blocking** atomic commit with `FB_DAMAGE_CLIPS` = the rect and `eink waveform` = the mapped mode
   (`eink full refresh` for einkd's full GC16). The driver copies the damage during the commit, so after the
   ioctl returns the buffer may be reused: one buffer is enough (stock needs two because the kernel reads later).
3. **Mode map** (phase-1 scope; A2 since 2026-12-13): FAST → du, EXTREME (A2) → a2 (du on kernels without it), HD → gc16, REGAL → glr16 (no `eink_key`
   needed on mainline), GC16 → gc16, start-up full refresh → gc16 full; INIT only when einkd starts with `-i`
   "init" (never by default: the kernel forces INIT on the first update after boot anyway).
4. **Dithering (since 2026-12-13: the stock type 3, see `docs/eink-driver.md` "Stock A2 and dither type 3"; einkd
   dithers DU/A2 updates with dither 3 always, as stock, no longer tied to `anti_flicker`). Original plan (D1: Bayer):** stock dithers grey content for DU/A2 (dither 3) in the kernel; ours does
   not. Recommendation: einkd dithers the rect itself for du updates on the KMS backend (ordered 4 × 4 Bayer to
   black/white, only when `anti_flicker` is on, as the stock switch), and writes the true greys for every gc16/glr16
   commit, so the delayed GC16 clean restores the greys. Alternative: plain threshold until the stock dither types
   are reverse-engineered (E5).
5. **Auto clean (`clean_a2`):** the stock driver cleans DU/A2 updates itself; on mainline einkd's own delayed GC16
   clean covers it (already implemented); the switch is a no-op on the KMS backend.
6. **Sleep and exit:** einkd commits the sleep image, then `ACTIVE = 0`. Kernel change (small): the CRTC disable
   **drains** the engine: it waits for the running update and then also runs the pending one (≤ 2 updates,
   bounded by the PMIC windows), then rails off. Today the pending one is dropped. So "sleep image shown, rails
   off" needs no new UAPI and no fixed settle time. Resume: modeset again (the engine keeps its last image; no INIT).
7. **Input on mainline:** touch is `edt-ft5x06` (name differs; einkd accepts both names or `-i`), area 1072 × 1520
   with the soft keys as touches at y ≥ 1448 (M3e: x centres 160 / 352 / 562 / 739 / 970): einkd maps a tap in that
   zone to soft key 1..5 and never passes it to an app. Power key: `mtk-pmic-keys` `KEY_POWER` → einkd sleep
   (screen off only: system suspend on mainline is not available yet).

### Steps
**E3a — einkd KMS backend in the test environment** (image with the E2b kernel + drain-on-disable, einkd, einkctl
and einkterm in the initramfs; shell as today): einkd with the KMS backend + einkterm (typing via einkctl/shell),
soft-key zone, power key → sleep/resume. Checks: einkd `-v` log vs engine reports (`b6eink/last`), PMIC INT bits,
sleep with a queued update (drain), rails off after sleep. The owner watches: terminal text, DU typing, GC16 clean.
**E3b — mainline userland** (D2): boot an Alpine root on p42 (`b6test`, writable, own state) with OpenRC, a
mainline service profile (no Android chroot: no `fuelgauged`/WiFi; `uname -r` 7.x selects it); einkd, status bar, launcher,
KOReader. Known gaps then: battery percentage (no MT6357 fuel gauge on mainline), WiFi, suspend.

### Hazards (E3)
| Hazard | Mitigation |
|---|---|
| Many rails on/off cycles (one per update; einkd may flush every ~20–100 ms while scrolling or typing) | engine runs one update at a time and merges the rest; E3a measures cycles per minute; keeping the rails on across queued updates is E4. Correction (2026-12-08): stock powers off 2 ms after each idle frame (`docs/eink-driver.md`, certain); whether it chains an already queued update is not recorded. E4 chains only queued updates (no time-based linger: rails on with drive-0 frames = VCOM bias on the pixels, kept to ~1 frame) |
| A second DRM client | einkd holds DRM master; the test image has no other client (E2b) |
| Sleep image lost / rails left on at sleep | drain-on-disable (static test + E3a check) |
| Dithered values left on the panel | the true-grey GC16 clean (einkd) runs over every fast-mode area |
| Kernel side | unchanged except the drain; all E2 bounds (window, watchdog, underrun, temperature) stay |

### Tests
- `test_einkd.py`: KMS backend with a fake DRM layer (commit log: mode, clip, buffer hash): mode map, one commit per
  flush, full refresh flag, dither (deterministic pattern, only DU, true greys on GC16), soft-key zone mapping,
  sleep = last commit + ACTIVE 0, backend selection.
- Static test of the drain in `test_mtk_eink.py`.

### Decisions (owner, 2026-12-08)
- **D1 dithering:** einkd ordered 4 × 4 Bayer dither for DU on the KMS backend now; the stock dither types are
  reverse-engineered later (E5) and replace it in the same einkd function.
- **D2 userland for E3b:** a separate writable root for mainline on p42 (`super`, 12 GiB, ext4 `b6test`, set aside
  for test-kernel roots on 2026-12-08): an Alpine image from `rootfs/build.sh` with the mainline service profile,
  written with the owner's approval (`super` is an "ask" partition). V1's root (p50) is not used by mainline.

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

## Display off: the queue is finished first (2026-12-18, #163)

- Finding (strong evidence: code order; the symptom was the half-drawn / partly negative sleep screen of
  2026-12-13): `drm_atomic_helper_commit_tail_rpm` disables the bridge chain (panel, ICN6211, DSI) before the
  CRTC's `atomic_disable`. The engine ran its pending updates in that disable: rails on while no data reached the
  panel. Safety-relevant (`docs/m4-display-safety.md`): source drivers powered with an undefined data stream.
- Fix: `mtk_drm_atomic_commit_tail` calls `mtk_crtc_eink_drain` before the helper: for a CRTC that goes off, the
  scanout is resumed and the engine's `drain` op runs the pending updates and the remaining passes of a stock job
  (at most `DRAIN_MAX` chains) with the output still on. `eink_disable` drives nothing: it stops, gives up an
  unfinished stock job (area marked unknown: GC16 at the next enable) and switches the rails off; a pending
  update stays for the next enable. Seen on the device: the disable commit waits for KOReader's four sleep-screen
  GC16s, "CRTC disabled after 0 ms" follows 0.5 ms after the last one.
- einkd's sleep settle time is 0.6 s again (2 s was the workaround); an identical repeat of the sleep screen is
  not sent again (KOReader's "extra redraws" alternate between two images, so they are still drawn: with this
  fix the setting is no longer needed).
- Other changes of #163: frame hash off by default (10 ms per frame), the commit copy in row bands, the update
  log line names the dither, `b6/dither2.bin` loaded with `request_firmware_into_buf` (a cached firmware name is
  reloaded at every suspend, and the file exists only in the initramfs: "Direct firmware load … failed -2" at
  every sleep).

## Sleep screen back after a wake (2026-12-18, #165)

- Symptom (owner): after a wake KOReader's screen was shown, then parts of the sleep screen came back.
- Device logs (`work/device/2026-12-18_sleepghost/`): after each wake exactly one update, the enabling commit
  (`gc16 0x0`, waveform path, whole plane); the next one is KOReader's clock tick a minute later
  (`stock 0x21`, HD). einkd's screen was right at every point (SIGUSR1 dumps after four off/on cycles differ from
  the page only in the clock and the quote): the driver drew something einkd never sent.
- Cause (certain for the mechanism: replayed on the host; the owner on #165, 2026-12-19: the wake-up looks right): the
  whole-layer paths of the stock engine (HD, Default, Video) compare `last` with the engine's `work` image for
  every pixel of the layer, and `eink_stock_prepare` copies only the request area into `work`. Stock keeps
  `work` complete because every update is a stock job. Our waveform path (first update after an enable, INIT,
  GC16 over unknown content) updated `last` but not `work`: `work` still held the last stock job, here the sleep
  screen, and the next partial HD job drew it again everywhere outside its own area. Before the sleep-screen
  change of #163 the picture was the same in principle; KOReader's own full repaint after the wake hid it
  whenever it arrived as a separate stock update.
- Fix: `eink_stock_external` (the update's target, as the waveform path leaves it in `last`, into `work` for its
  area), called next to `eink_index` in the driver. Test: `test_eink_stock_c.py` "external" (sleep GC16 through
  the engine, wake through the waveform path, partial HD job: new image everywhere; without the call more than
  1000 sampled pixels show the old image), static check in `test_mtk_eink.py`.

## Negative sleep screen at 22–24 °C (2026-12-19, #170/#171, cause open)

- Symptom (owner, 01:50:59): the sleep cover appeared as a negative with ghosting; after the wake the book cover
  on KOReader's home screen was "inverted and unfinished", text and icons were right. A full refresh at 26 °C
  repaired it. Logs: `work/device/2026-12-19_sleepinvert/`.
- Temperature: the reader had been at 28–31 °C all evening and reached 22–24 °C for the first time at 01:40
  (idle temperature of the room). Since 2026-12-16 nearly every grey update on mainline ran at 25 °C or above,
  where all GC16 tables have 29 frames; range 7 (21 < t ≤ 24 °C) has 34. Grey updates below 24 °C were never
  checked on the panel before (certain: journal). Text and icons (black and white) were right at 22–24 °C.
- What KOReader sends for the sleep screen (einkd `-v`, SIGUSR1 dumps): four full GC16 requests, first frame →
  cover → all black → cover (its `screensaver_extra_flash_count` = 1), 0 / 0.08 / 0.51 / 1.02 s. They differ, so
  einkd's "unchanged sleep screen" rule does not drop them. The last update is black → cover. In the GC16 tables
  that transition shows the exact negative half way (black targets: 14 frames white first; white targets: idle,
  then 17 frames white), so a negative is what the panel keeps when the second half of that update has no
  effect. Same for the wake update: greys get their level in the last frames.
- Excluded (each checked):
  - einkd's image: the dump of the sleep screen is the cover (certain).
  - Frames: with `b6eink/hash` on, the kernel's frame hash of a sleep update (stock GC16, own dither) and of a
    wake update (waveform path) equals the host model (`eink_stock.c` through ctypes + `eink_host frames`), for
    range 7 and range 8 (certain; four hashes).
  - Table choice: stock's `get_waveform_data` (decompiled) takes the first breakpoint i with t ≤ breakpoint i and
    uses table i − 1: 24 °C → range 7, 25 °C → range 8, as our `eink_temp_range` (certain; this also settles the
    lower end that the captures left open). Stock rounds the frame count up to a multiple of 3
    (`estimate_total_frame`), which adds no drive.
  - Timing of the screen-off commit (watched: entering 55 ms into the fourth update is fine), a minute tick
    during the fourth update (watched), scanout pause (refused under `run_lock`), power window (no trip),
    underruns (0), frame-count limits in the driver (none).
  - Rails at the end of a drive: #171 reads PG, INT1 and INT2 at every power off and before a window is extended
    (`rails_check_locked`); 172 updates in 83 power-ons at 27–28 °C, chains up to 1.75 s: PG 0xfa, no flag, no warning.
- Tests with the range-7 tables forced at 27–28 °C (`b6eink/colder` = 2, #171), watched by the owner: the sleep
  cover was right three times; KOReader's cover after the wake was "slightly off" and every manual refresh made it
  worse; back on the range-8 tables one refresh repaired it and it stayed right. This does not separate the two
  explanations (the tables are 3–4 °C off there, which alone costs grey accuracy).
- Open: the same sleep and refresh with the panel really at 24 °C or below (idle for about 25 minutes), with
  #171's rail check in the log. If it fails there with clean rails, the difference to stock is in how the
  frames reach the pixels below 24 °C, not in the frames; candidates (guesses): our frame period (12.13 ms;
  stock nominally 85 Hz = 11.8 ms, measured 11.5–13.5 ms) and the panel timing.
- Panel really at 20 °C (2026-12-19 12:41, range 6, 39 frames, #171, watched by the owner,
  `t14-cold-20C.txt`): KOReader's home (GC16 + HD) correct, sleep cover (four chained GC16) correct, rails
  clean; the home cover after the wake (waveform path, no dither) "slightly off". So the long tables work at
  their own temperature and the errors of the forced-table tests were the 3–4 °C mismatch (strong evidence).
  The negative of 01:50 has not been reproduced (one observation). The first update after a wake
  drew greys through the waveform path without the profile's dither (visible on covers when the panel was
  cool): **gone since #192** (einkd enables the output with a commit that shows nothing, the update follows with
  its own mode and dither). Checked 2026-12-21 on #209 (`work/device/2026-12-21_idleoff/kowake2.log`,
  `kofresh.log`): after a wake KOReader's redraw is "stock 0x4 dither 4" + "stock 0x21 dither 4", einkd's own
  restore "stock 0x4 dither 4". Still the waveform path: only the very first commit after einkd's start.
- Cool again (2026-12-21 about 01:30–02:10, #192/#193, temperature = min(NTC, battery) as stock, einkd's
  commit that shows nothing after a wake): panel 15–23 °C (ranges 4–7; around 02:05 15–16 °C, battery 17.6 °C),
  73 updates in those ranges, no kernel errors, rails clean. The owner: "Nothing looked wrong, all images looked
  fine." So no grey errors at these temperatures with the present driver (strong evidence: one evening, normal
  use, not a scripted comparison); the negative of 2026-12-19 stays a single, unexplained observation.
- Kept from the investigation: `b6_epd_rails()` / "rails 0x…" in `b6eink/last` and ", rails fault" in the update
  line; debugfs `b6eink/colder` (0–2, off at boot, at most 4 °C above the range used; a test switch): **removed
  2026-12-21** (#209, the owner), see "Test switch b6eink/colder" below.
- Side findings: KOReader's sleep sequence costs four full flashes and 1.5–1.75 s of rails; one GC16 of the final
  image would do (done 2026-12-20: "Sleep screen as one update"). Our temperature is the PMIC NTC alone; stock takes min(NTC, battery).

### Sleep screen as one update (2026-12-20, einkd)

An app's sleep screen was drawn as the app sent it. KOReader sends a white full flash ("to eliminate ghosting"),
the cover, and with its "extra redraws" setting (`screensaver_extra_flash_count` = 1 on the reader) black and the
cover again: four full GC16s, display off 2.2 s after the key. einkd now treats the sleep screen as one update
(not in sleep mode `app`, which keeps the app's own sequence):

- `PREPARE_SLEEP` → `SLEEP_READY` (or the 2 s deadline): the app's updates are composed and held (`sleep_draw`);
  at `SLEEP_READY` the final image of that area goes out once in the sleep-screen quality (GC16 with dither 4,
  or flash + HD / REGAL).
- After `SLEEP_READY` and while asleep every update is composed and held (before: GC16 requests went out). At
  resume the held area is sent in its best mode, unless the panel already shows that image (compared with the
  image sent in sleep-screen quality): KOReader's repeats end with the cover, so nothing is sent for them.
- A resume before `SLEEP_READY`, or a requester that disappears, sends what was held.

Measured on the reader (#191, KOReader in front, key script, two runs): one GC16 (`stock 0x4 dither 4`), complete
1.27 / 1.18 s after the key (before: first GC16 at 1.1 s, display off at 2.2 s), display off directly after it;
einkd's image during the sleep is the cover (94 grey levels, checked from a SIGUSR1 dump); the wake is unchanged
(one GC16, 1.0 s). Not checked by eye yet (owner). The KOReader setting can stay: it costs nothing now.

### einkd's own sleep screen (2026-12-21, einkd; `work/device/2026-12-21_sleepscreen/`)

With an app in front that draws no sleep screen (launcher, Settings and the other Qt apps; KOReader without a
screensaver) nothing showed that the reader slept: only the light went out. The owner 2026-12-21: as PocketBook
does it, a small sleeping reader at the bottom right, the rest of the screen a bit faded and lightly blurred.

- At `CTL_SLEEP` einkd keeps a copy of the screen. When the sleep screen is due (`sleep_settle`) and the focused
  app's part of the screen is unchanged (it drew nothing), einkd blurs the composed screen (box blur radius 2,
  twice), keeps 50 % of its contrast (black becomes mid grey) and blends the picture over the bottom right corner
  (56 px margin, in the screen's current rotation). It goes out as the one sleep-screen update (GC16, dither 4).
- On resume (or when the sleep is cancelled) the screen is composed again from the surfaces and sent as one GC16;
  `einkctl resume` answers `redraw`, so the output is enabled by the commit that shows nothing and `b6-suspend`
  waits for that update before the light returns.
- The picture is an own drawing, generated by `tools/b6_sleep_image.py` (PAM, grey + alpha, 250 × 230; test
  `tools/tests/test_b6_sleep_image.py`), installed as `/usr/share/b6/sleep.pam` by `debian/build.sh`
  (`EINKD_SLEEP_IMAGE`; without the file: blur and fade only). `EINKD_SLEEP_SCREEN=keep` in `/etc/default/einkd`
  leaves the screen as it is (the behaviour before). Not shown while einkd's own power menu is open.
- An app's own sleep screen (KOReader's cover) is kept: checked on the reader from a dump (94 grey levels, no card).

Measured on the reader (#193, 22 °C, launcher in front, key script): off = one GC16 complete 0.94 s after the key;
on = GC16 complete 0.97 s after the key (before: no update at all, light back after about 0.4 s). Host test
`test_sleep_screen` in `test_einkd.py`. Not looked at on the panel yet (owner); no switch in Settings yet.
Test: `test_einkd.py` (two draws before `SLEEP_READY` = one update, repeats after it = none, also at resume;
cancelled sleep sends the held draw).

### First update after an enable (2026-12-21, #192, `work/device/2026-12-20_powerkey/pkwake-192.log`)

Before: einkd enabled the CRTC with its first update after a sleep. That commit is a modeset, the DRM helper
drops its damage clips (`drm_atomic_helper_check_plane_damage`), so einkd sent it as a whole-plane GC16 on the
waveform path: every wake drew one plain GC16 without the profile's dither, and the mode pass of the request
(HD after a flash, the Default passes) was lost in it.

Now: "eink stock" bit 22 alone (`STOCK_KEEP`) = the commit shows nothing. The driver honours it while the whole
panel content is known (`known`, no unknown area) and no full refresh is asked: nothing is copied, the engine's
images stay those of the last update, which the panel still shows. Otherwise the commit is the whole-plane
waveform update it was before. einkd (`kms_enable`) enables the output this way after a sleep and sends the
update as an ordinary commit with its own mode, dither and area; at `einkctl resume` it does so at once when an
app repaints (reply "redraw"), so the bridge enable runs while the app draws. The first commit after einkd's
start is still the whole-plane GC16 (einkd does not know the panel then); kernels without the bit (property
range) get the old behaviour. `b6eink/state` counts `kept`.

On the reader (#192, key script, USB connected; certain):

| Case | Before (#191) | Now |
|---|---|---|
| Wake with KOReader (Magazine page) | one `gc16 0x0 dither 0`, complete 0.98–1.02 s after the key | `stock 0x4 dither 4` (flash) complete at 0.96 s, `stock 0x21 dither 4` (HD pass, chained) at 1.34 s: what KOReader's full refresh is when awake |
| Enable after the key | 0.25 s (with KOReader's repaint) | 0.07 s; bridge ready at 0.22 s |
| Wake with the launcher, nothing to draw | output stays off | the same (`enabled 0` until the first update, `kept` counts it then) |
| First update after that | whole-plane plain GC16, then the request | the request itself |

Cost: the wake's last pass ends 0.36 s later in a grey content mode, because the mode pass is drawn at all;
the first complete image is as early as before. Not looked at by eye yet (owner).

A2 rules on the reader (#192): in the Video profile a request `0x303b3` after a GC16 with dither 3 ran as
`mode 0x84 dither 3 … requeued` (29 frames: the dither history), Video jobs as 8 passes of `stock 0x11`. The
"A2 details" that this document listed as open were part of the stock engine already (Open question 1).

### Battery temperature source (2026-12-20, #191)

Stock (`eink_get_temperature_thread`, `docs/eink-driver.md`): panel temperature = min(PMIC NTC, battery NTC), the
battery alone when the PMIC reads 0. `mtk_eink.c` does the same now (`eink_panel_temp`): the PMIC reading stays
the one that is checked against 0..50 °C (refusal, also in `b6-epd-pmic`'s power on); the battery value comes from
the power supply "battery" (0.1 °C, whole degrees truncated as stock: 26.7 → 26), is read at most every 10 s
(stock reads both every 10 s) and counts only inside 0..50 °C: without a gauge, with a read error or an open NTC
the PMIC value alone is used, as before. The power on's second reading (H5) is combined in the same way, so a
battery colder than the PMIC does not cause a regeneration at every update. Report: `b6eink/last` line
`temp T range R retemp N pmic P battery B` (B in 0.1 °C, −1 = not used). Test: `test_mtk_eink.py` compiles the two
functions for the host (stock measurement 27 / 26.7 → 26, cache, plausibility window).

On the reader (#191, certain): `temp 27 range 8 … pmic 28 battery 277`, three later readings PMIC 28 / battery
27.8; 29 updates after the boot, none failed, `retemp 0`. The PMIC NTC read 1 °C above the battery here and on V1
(27 vs 26.7): up to #190 a reading on a range boundary used the warmer range where stock uses the colder one
(here 9 instead of 8). Whether that is part of the grey errors at 22–24 °C is open (guess: it can shift the
range by one near 24/25 °C, where the tables change from 34 to 29 frames; not checked on a cool panel).

## Open questions

1. ~~A2 fast path~~ **Answered 2026-12-13:** stock A2 frames equal the general index path with the file's A2 table
   after the type-3 dither (byte-exact, three full-screen captures). Partial A2 (29 frames observed), dither
   history and anti-flicker blend: explained 2026-12-13 and part of the kernel's stock engine since the stock
   pipeline port (`docs/eink-driver.md` "Stock mode pipeline"; this line still called them open until 2026-12-21).
   Left: the 5-bit A2 clean core (not reached) and the partial type-3 dither with anti-flicker (model ~80 %).
2. Frame deadlines in a kernel thread under load (one frame per 12.13 ms vblank); measured in E2.
4. UAPI details against `rockchip-ebc` (property names, auto mode) before E2 fixes them.
3. ~~Battery temperature on mainline (fuel gauge)~~ — done in #191 (2026-12-20).

## Update trace (b6eink/trace, #211, 2026-12-21)

Why: twice on 2026-12-21 (and once before, when the temperature was suspected) the panel showed a 16-grey
update that had stopped part way while the driver reported "ok": first the KOReader sleep cover inverted, then
KOReader's home screen washed out after many power-key presses back to back. In both cases einkd's image was
right (SIGUSR1 shot), no system sleep happened (USB: screen off only; 0 suspend entries), every update was
"ok", rails word 0xfa00 (PG good, no INT1/INT2 fault since the power on: the flags are latched, so a rail that
dropped during the drive would show), vblank intervals 11.5–12.1 ms, ICN6211 read-back clean; once with the
10 ms warm bridge wait, once with 90 ms. Logs `work/device/2026-12-21_inverted/`. Cause not found.

What an inverted image means (GC16 of this waveform at 27 °C, `awf_dump.py --seq`, strong evidence): pixels
that stay white are driven to black in the first half and back to white in the second; pixels that turn dark
are not driven in the first half. A drive whose second half does not act on the pixels leaves the new image
inverted. A complete GC16 ends at its target whatever the panel showed before.

`/sys/kernel/debug/b6eink/trace` (read-only, last 512 streamed updates, oldest first), one line per update:
`at` = stream start (kernel clock, us), `en` = us after the output's enable, `vbl` = vblanks since that enable,
`first` / `last` = first and last drive frame latched, `done` = idle frame scanned, `off` = rails off (−1: kept
for a chained update), all in us from the stream start; `interval`, `rails`, `status` as in `last`; `drive` =
per frame the sampled percent of pixels driven to black / to white, counted from the generated frames. The
"CRTC disabled" log line also gives the drain's wait, the time the output chain took to go off and how long
before that the rails were switched off. After a fault: `cat` the file before a reboot.

First readings (#210): a sleep screen's rails are switched off 0.4–0.6 ms before the output chain (panel,
ICN6211, DSI) goes off, and the chain takes about 50 us; the TPS65185's own power-down (strobes, then 100 ms
discharge) runs after that with the bridge unpowered. Stock stops the scanout first and keeps the bridge
powered (`docs/eink-driver.md` "Power off"). Whether that difference matters is open. Chained launcher updates
that drive nothing (all frames 0/0) were seen: 0.13 s of rails each, a possible saving.

Third case (20:11, `f3-*` in the same directory): power key pressed back to back, USB unplugged in between,
one real sleep of 8 s. The sleep screen before it (update 246, the last of 8 chained updates, rails on for
3.4 s) looked incomplete. Trace: 30 of 30 latched, intervals 11.8–12.4 ms, rails good, rails off 5.9 ms after
the idle frame, and its drive profile equal frame by frame to updates 234 and 238 (the same page → cover
transition, both looked right). So the engine sent the same complete sequence in the good and in the bad case
(certain); the difference is behind it (bridge, panel, rails between the checks) or in what the panel showed
when the update started. Note: the sleep screen (stock 0x210404) is a per-pixel 16-grey sequence without a
common flash; its result depends on the panel showing what the driver assumes.

The third case was image content, not the drive (owner: KOReader's bottom bar on the sleep screen, "as if
drawn over it"). Reproduced in part with `navbar.sh` (scripted sleeps, einkd's image shot during each): after a
sleep cancelled within 0.1 s, the next sleep showed einkd's own blurred and faded screen over KOReader's cover
(3 of 8; KOReader still had its cover up and drew the same again, so "the app drew nothing" by comparing the
screen was wrong). Fixed in einkd: an app that has drawn a sleep screen once gets no own screen from einkd while
it is connected (`sleep_draws`); 2 × 28 cycles clean afterwards. That rule kept einkd's own screen away after
KOReader was switched to "Leave screen as is" (owner, same evening), so it is now decided per sleep: the app
drew its sleep screen when the screen differs from the one at `CTL_SLEEP`, or when it sent damage while it
prepared; and it still shows one when the screen equals the last sleep screen it drew (`sleep_last`, the case
above). Else einkd's own screen. Checked on the reader with KOReader set to "Leave screen as is" (the owner's
setting; confirmed by the owner 2026-12-22): einkd's own screen; the 8 cancel cycles of `navbar.sh` clean. Known limit: when the next sleep starts
within about 0.3 s of a wake, KOReader's late wake redraw falls into the prepare window and counts as its sleep
screen: the page then stays unblurred for that sleep (6 of 20 scripted cycles at gaps of 0.05–0.3 s; the power
key no longer queues presses, so this needs a script). The bottom-bar picture itself was not
reproduced. So of the three cases, the washed-out one and this one are probably content (einkd's fade laid over
an app's picture looks washed out); the inverted cover remains the only case that points to the drive.

## Updates that drive (almost) nothing are not streamed (#218, 2026-12-21)

Found with the trace (exact count `px` = pixels with a drive value in at least one frame, `box`, `idx`): of 67
updates of a test sequence (KOReader start, sleep, wake, home, Settings, home) 26 drove 4–12 pixels and
nothing else, 2.9 of 10.2 s of rails. They are follow-up passes of DU jobs (pass 3/4, 4/4; launcher, Settings):
the stock dither decides the few grey pixels on thin lines (status bar separator) anew in every pass, so the
same pixels go white → black → white (index 0x1e, 0x3c0 in turn). Truly empty updates are rare (2 of 64).

Rule (`eink_gen_job`, before any power on): not streamed when no pixel is driven, or when it is a follow-up
pass (pass > 1 of a stock job) that drives at most `SMALL_PX_MAX` 32 pixels. A job's first pass is always
streamed (a cursor is a first pass). The engine's bookkeeping treats a skipped update as shown; a prepared
one is never chained. Log "nothing to drive, skipped" / "a few pixels of a follow-up pass, skipped".
Switch for comparisons: `/sys/module/mediatek_drm/parameters/skip_empty` (N = stream everything, as stock).
Measured, same sequence: 23 of 62 updates skipped, rails 7.3 s instead of 10.2 s, 0 failed (#218).
Left as it is: KOReader's HD pass after its full refresh (a first pass, 29 frames for 4 px in one run,
thousands in another).

## Output chain kept on while the rails go down (#212, 2026-12-21)

`eink_drain` (first step of a commit that switches the output off) now waits until the rails have been off
for `RAILS_DOWN_MS` 120 ms before the panel, ICN6211 and DSI go off; the scanout shows the idle frame
meanwhile. Before: 0.5 ms after the power-off command, while the TPS65185 runs its power-down strobes and
100 ms discharge; stock keeps the bridge powered then. Costs 120 ms of display path at a sleep screen (the idle
output-off comes 2 s after the last update and never waits). Measured: "rails off 124560 us before it".
Whether it is related to the inverted sleep cover is not known.

## Grey areas under Magazine: dither pattern shifts beside a change (2026-12-21)

The owner's photos (`work/device/2026-12-21_hdband/`): while the launcher switched between Home and All apps
under Magazine, a ragged band flickered along two edges of the dock tile that changes (white ↔ black). Cause
(strong evidence: `tools/eink_stock.py` `dither4` + `hd_index` on einkd's two screen images give the band, 3440
pixels that flip between levels 13 and 14 and 3729 neighbour re-drives outside the changed pixels): the dock
grey #cc becomes 222 through Magazine's colour enhance 80, which HD's dither 4 (Atkinson to 16 levels) renders
as a 13/14 pattern; the tile's change alters the diffused error, the pattern beside it shifts, and those pixels
are driven. Stock behaviour of the mode pipeline (any true grey next to a change), not a drive fault. Rule for
our UI: flat greys must be a value whose error is not diffused under the profile they are shown with
(`e = (v - (v & 0xf0)) >> 3`: low nibble 0–7 after the image settings). The dock is now #d0 (225 under
Magazine: flat level 14): model 116 flips / 814 re-drives (the antialiased corners), on the reader the page
switch drives 180443 instead of 184062 pixels; the owner 2026-12-22: the band is gone. Tap injection for such tests: `tap.pl` in that directory
(writes to the touch panel's event node; the input core drops a coordinate equal to the last one).

## Sleep-screen options (2026-12-21, the owner)

`EINKD_CTL_SLEEP_SCREEN` (einkctl `sleep-screen`, Settings → Display and light → Sleep screen), stored in einkd's
policy file as `!sleepscreen`, read before `EINKD_SLEEP_SCREEN` (which is only the start value):
- `screen=dim|keep`: einkd's own sleep screen for apps that draw none for this sleep (blurred, faded, picture;
  also KOReader with "Leave screen as is"), or nothing.
- `blur=0..4`: box radius 0 / 1 / 2 / 4 / 7 px, two runs (0 = faded only; 2 = default, as before). Settings
  offers 0, 1, 2, 4.
- `cover=keep|frost` (2026-12-22, the owner's idea, to be judged on the panel): frost = einkd's blur, fade and
  picture also over a sleep screen the app drew (a book cover shown frosted), also when the cover of the sleep
  before is still up; wake=page works as without it. Default keep.
- `wake=app|page`: page = after a sleep whose screen an app drew (KOReader's cover), einkd copies the screen
  from before the sleep (`sleep_before`) back and sends it as one HD update (as a page turn, no flash); the held
  sleep-screen updates are dropped; the app's own redraw follows. Default app (as before).
  Checked on the reader (#209, KOReader, `einkctl sleep` / `resume` without a system sleep,
  `work/device/2026-12-21_idleoff/wakepage.log`): app = GC16 + HD from KOReader; page = HD (the page), then
  KOReader's GC16 + HD chained. The page was complete 0.15 s earlier than KOReader's first update in that
  test; KOReader answers faster there than after a real sleep (about 1 s), which is not measured yet.

## Clock on the sleep screen (2026-12-21, the owner)

Setting `clock=off|charging|always` among einkd's sleep-screen options (`einkctl sleep-screen`, Settings →
Display and light → Sleep screen: Off / While charging / Always with a battery warning). einkd only keeps the
setting and draws; `b6-suspend` decides and drives (`rootfs/overlay/usr/local/sbin/b6-suspend`, header):
- screen off (`pre`): `einkctl sleep clock` (CTL_SLEEP arg 1): the time is part of the sleep screen's one GC16.
  "charging" = USB power connected at that moment.
- once a minute `einkctl sleep-clock` (CTL_SLEEP_CLOCK): einkd redraws the digits over the kept sleep screen
  and sends the box of the changed pixels as a local GC16 ("eink stock" bit 23 = only pixels whose source value changed
  are driven, since 2026-12-27; HD update of the area on older kernels; option `digits=dots`: DU, the picture below
  the digits in black and white dots), every 60th as a GC16 of the clock's area (ghosts); the output goes off again and
  the reply comes when the driver has finished. Who calls it: the charging wait and `watch` (screen off on a
  computer's USB port) from their loops; across a system sleep an RTC alarm at the next full minute (`rtc0`
  `wakealarm`, relative; less than 3 s to go: waited awake). A wake at that minute is not logged.
  On battery `b6-clocksleep` does these minutes in one process (cost: `docs/power-mainline.md` "Clock wake").
- USB power gone with "charging": `einkctl sleep-clock off` restores the sleep screen below (GC16 of the area).
- wake: the area is recomposed from the surfaces and sent with the held updates (Qt apps repaint nothing on
  RESUMED); nothing extra for einkd's own sleep screen and wake=page (whole screen follows).
- off: none of this runs: no extra einkctl call, no alarm (tests in `test_b6suspend.py` compare the calls).

The clock is independent of `screen=dim|keep`: with the screen left as it is, the clock is still drawn
(the owner noted this 2026-12-22; whether it should follow that switch is open). Position confirmed by the owner.

Look (owner: no background, no border, system font): black digits with a 6 px white rim, upper middle (12 %
from the top), 150 px high. The digits come from `b6-clockfont` (`qt/clockfont`, Qt offscreen, run at boot by
`b6-clockfont.service`): "0123456789:" in the UI font (`sans-serif`, weight 600) as a PGM atlas of 11 cells
in `/run/b6-clock.pgm`; `B6_CLOCK_FAMILY`, `B6_CLOCK_WEIGHT`, `B6_CLOCK_HEIGHT` in `/etc/default/einkd` choose
another. einkd reads the file when a sleep with the clock begins (again when it changed); without it it draws
plain round-stroke digits of its own. 12/24 h from `/etc/b6-time.conf`.

Checked on the reader (#218, on a computer's USB port, "charging", `work/device/2026-12-21_clock/`): sleep
screen with the clock as one GC16; minute updates `stock 0x21 dither 4`, 11398 pixels driven, 0.5–2.8 s after
the minute (the watch loop's 2 s period). The RTC-alarm path across a system sleep: the owner 2026-12-22, on battery, "Clock works on battery too" (seen
on the panel; no log taken). **Cost (2026-12-22, #221, kernel 7.4, `clock=always`, a day mostly asleep on battery, no test run;
`work/device/2026-12-22_clock_baseline/`):** six sleeps between 01:24 and 21:38, 19.95 h asleep, 1205 wakes (one
a minute), coulomb counter from `b6-suspend`'s journal lines: 167.7 mAh = **8.4 mA** (per sleep 8.34, 8.35, 8.71,
8.45, 8.50, 8.45 mA). Without the clock 5.7 mA (night 2026-12-21, #193, kernel 7.3.8): the clock costs about
2.7 mA, about 45 µAh per minute wake, and standby from full drops from about 15.7 to about 10.7 days (strong
evidence for the 8.4 mA; the difference also spans the kernel update, a night without the clock on 7.4 is not
measured). The clock taken off when USB
power goes ("charging"): seen by the owner 2026-12-22.

## Test switch b6eink/colder (kernels #171–#208, removed 2026-12-21)

Purpose: drive a warm panel with the longer tables of a colder temperature range, to test those tables without
cooling the reader (investigation of the negative sleep screen at 22–24 °C, 2026-12-19; closed as not
reproduced). Result of its use: forced range-7 tables at 27–28 °C gave slightly wrong greys, as expected from
tables 3–4 °C off; the long tables are right at their own temperature. Removed because it has no use in normal
operation and drives the panel with tables that do not match its temperature (the owner 2026-12-21).

To bring it back (about 30 lines in `mainline/drivers/mtk_eink.c`; full text in git before the removal commit,
`git log -S"eink_colder_write" -- mainline/drivers/mtk_eink.c`):
- `int colder;` in `struct mtk_eink` (0 at boot);
- `eink_range()`, through which both range decisions go:
  ```c
  #define COLDER_MAX	4	/* at most this many degrees C above the range used */
  int ti = eink_temp_range(&e->wf, temp);

  for (int k = READ_ONCE(e->colder); k > 0 && ti > 0 && temp - e->wf.temps[ti] <= COLDER_MAX; k--)
  	ti--;			/* range ti - 1 ends at temps[ti] */
  return ti;
  ```
- a write-only debugfs file `b6eink/colder` accepting 0–2 (`kstrtouint_from_user`, `-EINVAL` above 2,
  `WRITE_ONCE(e->colder, v)`), and `colder %d` in the first line of `b6eink/state`;
- the checks in `tools/tests/test_mtk_eink.py` (switch off at boot, at most 2 steps, `COLDER_MAX` ≤ 4).
Use: `echo 2 > /sys/kernel/debug/b6eink/colder`, watch `b6eink/last` ("range"), `echo 0` to end; the rail check
(`rails 0x…` in `b6eink/last`) stays in the driver.
