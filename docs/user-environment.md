# User environment: KOReader, display server, status bar, apps

Analysis 2026-12-07. Sources: `koreader/koreader` 37c3f53 and `koreader/koreader-base` a5adbb4 (2026-12-06,
read-only clones in `work/src/`), Alpine edge package `koreader-2026.07.2-r0` (aarch64, unpacked in
`work/src/apk-koreader/`). Decided by Niklas: KOReader as the reader app, option a (KOReader talks to our
display service); later a launcher and basic apps (settings, file manager, SSH, …) with a system status bar
and navigation.

## Findings

| Finding | Source | Confidence |
|---|---|---|
| Device ports are Lua classes in `frontend/device/<platform>/` (Generic subclass: screen, input, powerd, suspend, network); `frontend/device.lua` picks one from the platform suffix in `git-rev` (`v…_kobo`), else falls back to SDL | `frontend/device.lua`, `version.lua` | certain |
| A framebuffer backend extends `ffi/framebuffer.lua`: provide `self.bb` (BlitBuffer over shared memory) and `refresh*Imp(x, y, w, h)` per refresh class (Full, Partial, UI, Fast, A2, Flash*) | `ffi/framebuffer.lua` | certain |
| **`ffi/framebuffer_qtfb.lua` + `ffi/input_qtfb.lua` are a pure-Lua (LuaJIT FFI) client of a display server** on the reMarkable (rm-appload): shared memory + UNIX socket, refresh-mode and damage messages out, touch/pen/button messages in. Same model as einkd | koreader-base | certain |
| Input backends: `is_ffi`, `open`, `close`, `closeAll`, `waitForEvent(sec, usec)` → `true, {input_event tables}` or `false, ETIME`. A device passes its own via `Input:new{ input = … }` (`Input:init` keeps a preset `self.input`) | `frontend/device/input.lua` | certain |
| Real e-reader ports read evdev through the C module `libs/libkoreader-input.so`; **the Alpine package does not ship it** (SDL build: `framebuffer_SDL3`, `input_SDL3`) but ships all `ffi/*.lua` backends incl. qtfb | package file list | certain |
| Alpine package: 103 MB download, 212 MB installed, musl, depends on SDL3, bash, procps-ng; `git-rev` = `v2026.07.2` (no platform → SDL) | APKINDEX, package | certain |
| Our panel: ED060KC6C1, 6″ 1448×1072 → **300 dpi**, black and white; einkd canvas 1072×1448 Y8 = KOReader `BB.TYPE_BB8`, no conversion | `docs/hardware.md`, `einkd/einkd.h` | strong evidence (dpi from panel model) |
| Soft keys on `fts_ts_b6`: Menu 139, Home 102, Back 158, VolDown 114, VolUp 115 | `docs/hardware.md` | certain |

**Conclusion (strong evidence):** a B6 port needs **no KOReader rebuild**: Alpine's package plus Lua files of
our own: `device/b6/device.lua` (+ `powerd.lua`), a framebuffer and an input backend for einkd (each ~150–250
lines, modelled on qtfb), and a `device.lua` that selects `b6`. Delivered as an overlay directory (symlinks to
`/usr/lib/koreader` + our files) so that `apk upgrade` of koreader keeps working. Upstreaming later is possible.

## Consequence for einkd: from shared canvas to display server

einkd today: one shared canvas, anyone may draw, no input handling (einkterm/einkkbd read evdev themselves).
That is enough for one full-screen program, not for a status bar plus apps. The qtfb model, which KOReader
already supports, gives the target:

- **Clients** connect over a UNIX `SOCK_SEQPACKET` socket and get their own shared-memory surface
  (Y8, app area or full screen); they send damage + refresh class; einkd composes and picks the waveform.
- **einkd owns the input devices** (`EVIOCGRAB` on `fts_ts_b6`) and routes: touches to the surface under the
  finger, soft keys either to the system (e.g. Home → launcher) or to the focused app.
- **Status bar** = a system surface at the top (clock, battery, USB/charging, Wi-Fi later), drawn by einkd or a
  small client; hidden while a full-screen app (KOReader) has focus.
- **Sleep**: the power key goes to the system policy; before suspending it tells the focused app
  ("prepare for sleep"), waits for its acknowledgement (KOReader draws its sleep screen), then `b6-suspend`.
  This is logind's delay inhibitor carried in einkd's protocol: **it would make elogind + eudev unnecessary**
  (revisit the STATUS step-7 plan when the protocol is designed).

## Open decisions

1. einkd → display server as above (recommended), or KOReader takes the whole screen and input exclusively
   (einkterm/einkkbd stopped while it runs; no status bar, no system navigation).
2. Toolkit for launcher, settings, file manager: e.g. LVGL (C, touch, partial-flush callback = einkd damage),
   KOReader's Lua UI (apps as KOReader plugins: one process, no system status bar), or own minimal widgets.
3. Soft-key assignment (proposal: Home → launcher, Back/Menu → app, Vol± → page turn in KOReader).
4. Power-key ownership with KOReader (system policy + prepare-for-sleep message, as above).
