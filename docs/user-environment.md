# User environment: KOReader, display server, status bar, apps

Analysis 2026-12-07. Sources: `koreader/koreader` 37c3f53 and `koreader/koreader-base` a5adbb4 (2026-12-06,
read-only clones in `work/src/`), Alpine edge package `koreader-2026.07.2-r0` (aarch64, unpacked in
`work/src/apk-koreader/`). Decided by the owner: KOReader as the reader app, option a (KOReader talks to our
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

## Decisions (owner, 2026-12-07)

1. einkd becomes a display server (surfaces, composition, input routing, status bar).
2. LVGL for launcher, status bar, settings, file manager (not packaged in Alpine: pinned source, built by us).
3. Soft keys: Home → launcher, Back/Menu → app, Vol± → page turn in KOReader; configurable later.
4. Power key on USB toggles the screen; unplugging with the screen off suspends (implemented, `docs/rootfs.md`).
5. Own protocol (option A); a browser later runs as one einkd client behind a nested compositor (Wayland) or
   Xvfb ("guest bridge"); Firefox/Gecko preferred, Chromium acceptable. For that the protocol gets a refresh
   class `auto` (einkd picks the waveform from the update rate), frame merging/limiting in einkd and full
   keyboard input to the focused app.
6. Status bar about 64 px (height to be tried on the panel); only one app visible at a time.

## Target architecture (owner, 2026-12-08)

The long-term user space follows PocketBook's model (`docs/eink-engine.md` "Target architecture"): einkd as the
e-ink display service on both kernels, **Qt 6 apps through an own Qt platform plugin for einkd** (launcher,
system apps, browser on Qt WebEngine, games), KOReader through its einkd backend, Debian as the distribution; no
Wayland. The LVGL status bar and launcher below stay on V1 until the Qt apps replace them. The owner's own
PocketBook apps and custom launcher are candidates for reuse. Order: mainline first, then this app track.

## Design draft: einkd display server (approved 2026-12-07; as built: "einkd v2" below)

### Roles and screen layout

| Role | Surface | Notes |
|---|---|---|
| `statusbar` | top strip, full width, ~64 px (5.4 mm at 300 dpi) | LVGL client: clock, battery %, charging, USB, later Wi-Fi |
| `app` | below the status bar, or full screen if the app asks (KOReader) | one focused app visible at a time |
| `launcher` | like `app`; Home focuses it | LVGL client, starts apps |
| `osk` (later) | bottom overlay, on demand | system on-screen keyboard; sends key events to the focused app |

einkd keeps every surface's last content, so switching apps needs no redraw by the app.

### Transport and messages

- UNIX `SOCK_SEQPACKET` `/run/einkd/display.sock`; fixed-size little-endian structs with a version field.
  One connection = one surface. Readable from LuaJIT FFI (as qtfb) and C.
- Surface memory: einkd creates `/dev/shm/einkd-<id>` (Y8, stride = width) and sends the name; the client maps it
  (named shm instead of fd passing: simpler from Lua).

| Direction | Message | Content |
|---|---|---|
| C→S | `HELLO` | version, role, flags (fullscreen, wants soft keys), app name |
| S→C | `CONFIGURE` | surface id, w, h, screen x, y, shm name; again on change |
| C→S | `DAMAGE` | x, y, w, h, refresh class (full, partial, ui, fast, a2, flash) |
| S→C | `VISIBLE` / `HIDDEN` | focus change; hidden apps should not draw |
| S→C | `INPUT` | batch of input_event (type, code, value, time), touch in surface coordinates, MT type B |
| S→C | `PREPARE_SLEEP` | serial, deadline (ms): draw the sleep screen now |
| C→S | `SLEEP_READY` | serial |
| S→C | `RESUMED` | |

### Display path

einkd composes damaged rectangles of visible surfaces into the screen buffer, maps the refresh class to Bigme
modes via the active profile (as today: fast 0xb2, hd 0xb1, regal 0xb4, extreme 0xb3, gc16 0x04) and keeps the
existing merge window and delayed GC16 clean.

### Input

einkd grabs `fts_ts_b6` (`EVIOCGRAB`; touch + soft keys). Touch goes to the surface under the first finger
(status bar or app), coordinates made surface-local. Soft keys: Home → system (focus launcher), the others to
the focused app; mapping in `/etc/einkd.conf`. The power key stays with `b6keys` / `b6-power-key`.

### Sleep

`b6-suspend pre` asks einkd first (`einkctl sleep`): einkd sends `PREPARE_SLEEP` to the focused app, waits for
`SLEEP_READY` (≤ 2 s) and for the panel update to finish, then `pre` switches frontlight and display off.
`post` sends `RESUMED`. This replaces the elogind plan (no eudev, no D-Bus).

### Migration of today's tools

einkterm + einkkbd become one terminal app (keyboard inside the app at first, system `osk` later); `einkctl`
and `eink-test` speak the new protocol; the old datagram socket is dropped.

Decisions for step 3 (owner, 2026-12-07):

7. Status bar and launcher are two programs (`b6-statusbar`, `b6-launcher`), each its own einkd client.
8. Launcher: grid of large tiles, 2 columns (icon + name).
9. Status bar: clock, battery % + charging, WiFi, USB, title of the focused app (einkd tells the bar).
10. Fonts: TrueType through LVGL's tiny_ttf (stb_truetype, no extra library) with a system font.
11. Quick panel (tap on the bar: frontlight, WiFi, sleep) comes with the Settings app, which needs the same
    controls.
12. Refresh-mode overlay: opened by a swipe down from the top edge or a tap on the status bar; contents are
    the four modes + "Full refresh" (later the quick panel). Modes are stored per app, permanently.
    KOReader: per book (document settings) and defaults by file type.

### Implementation order

1. einkd v2: protocol, surfaces, composition, input grab/routing, `einkctl`; terminal app ported. Self-tests
   with a fake panel and fake evdev.
2. KOReader port (Lua): `framebuffer_einkd.lua`, `input_einkd.lua`, `device/b6/device.lua` + `powerd.lua`,
   overlay directory and launcher entry.
3. LVGL: client library + LVGL display/input driver; status bar; launcher.
4. Sleep coordination (`PREPARE_SLEEP`), sleep screen in KOReader.
5. Settings (frontlight, power options, soft keys, refresh profile), file manager, SSH toggle.

## einkd v2 (implemented and verified on the panel 2026-12-07)

Code: `einkd/einkd.c` (server), `einkd/einkd_proto.h` (protocol), `einkd/einkd_client.h` (C client helpers),
`einkd/einkctl.c`, `einkd/einkterm.c` + `einkd/kbd.h`. Test: `tools/tests/test_einkd.py` (fake panel, touch
from a FIFO, Python protocol client). Service options: `/etc/conf.d/einkd`.

| Topic | As built |
|---|---|
| Socket | `SOCK_SEQPACKET` `/run/einkd/display.sock` (env `EINKD_SOCK`), messages = fixed LE structs with header `{magic "EIK2", type, len}`, protocol version 2 |
| Roles | `app`, `launcher` (one), `statusbar` (one), `control` (no surface: einkctl, b6-suspend) |
| Flags | `FULLSCREEN` (app covers the bar), `SLEEP` (app wants `PREPARE_SLEEP`) |
| Layout | bar 1072×64 at y 0 (`einkd -b`), app 1072×1384 at y 64, full screen 1072×1448 |
| Surfaces | `/dev/shm/einkd-<pid>-<id>`, Y8, stride = width, mode 0600, owned by the client's uid (SO_PEERCRED); kept while hidden, removed on disconnect |
| Focus | stack of apps + launcher, top = focused and visible; new apps take focus; on a focus change `HIDDEN`/`VISIBLE`, full recomposition from the kept surfaces, one GC16. The bar gets `HIDDEN`/`VISIBLE` when a full-screen app covers it |
| Damage | surface rect + refresh class; hidden surfaces only update their memory |
| Refresh classes | `full` → GC16; `partial`, `ui` → profile mode (default fast, magazine hd, comic regal, video extreme); `fast` → fast (DU); `a2` → extreme (A2); `auto` → profile mode, extreme when the app sent 4 other `auto` damages within the last second |
| Merging | as v1: one pending rect, sent 20 ms after the last request or 100 ms after the first; a different mode flushes first; delayed GC16 clean per profile |
| Touch | `EVIOCGRAB` on `fts_ts_b6`; the driver's stream (tracking ID repeated every ~10 ms) is reduced to changes; the surface under the first finger gets the whole gesture (all fingers) in surface coordinates, MT protocol B, `BTN_TOUCH` synthesised |
| Keys | Home → launcher to the front (press and release swallowed) if a launcher runs, else to the app; all other keys → focused app. Power key stays with b6keys |
| Sleep | `CTL_SLEEP`: `PREPARE_SLEEP` to the focused app if it set `SLEEP`, wait ≤ 2 s for `SLEEP_READY` (the app's updates are held until then and sent as one update of the final image: `docs/eink-engine.md` "Sleep screen as one update"), an app that draws none gets einkd's own: the screen blurred and faded with a small picture at the bottom right, `docs/eink-engine.md` "einkd's own sleep screen"), no delayed clean, wait 0.6 s after that update, reply; then hold all panel updates until `CTL_RESUME` (→ `RESUMED` to `SLEEP` apps). `b6-suspend pre`/`post` call `einkctl sleep`/`resume` |
| Control | `einkctl` with `profile P`, `clean`, `sleep`, `resume`, `list`, `home`, `focus ID`; `einkctl show [-F] VALUE` or `FILE.pgm` is a test app |
| Terminal | `einkterm`: one app = terminal + on-screen keyboard (bottom 416 px of its surface); 67 × 30 at scale 2 below the bar, `-F` full screen; soft keys Esc, Tab (Home while no launcher runs), Up, Down, Ctrl-C |

Verified on the panel 2026-12-07 (the owner; log `work/device/2026-12-07_alpine/einkd2_deploy.txt`), certain:
layout (blank 64 px bar area, terminal 67 × 30, keyboard at the bottom); typing on the on-screen keyboard and
soft keys (Back = Up recalls history, right-most = Ctrl-C) via einkd's input routing; power key on USB switches
screen and frontlight off and on with the terminal intact (sleep handshake + hold); a full-screen app
(`einkctl show -F -t 5 0`) covers the whole screen and the terminal is recomposed cleanly after it exits.

Open / not built yet:
- Soft-key mapping file `/etc/einkd.conf` (mapping is fixed for now) and an `osk` role.
- The 1.2 s wait before sleep is a guess at the panel's update time; the driver's completion signal is unknown
  (guess). Check on the panel that the sleep screen is complete before `fb0/blank` 4.
- `CONFIGURE` is only sent once; changing the bar height at runtime is not supported.
- Touch coordinates are taken 1:1 as screen pixels (certain from EVIOCGABS, `docs/hardware.md`).

## LVGL apps: status bar and launcher (2026-12-07, step 3)

Code: `ui/` (`ui/build.sh [aarch64|host]`, LVGL 9.6.0 pinned by version + sha256, config = template +
`ui/lv_conf.sh`). `b6lv.c`: LVGL renders straight into the einkd surface (L8 = Y8, direct mode), each
rendered area = one DAMAGE; touch is LVGL's pointer, read on every input frame (event mode); the periodic
refresh timer is deleted, so an idle app does not wake up. Fonts via tiny_ttf from Alpine's `font-dejavu`
(text) and `font-awesome-free` (icons, OTF/CFF works). `B6LV_DEBUG=1` logs flushes and messages.

| Program | As built |
|---|---|
| `b6-statusbar` | clock (minute), title of the focused app (new einkd message `FOCUS`; names from the app list, launcher = "Home"), WiFi (`wlan0` operstate), USB (`musb-hdrc` state configured), charging, battery icon + %; sysfs every 5 s |
| `b6-launcher` | 2-column tiles from `/usr/share/b6/apps/*.app` (`name`, `icon` = Font Awesome code point, `exec`, `client`); tap: focus the running client (einkd LIST/FOCUS) or start `exec` detached (log `/var/log/b6-apps.log`), "Starting …" until the app shows |

Services `b6-statusbar`, `b6-launcher` (supervise-daemon), started after einkterm: the launcher is in front
after boot. Test: `tools/tests/test_ui.py` (host einkd, fake panel and sysfs). Verified on the host only;
not yet on the panel (antialiased text with the fast waveform is open).

## Refresh modes: per-app profiles and the overlay (2026-12-07)

The einkd profile (default = fast, magazine = HD, comic = REGAL, video = extreme; einkd.h) follows the app
in front instead of being global.

- **Effective profile** of an app: temporary (`SET_PROFILE` without `PERSIST`, e.g. one KOReader book)
  → stored for its client name (`$EINKD_STATE`, default `/var/lib/einkd/profiles`, lines
  `profile<TAB>name`) → einkd's default (`-p`, `einkctl profile`). `einkctl list` shows `profile=`; `FOCUS`
  carries it to the status bar and the overlay.
- **Overlay** (role 5, one client, `b6-overlay`, `ui/overlay.c`): full width, `-o` height (default
  560 px), below the bar if the bar is visible, else at the top. einkd opens it on a tap on the bar or a
  downward swipe of ≥ 120 px starting in the top 40 px (only while an overlay client runs); a short tap
  in that edge strip goes to the app after release. While open it is modal: a touch outside or Back
  closes it (the app gets neither); a focus change and sleep close it too. Closing redraws its area
  with GC16. `einkctl overlay open|close`.
- **A mode change** (overlay, `einkctl`, an app's `SET_PROFILE`) that changes the mode of the app in
  front refreshes the whole screen at once: GC16, then the content in the new mode, not cleaned again
  (verified on the panel 2026-12-07: before, the new mode showed only with the next page turn). DU and A2
  leave an unchanged image as it is, so for Default/Video the GC16 is the visible part. Delayed GC16
  clean only in Default and Video, as Bigme's presets (Magazine/Comic keep their own image).
  Default and Video look alike on a still page; they differ in speed and ghosting while content moves.
- **Full refresh in Magazine/Comic** (KOReader paints a book's first page and every 6th page "full",
  "Full refresh" button, focus change, sleep screen): GC16, then the same rect in HD/REGAL, so the page
  ends in the chosen mode (panel 2026-12-07: a manga's first page stayed GC16 until the next page turn).
- **Choosing a mode** in the overlay = `CTL_APP_PROFILE`: einkd stores it for the app's name, unless
  the app said `FL_PROFILE` at HELLO; then the app gets `PROFILE` and decides.
- **KOReader** (`FL_PROFILE`, plugin `koreader/plugins/b6einkmode.koplugin`, linked into the overlay
  by `b6-koreader`): with a book open the choice is stored in the book's settings (`b6_eink_mode`) and
  applied while it is open; in the file browser it becomes KOReader's app default (`PERSIST`). Opening a
  book: its own mode → by file type (`b6_eink_by_type`; CBZ/CBR/CB7/CBT = comic) → app default; closing
  returns to the app default. Menu: Settings → Screen → E-ink refresh mode (book, defaults by file type).

Tests: `test_einkd.py` (profiles, storage, FL_PROFILE, gestures, modal overlay, Back), `test_ui.py`
(bar tap opens the overlay, "Magazine" sets the profile), `test_koreader_b6.py` (PROFILE → plugin →
per-book `SET_PROFILE`, file type default, close). Verified on the host only.
Verified on the panel 2026-12-07: overlay on a bar tap, mode switching in KOReader, immediate switch.
Open: ghosting of Video vs Default with moving content; PDF/DjVu default (now the app default).

## Soft keys (2026-12-07)

The owner: page turns on Vol± are not needed; keys 4 and 5 carry "Apps" and "Settings" icons, so they should
be configurable, not volume keys. Decided: all five keys configurable; defaults 1 menu, 2 home, 3 back,
4 home (launcher), 5 overlay (Eink Center); config file plus an overlay page; actions System, page turns,
start an app, frontlight, KOReader actions.

- **Hardware** (`docs/hardware.md`): left to right KEY_MENU, KEY_HOME, KEY_BACK, KEY_VOLUMEDOWN, KEY_VOLUMEUP.
- **einkd** maps them by `/etc/b6-keys.conf` (env `EINKD_KEYS`; lines `N=ACTION`, N = 1..5; missing file or
  lines = defaults; einkd rewrites the file on a change). `CTL_KEYS` reads and sets them (`einkctl keys
  [N=ACTION ...]`, the overlay's Keys page).
- **Actions.** Passed to the focused app as a key: `menu` (KEY_MENU), `back` (KEY_BACK; closes an open
  overlay first), `next` / `prev` (KEY_PAGEDOWN / KEY_PAGEUP), `ko:ID` (KEY_MACRO1 + N − 1). Done by the
  system: `home` (launcher to the front; to the app if there is no launcher), `overlay` (open/close),
  `refresh` (full GC16), `sleep` (runs `b6-power-key`, as the power button), `light` (`b6light toggle`: off,
  or the last values again; 40/40 if none are known, a guess), `app:NAME` (LAUNCH to the launcher: start or
  focus the app with that name, as a tile tap), `none`.
- **KOReader** (`koreader/frontend/device/b6/device.lua`): page down/up = RPgFwd/RPgBack; B6Key1..5 go to
  `plugins/b6keys`, which reads the file at that moment and runs the dispatcher action ID
  (`frontend/dispatcher.lua`: toc, bookmark_browser, go_to, next_chapter, prev_chapter, book_map,
  fulltext_search, night_mode, show_menu, show_config_menu, history, show_frontlight_dialog are on the
  overlay page; any other ID works in the file). Like other key bindings this works while the reader or the
  file browser is in front, not inside an open KOReader menu (strong evidence, KOReader's key routing).
- **einkterm**: page down/up send ESC [6~ / ESC [5~. Its old Vol± mapping (Down, Ctrl-C) no longer
  arrives with the default actions.
- **Settings app** (first in the overlay, moved 2026-12-07): "Soft keys" → one row per key with its action → a tap opens the choice page
  (groups System, Apps from the app list, KOReader); a choice is stored, back on the keys page.
- Known gap: the `light` action switches the LEDs directly; KOReader's own frontlight state does not learn of
  it (its frontlight dialog may show the old level until changed there).
- The keys page moved to the Settings app (2026-12-07, `docs/settings-app.md` step 2).
- Self-tests: `test_einkd.py` (test_keys), `test_ui.py` (Keys page, app key), `test_koreader_b6.py` (keys
  under qemu, b6keys plugin with host Lua), `test_b6light.py` (toggle). Deployed and verified on the panel 2026-12-07 (owner: "Works").

## KOReader port (2026-12-07)

Code: `koreader/frontend/device.lua` (picks the B6 device when einkd's socket exists, else KOReader's own
probing), `koreader/frontend/device/b6/`: `einkd.lua` (protocol v2 over LuaJIT FFI), `framebuffer_einkd.lua`
(full-screen surface, BB8, refresh classes → einkd's), `input_einkd.lua` (INPUT → evdev tables;
PREPARE_SLEEP / RESUMED → fake keys IntoSS / OutOfSS as on the Kindle), `device.lua`, `powerd.lua`
(battery from sysfs; frontlight via `b6light`: intensity 0..100 = cold + warm up to 190, warmth = warm
share). Launcher `/usr/local/sbin/b6-koreader`: symlink overlay of `/usr/lib/koreader` in `/run/koreader-b6`
with our two entries, KOReader's restart loop (exit 85), SIGTERM passed on; books in `/root/Books`
(`B6_BOOKS`), settings in `/root/.config/koreader`. Service `koreader` (not in the runlevel yet).
Soft keys: Home/Menu/Back as named, Vol− = next page, Vol+ = previous page. KOReader does not suspend,
power off, reboot or switch WiFi: the system does (`canSuspend` etc. = no).

Self-test `tools/tests/test_koreader_b6.py`: overlay build; with the package (`work/src/apk-koreader/x`) and
a musl sysroot (`work/ko-sysroot`: the device's `/lib` + `/usr/lib` without KOReader) the modules run under
`qemu-aarch64-static` against a host einkd: draw + damage, tap, soft key, sleep handshake answered at once
(not by einkd's 2 s timeout), resume. Manually under qemu (2026-12-07): full KOReader start → file manager
on the fake panel, tap opens a book, `einkctl sleep` → "Sleeping" screen, handshake 1.25 s, resume clears it.

**Blocker on the device (certain):** KOReader exits with SIGILL while building its font list.
`debug.exception-trace`: undefined instruction in `libharfbuzz.so.0` at offset 0x2cc14 = `ldaddal`
(`hb_blob_reference`), an ARMv8.1 LSE atomic; the MT6765's Cortex-A53 (`CPU part 0xd03`, features without
`atomics`) is ARMv8.0. Instructions beyond ARMv8.0 in the package (objdump count): libkoreader-djvu 1378,
libharfbuzz 510, libzmq 72, libleptonica 38, liblunasvg 30, libkoreader-cre 7, libk2pdfopt 7; luajit,
mupdf and Alpine's system libraries none. Cause (strong evidence): Alpine builds the desktop flavour
(`EMULATE_READER`), for which `koreader-base/Makefile.defs` uses `-march=native` unless `CI` is set, on a
build machine with ARMv8.1+. Log: `work/device/2026-12-07_alpine/koreader1_sigill.txt`.

**Fix: own build `koreader@b6` (2026-12-07).** `koreader/build-apk.sh` rebuilds the same aports recipe
(pinned commit and hash) with KOReader's Cortex-A53 flags (`-march=armv8-a+crc+crypto -mtune=cortex-a53`)
as `2026.07.2-r100` in an Alpine aarch64 chroot under qemu (about 50 min on the laptop, tests off).
`tools/armv80_check.py` on the result: 45 ELF files, 0 unguarded ARMv8.1+ instructions (Alpine's package:
2680). Installed from the local repository `/var/lib/b6-apk/koreader` with the tag `@b6`, so Alpine's
package never replaces it. Verified on the panel (owner, certain): KOReader starts, file browser, opening a
book. Not yet reported: page turns (tap, Vol±), frontlight, sleep screen via the power key.
