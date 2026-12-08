# On-reader e-ink engine for mainline (plan, 2026-12-08)

Goal: replace the stock kernel driver's update path on mainline, so that einkd (V1 display server) can run on the
mainline kernel with a new hardware backend. Input = what einkd hands the stock driver today (`hw_send`: Y8
image, update area, mode code, dither); output = waveform frames on the panel, as M4-4/M4-5 did with
precomputed frames. Status: plan, nothing built. Safety rules: `docs/m4-display-safety.md` (R1–R12) stay in force.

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

## Decision 1: where the engine runs

| | A: user space (recommended) | B: kernel DRM driver |
|---|---|---|
| Shape | static C library `libb6epd` + einkd backend; uses DRM (dumb buffers, page flips) and `/dev/b6-epd-pmic` | own DRM/KMS driver (like the out-of-tree rockchip-ebc for the PineNote): waveform, frame generation and PMIC in the kernel, damage from user space |
| Safety | power stays guarded in the kernel (window, notifiers, watchdog), independent of the engine; an engine crash closes the PMIC file → rails off | all in the kernel: a bug can hang the kernel mid-update (watchdog bound ~17 s) |
| Timing | needs real-time scheduling for the frame loop (SCHED_FIFO, locked memory); M4-5 showed 0 missed vblanks with a plain process | kernel thread, easier deadlines |
| Iteration | rebuild + copy a binary; tests on the host against the Python reference | kernel rebuild + boot image per change |
| Upstream | not upstreamable as is | possible long-term |

Recommendation A now (fast to verify, the safety layer is already in the kernel); B stays an option once the
engine is proven, by moving the same C core into a driver.

## Engine components (option A)

1. **Waveform**: read the `waveform` partition (plain AWF on this device), parse blocks and temperature ranges
   (port of `awf_dump.parse`), expand a (mode, range) table on demand to `frames × 1024` drive values; cache.
2. **Mode mapping** (stock `remap_eink_mode` + table lookup, `docs/eink-driver.md`):
   - from file blocks: INIT 0x01, DU 0x02/0xb2 ("Fast"), A2 0x10/0xb3 ("Extreme"), GC16 0x04, GL16 0x20, GLR16 0x40/0xb4 (REGAL), GC4 0x08;
   - **built by the stock driver** (`create_glx16_data`, auto-clean A2/DU, local GU16/GU4, hyper): **HD 0xb1 → 0x21**
     (einkd's "hd" mode) needs these builders reverse-engineered first; until then HD falls back to GC16 (stock's
     own fallback for unsupported modes).
3. **Image path**: einkd's Y8 buffer (layer coordinates 1448 × 1072) → per update area (aligned like `align_area`):
   index `(last >> 3) << 5 | new >> 3`, then `last = new & 0xf0`. Dithering (einkd sends dither 3 for DU/A2, 4 for
   HD): stock dither types not yet reverse-engineered → phase 1 without dithering (plain quantisation).
4. **Frame generation**: per frame `drive = table[f][index]`, 4 px per clock MSB first, control template in byte
   2, pad clocks per the model; built in cached memory, copied write-only into the ring (M4-5 path).
   Budget 12.13 ms per frame; estimate for a full frame (1.55 M pixels, one table lookup + pack each) on the
   A53 cores: ~3–6 ms single-threaded (guess; to be measured), 2–3 threads like stock if needed.
   Phase 1 generates all frames of an update before the rails go on (latency ~0.1–0.2 s, ≤ 72 MB RAM; same
   streaming as `b6play`); phase 2 pipelines generation 2–3 frames ahead of scanout.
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
| E1 | `libb6epd` core: waveform parser, mode map, index/last, frame generator; host tests vs Python | none |
| E2 | `b6epd` CLI on mainline: `b6epd show IMAGE.pgm --mode gc16 [--area …]`; precompute + stream; rails-off hash check vs M4-5 files, then GC16 / DU / A2 / INIT trials with real images (text page) | trials |
| E3 | einkd mainline backend (`hw_send` → engine), einkd + einkterm on mainline | trial |
| E4 | pipelined generation, rails kept on across queued updates (driver extend ioctl), latency measurement vs stock | trial |
| E5 | HD (GLX16 builder RE), dithering RE, auto-clean variants; per-pixel merging of overlapping updates | RE first, trials |

## Open questions

1. A2 on the stock kernel uses a separate fast path (8-bit code, frame-table entries 0–3 forced to fixed
   black/white shortcuts, `docs/eink-driver.md`): our model covers it only through the general index path. A
   stock A2 capture (b6trace on V1, read-only module, approval) is needed before A2 on mainline.
2. Real-time behaviour under load (einkd + KOReader running): SCHED_FIFO frame thread, memory locked; to be
   measured in E2/E3.
3. Battery temperature on mainline (fuel gauge) — separate mainline item.
