# Eink Center on Linux: plan

Goal: the functions of Bigme's Android "Eink Center" (per-app display settings) in einkd and the overlay,
without the remote/community profiles (owner, 2026-12-07). Reference: `docs/eink-driver.md` ("Eink Center:
two levels", "Where the other settings go"). State: refresh-mode presets per app work
(`docs/user-environment.md` "Refresh modes", verified on the panel 2026-12-07).

## Bigme reference

| Preset | Refresh mode | Contrast | Colour enhance | Anti-flicker | Auto clean |
|---|---|---|---|---|---|
| Default | NORMAL = Fast (DU) | 0 | 70 | 1 | 1 |
| Magazine | HD 256 | 0 | 80 | 0 | 0 |
| Comic | REGAL | 90 | 90 | 0 | 0 |
| Video | FAST = Extreme (A2) | 0 | 80 | 1 | 1 |
| Custom | user choice | sliders | | | |

Further per-app settings: full refresh frequency, brightness level, dark level, text enhance, anti-alias
(Fast only), scroll flip, bleach (background/icon/text). Source: Eink Center APK + system properties
(strong evidence); ranges and units of the sliders are **not known** (open question 1).

## What einkd has today vs. what is missing

| Function | Today | Plan | Confidence it can work |
|---|---|---|---|
| Presets per app, stored | yes (mode + auto clean) | add the preset's other values | certain |
| Magazine stays HD (no auto clean) | yes, verified 2026-12-07 | — | certain |
| Custom: refresh mode | no | HD, REGAL, Fast, Extreme (Hyper 0xb7 is rejected by this kernel) | certain |
| Auto clean on/off + delay | per preset, fixed | per app | certain |
| Full refresh every N updates | no | counter per app | certain |
| Scroll flip (fast while moving) | AUTO class: A2 after 4 updates/s | per app; also driven by touch movement | strong evidence |
| Contrast, brightness, dark level | no | driver path (step 4a) or LUT in einkd's blit | strong evidence (one of the two) |
| Bleach (lighter background) | no | LUT: near-white → white, per app | strong evidence |
| Text enhance | no | sharpen/darken filter in einkd; Bigme's algorithm unknown | guess (how close) |
| Anti-alias (Fast only) | no | probably the driver's dither types / `anti_alias` | guess, panel test |
| Anti-flicker ("Smart refresh") | no | driver `anti_flicker`; handler not read yet | guess, panel test |
| Colour enhance | — | skipped: works on colour before gray conversion; our apps render gray | strong evidence |

## Driver findings that shape the plan (2026-12-07)

`/sys/kernel/debug/eink_debug/` on our Linux (read-only reads, `work/device/2026-12-07-eink_debug-values.txt`):
`anti_alias: 1 0`, `anti_flicker=0`, `brightness=0`, `contrast=0`, `saturation=0`, `global_dither=0x0`,
driver `v4.76_20260303` (certain). All these files are mode 0444. The update struct has saturation/contrast/
brightness fields (offsets 28–36) that the kernel fills from its own state (strong evidence, earlier
disassembly). So the driver may already do contrast/brightness in its pixel thread, set by a path we have
not found (ioctl or property bridge). `docs/safety.md`: image-setting files only after reading the handler.

## Architecture

- **Policy instead of profile.** Per app einkd keeps a policy: `mode`, `auto_clean` (ms, 0 = off),
  `clean_every` (N updates, 0 = off), `scroll` (fast while moving), `contrast`, `brightness`, `dark`,
  `bleach`, `text_enhance`, `anti_alias`, `anti_flicker`. A preset is a named policy with Bigme's values;
  Custom = a preset plus the app's own changes.
- **Storage.** `/var/lib/einkd/profiles` becomes `policies`: one line per app, `name<TAB>key=value …`; the
  current file (profile + name) is read as a preset choice (migration).
- **Protocol.** `CTL_APP_POLICY` get/set as text (`preset=comic contrast=20`), so the overlay, einkctl and
  the Settings app use one path; `FOCUS` keeps carrying the preset number. Apps with `FL_PROFILE` (KOReader)
  keep deciding about the preset per book; their Custom values are per app (open question 3).
- **Image processing** where it is cheap: a 256-entry lookup table per app (contrast, brightness, dark level,
  bleach), applied in einkd's blit from the app surface to the screen (~1.5 Mpx per full screen, a few ms on
  the A53; guess, to be measured). Text enhance as a separate filter only for the changed rect.
- **KOReader** stays neutral by default (it has its own contrast, gamma, dithering and night mode;
  double processing would make both hard to reason about).
- **UI.** Overlay: preset row (as today) + "Custom…" page with switches and sliders (LVGL); the same page
  later in the Settings app. The quick panel (frontlight, WiFi) joins the overlay with the Settings app.

## Steps

Each step: host self-test first (`tools/tests/test_einkd.py`, `test_ui.py`), then a panel check by the owner.

1. **Policy model** in einkd: struct, presets with Bigme's values, storage + migration, `CTL_APP_POLICY`,
   `einkctl app-policy`. No visible change (the four presets behave as now).
   **Done 2026-12-07** (host tests; deployed, KOReader's stored preset migrated). As built: profile 4 =
   `custom` = the app's own values (per app also for KOReader, the owner 2026-12-07; KOReader can pick
   Custom per book). State `/var/lib/einkd/policies`: `name<TAB>preset|-[<TAB>key=value …]`; the old
   `profiles` file is read while the new one does not exist. `einkctl app-policy` prints the focused app's
   effective values; `einkctl app-policy key=value …` changes its Custom values and selects Custom;
   `preset=NAME` selects a preset. CTL messages may carry text (`struct einkd_ctl_text`). Only `mode` and
   `auto_clean` take effect so far. Overlay: four preset buttons; with Custom none is highlighted and the
   title says "(Custom)".
2. **Refresh controls:** auto clean per app, full refresh every N updates, scroll mode per app (touch
   movement switches to Extreme while a finger moves; back to the app's mode on release + one clean).
   Panel check: ghosting in Video vs Default with moving content (open item from 2026-12-07).
   **Built 2026-12-07** (host tests, deployed): `auto_clean` per app (Custom), `clean_every=N` (GC16 of the
   changed area once N content updates went out; the redraw after a GC16 and a mode switch's redraw do not
   count), `scroll=1` (finger on the app in front moved > 30 px: its PARTIAL/UI/AUTO updates in A2 until
   500 ms after release, then GC16 of that area). All presets keep scroll off and clean_every 0. A first
   Custom value copies the app's current values. Not yet checked on the panel.
   Seen on the panel 2026-12-07 (owner): more ghosting than Android when KOReader menus and the overlay
   open (Default preset, DU) — later.
   Panel 2026-12-07: scroll mode works (A2 while dragging, flash after release). KOReader pans with the
   `fast` class (now also A2 in scroll mode) and at 2 frames/s on e-ink by default ("Use smaller panning
   rate"); off (B6 default now) → 18–27 frames/s from KOReader, einkd passes every frame on, update
   ioctl ≤ 6 ms (timed verbose log, `work/device/2026-12-07-scroll-fastpan.log`). The remaining limit
   is the panel's waveform time (DU in Default; A2 in Video untested). Android's Video mode scrolls at
   almost LCD speed (owner), so the panel can go faster.
   Changed 2026-12-07 (owner): scroll on in **all presets**; while a finger moves, PARTIAL/UI/AUTO/FAST
   frames of the app go out in A2; after release only `fast` frames for 500 ms (a swiped page turn
   arrives as a normal update and keeps the app's mode); then the scrolled area once in the app's mode
   (no GC16; nothing in Video). In Video, `fast` requests are A2 in general.
   **Verified on the panel 2026-12-07** (owner: scrolling in Video and Magazine about as fast as Android's
   Video mode; log: dragged frames A2 at 20–27 frames/s in Default, Magazine and Video, swiped pages in the
   app's mode; `work/device/2026-12-07-scroll-a2-all.log`). `clean_every` not yet tried on the panel.
   Changed 2026-12-07 (owner, panel): in Magazine and Comic the redraw after scrolling alone left a lot
   of ghosting around images, so there it is GC16 + the mode (Default: redraw in DU, then its delayed
   clean; Video: nothing).
3. **Overlay "Custom…" page:** mode choice, auto clean, every-N, scroll; then the sliders of step 4/5.
   **Built 2026-12-07** (host tests, deployed): no separate page; the overlay (620 px, einkd `-o`) has
   compact rows: presets (Default … Video, Custom; tap = apply + close) and the app's values (Waveform
   Fast/A2/HD/Regal, Auto refresh Off/1/2/5 s, Refresh every Off/3/6/12, Scroll in A2 Off/On; tap =
   Custom value, the overlay stays open: `CTL_APP_POLICY` with `EINKD_POLICY_KEEP_OVERLAY`). A switch
   refreshes the screen only when the waveform changes. **Verified on the panel 2026-12-07** (owner: rows
   usable, settings keep the overlay open and select Custom, "Refresh every 3" flashes every 3rd page,
   no ghosting around images after scrolling in Magazine/Comic).
4. **Contrast / brightness / dark level / bleach:**
   a. read-only: disassemble the driver's handlers for `contrast`, `brightness`, `saturation`,
      `anti_flicker`, `anti_alias`, `global_dither` and the update path that fills offsets 28–36; decide
      whether the driver can do it safely (only image data, no panel timing or voltages);
   b. otherwise: LUT in einkd. Measure the cost per full-screen update on the device.
   **4a done 2026-12-07** (read-only disassembly of the stock `Image` with `/proc/kallsyms`):
   - debugfs `contrast`/`saturation`/`brightness`/`anti_flicker` writes only `kstrtoint` into a global
     (`set_system_*`; anti-flicker clamped < 128). Nothing touches the PMIC or panel timing (certain).
   - `eink_pre_process` copies each global into the update request (offsets 28/32/36) only when it is
     non-zero; otherwise the request keeps the value from userspace (certain).
   - The values are applied in `eink_color_enhance_process_single` (RGB 3-byte pixels; saturation and
     contrast clamped 0–99, contrast via per-decade curve tables + slope c/(100−c), brightness value/10
     clamped ±20) and only for layer formats `0x203` (RGB888) and `0x504` (4-byte RGBA); MTK format
     IDs carry bytes/pixel in the low byte. einkd sends Y8, so the driver never applies them to our
     updates (strong evidence; not tried on the panel).
   - anti-flicker is read by `dither_process` and `__queue_image` (step 5).
   Decision: 4b, a table in einkd (per app, no driver state, works with Y8).
   **4b built 2026-12-07** (host tests, deployed): `policy_lut()`: dark 0..100 = black point 0..150,
   bleach 0..100 = white point 255..105, contrast −100..100 = slope 0..4 around 128, brightness
   −100..100 = v + k·v·(255−v)/255 (ends fixed). Applied in `blit` to the focused app only (status bar
   and overlay unchanged); a change of only these values redraws the screen in the app's mode, the
   overlay stays open. Overlay rows (960 px): Contrast −30/0/+20/+40/+60, Brightness −40…+40, Dark level
   and Bleach Off/20/40/60. Comic's Bigme contrast 90 is no longer in the preset (its scale is unknown;
   90 on ours would be a 3.7× slope). Cost per full screen not measured (guess: a few ms on the A53).
   Panel 2026-12-07 (owner): the settings work; +60 contrast is very strong.
   Changed 2026-12-07 (owner): softer contrast, slope 1 + c/60 for c > 0 (+60 = ×2, +100 = ×2.67;
   was 1 + 3c/100).
   Changed 2026-12-07 (owner: the quick menu will grow with frontlight, WiFi): the overlay's main page
   has only the presets and Advanced… / Full refresh / Close (262 px); the setting rows are on an
   "Advanced" sub page (864 px, Back / Close). einkd shows only the current page's height
   (`CTL_OVERLAY_HEIGHT`; the surface stays einkd `-o` 960 px); the overlay reopens on the main page.
   **Verified on the panel 2026-12-07** (owner: works as intended).
5. **Text enhance, anti-alias, anti-flicker:** after 4a; each tried on the panel with a test pattern and a
   book page, compared with Android (open question 2).
   **Read-only analysis 2026-12-07** (disassembly, as 4a):
   - `anti_flicker`: debugfs write = `kstrtoint` into a global (< 128). Read by `dither_process`
     (non-zero → flag to the dithering threads, `dithering_Y8_to_Y1`, i.e. the 1-bit DU/A2 path; forced
     on for OED panels) and by `__queue_image` (flag byte in the queued job). Image data only (strong
     evidence). Bigme's `hwcomposer.mt6765.so` writes the same file (`mtk_set_anti_flicker`, string
     `/sys/kernel/debug/eink_debug/anti_flicker`) and recommits the frame (certain, strings).
   - `anti_alias`: debugfs write stores a 0/1 byte (only if the panel supports it: yes here). In the
     whole kernel text only its own setter/getter access that byte, so it changes nothing on the panel
     (strong evidence). Android writes it from `libXrzFramework_runtime.so` (`nativeSetAntialiasEnable`);
     where Bigme's visible effect comes from is unknown. Not implemented.
   - `global_dither`: non-zero replaces every update's dither type (`get_default_dither_type`); einkd
     chooses dither per update, so not used.
   **Built 2026-12-07** (host tests): `anti_flicker` per app: einkd writes the driver switch on a change
   of the focused app's value (env `EINKD_ANTI_FLICKER`, not in `-F` test mode) and redraws in the app's
   mode. `text_enhance` 0..100: 4-neighbour unsharp mask (amount /100) in `blit` before the table, the
   rect one pixel wider. Overlay Advanced rows Text enhance Off/20/40/60, Anti-flicker Off/On (page
   1036 px, einkd `-o` default 1100). Contrast softer: slope 1 + c/60. Deployed with the owner's OK (first
   write to driver state; the driver reads back `anti_flicker=1`, `work/device/2026-12-07-step5-deploy.log`).
   **Verified on the panel 2026-12-07** (owner: "Works"; no side-by-side comparison with Android yet).

## Cleaning as Bigme does it (2026-12-07)

Analysis: `docs/eink-driver.md` "How Bigme cleans the screen". Ghosting seen by the owner: Comic (REGAL) page
turns leave the previous image on light grays; redraws after taps. Log `work/device/2026-12-07-ghosting-manga.log`:
Comic page turns are single REGAL updates (Bigme does the same; its contrast 90 may hide it, guess); the redraws
after taps were einkd's delayed GC16 (e.g. 2 s after a footer update) and KOReader's own `full` requests.
Changed (owner: Bigme's behaviour; KOReader's menu and explicit requests stay honoured):
- `auto_clean` is now 0/1 = the driver's `clean_a2` switch, written per focused app (env `EINKD_CLEAN_A2`);
  Default/Video/Custom on. einkd's delayed GC16 is gone. Stored ms values are read as 1. Overlay row "Auto
  clean" Off/On.
- `clean_every` counts only updates ≥ 40 % of the screen and ≥ 800 ms apart (Bigme's `countFlushLimit`).
- Unchanged: KOReader's `full`/`flashui`/`flashpartial` → GC16; mode switch GC16 + mode (Bigme: mode, then
  GC16 400 ms later).
Deployed (driver reads back `clean_a2=1`, `work/device/2026-12-07-clean-a2-deploy.log`).
**Panel 2026-12-07** (owner): redraws after taps without a change are gone; ghosting about the same as before.
Open: whether a Comic contrast default (Bigme: 90 on an unknown scale) explains Android's cleaner look.

**Android comparison 2026-12-07** (owner, Bigme's reader `com.xrz.xreaderV3` set to Comic, Eink Center
settings changed, pages turned; `work/device/2026-12-07_android_logcat_compare.txt`, device clock 06:47-06:55):
- The owner: Android **ghosts as well** in that setup; ours is not clearly worse (observation, no side-by-side).
- Every app's policy carries `refreshFrequency=30` (logged `DisplayPolicy` of the reader, before and after the
  change); hwcomposer logs `threshold=30,cur=N`, N rising by one per counted commit (page turn, app start;
  several commits within the 800 ms rule count once) and **reset to 1 by a GC16** (certain from the log). The
  clean at 30 itself was not reached (max 26). Our presets have `clean_every` 0: candidate change: 30 in all
  presets (strong evidence that this is Bigme's default).
- Mode switches Fast -> HD 256 (`0x800000b1`) with `appAutoClean=0`: "wait last frames complete", then the HD
  commit, **no GC16** (4 times). Switches into Extreme (0xb3): GC16 full screen within ~100 ms (2 times). So the
  delayed clean noted in `docs/eink-driver.md` depends on auto clean or the target mode (strong evidence).
  einkd keeps its GC16 on every mode switch (less ghosting than Bigme's).
- Anti-flicker on (Default apps: file manager, settings): ~0.6 s after a commit hwcomposer asks SurfaceFlinger
  for a refresh and re-commits the same frame ("recommit for antiFlicker done"); off for the reader.
- The policy after the owner's change: `refreshMode=0x800000b1`, `appColorEnhance=80`, `appAutoClean=0`,
  `appColorMode=1`, i.e. the Magazine values (`docs/eink-driver.md` table), so colour mode 1 = Magazine (guess:
  the Comic choice did not stick, or the reader's own menu switched it; the commits also show Regal 0xb4 and
  Extreme 0xb3 from the reader's own refresh menu).
Panel photo 2026-12-07 (owner, overlay Advanced page opened over a manga page in HD, Custom contrast +40): the
page and the main page's labels showed through the overlay's black buttons. Cause: the overlay opened in the
app's mode and its page switches went out in DU. Fixed: open = GC16 of the overlay area, page switch = full
refresh (overlay renders at once with `RF_FULL`); button taps stay DU.
6. **KOReader:** "Display: Custom" in the plugin menu (per book: preset only; Custom values per app).
   **Built and verified on the panel 2026-12-07** (owner: "That works"): Settings > Screen > E-ink refresh mode >
   "Custom settings" (also in the file browser): the Advanced rows (waveform, auto clean, refresh every,
   scroll, contrast, brightness, dark level, bleach, text enhance, anti-flicker) as sub-menus showing the
   values in effect. A choice sends `CTL_APP_POLICY key=value` on a short control connection
   (`device/b6/einkd.lua` `control`); einkd stores the Custom value and selects Custom, its PROFILE makes the
   plugin store Custom for the book (file browser: KOReader's default).

Order rationale: 1–3 need no new hardware knowledge and give the visible Custom preset early; 4a decides
how 4–5 are built.

## Open questions for the owner

1. Slider ranges and defaults (contrast, brightness, dark level, text enhance, colour enhance): readable on
   Android without changes: `adb shell getprop | grep -i xrz` with each preset selected in Eink Center, plus
   screenshots of the Custom page. Needs Android booted from slot A (normal boot, nothing flashed). OK?
2. Side-by-side comparisons with Android need the same page on both systems; a reference book on both?
3. KOReader: Custom values per app (simple) or per book like the preset (more menu work)?
4. Bleach: Android offers background / icon / text separately. Is a single "lighter background" enough?
