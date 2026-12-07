# System apps: visual design

Decided 2026-12-07 (Niklas): the system apps (status bar, launcher, overlay with quick panel and power
menu, Settings, b6-screen) follow the look of PocketBook's "Line" theme (his PB1030); the home screen
shows the last book above the app grid; plan and host screenshots first, then the apps on the device.
References: `memory`/docs list CrossPoint and PocketBook; findings below.

## References (what was taken from them)

- **PocketBook Line theme** (PB1030 `rootfs_a`, `/ebrmain/themes/Line.pbt`; extracted only into `work/pb1030/`,
  never committed: proprietary). The `.pbt` file is `PocketBookTheme\x01`, a header (index end, cfg size,
  cfg offset, cfg compressed size), an index of 1880 entries `(size, offset, compressed size, "name:4")`
  and zlib-compressed bitmaps `u16 w, h, depth|0x8000 (mask), scanline` + 8-bit gray + 1-bit mask; the
  config (`theme.cfg`) is zlib text. Seen there (certain, from the files):
  - thin outline icons (~3 px strokes at 83 px), no fills;
  - home screen app icons plain; pressed/focused = the same icon white in a black circle;
  - quick panel ("ctrl_panel") toggles: icon in a circle, light gray = off, black with a white icon = on;
  - headers white with the window name in upper case (`title.style=1`, `header.font.uppercase=1`,
    `title.font=defaultb,44`), dialog title height 120, `border.radius=0`, separators 1 px black lines;
  - status panel: clock left (`panel.clockleft=1`), white background.
- **CrossPoint** (README, user guide): home = continue reading (cover, title, author, progress) + entries;
  settings grouped in lists with enumerated values; one action per row. Taken: the "continue reading"
  card and plain list rows.

The PocketBook bitmaps are not used. Icons come from **Tabler Icons** (MIT), the thin webfont weight
`tabler-icons-200.ttf` (stroke 1 of 24: 4 px at 96 px), loaded like the other fonts (tiny_ttf).
Text is **Noto Sans** (KOReader's copy; the system apps and KOReader then share one typeface), DejaVu as
fallback. `ui/fetch-fonts.sh` puts both into the host font directory; the rootfs installs Tabler into
`/usr/share/fonts/tabler/` and links `/usr/share/fonts/noto` to KOReader's fonts.

## Tokens (`ui/style.h`)

Panel 1072 x 1448, 300 dpi (1 mm = 11.8 px).

| Token | Value | Use |
|---|---|---|
| margin | 48 px | left/right content edge |
| header | 120 px, title Noto Bold 40 upper case, back arrow 120 x 120 left, 2 px line below | every page |
| row | 120 px, icon 56 px at the margin, text 38 px, value 32 px gray right, chevron | lists (Settings, apps) |
| separator | 1 px black, from the margin to the right edge | between rows |
| toggle | circle 128 px, icon 64 px, label 30 px below; off = gray 0xCC + black icon, on = black + white icon | quick panel, power menu |
| button | 3 px black border, corner radius 16, text 34 px; pressed = black, white text | actions |
| choice | pills (fully rounded, 3 px border, 12 px gap); selected = black | refresh mode, sleep time, ... |
| switch | 128 x 68 pill; off = white track, black knob left; on = black track, white knob right | on/off settings |
| text | 38 px regular; secondary 32 px gray 0x55; notes 28 px | |
| status bar | 64 px (einkd's bar surface): clock Noto Bold 34 left, title 30 centre, icons 40 right, 2 px line | |

Gray is used only for static parts (toggle off fill, secondary text): e-ink shows gray cleanly only with
GC16/REGAL, and pressed states are black/white (DU, fast). Whether the gray toggle fill flips cleanly with
einkd's UI class is to be checked on the panel (guess: needs the focus/page GC16 that already happens).

## Screens

1. **Status bar**: clock left, focused app's title centre, right: WiFi (`wifi` / none), USB (`usb`),
   charging (`bolt`), battery (`battery-1..4`, `battery-charging`) and percent. 2 px line below.
2. **Launcher (home)**:
   - top: last book card: cover (240 x 340, framed), title (bold, 2 lines), author (gray), progress bar
     with percent, "Continue reading" chevron; tap = KOReader with that book. No book yet: a hint line.
   - below a separator: app grid, 3 columns, icon 112 px + name 34 px; pressed = icon white in a black
     circle (as PocketBook).
   - Data: KOReader plugin `b6home` writes `/var/lib/b6/lastbook` (`path=`, `title=`, `author=`,
     `percent=`) when a book opens, on page changes (only when the percentage changes) and on close, and
     `lastbook.png` (cover, gray, fitted into 240 x 340) when it opens; the launcher re-reads them when the
     file changes (FOCUS/VISIBLE). "Continue reading" writes `path` to `/run/b6/koreader-open` and starts or
     focuses KOReader; the plugin opens it at start and on einkd VISIBLE (event `B6Visible`,
     `device/b6/input_einkd.lua`).
3. **Overlay main page (quick panel)**: header "Display: APP"; a row of toggles: Light (on/off; bulb),
   WiFi, Full refresh (`refresh`), Settings (`settings`); light slider row (`sun-low` - slider - `sun-high`,
   steps of 10 %); refresh mode as a segmented row (Default, Magazine, Comic, Video, Custom);
   "Advanced" row; X in the header closes.
4. **Overlay Advanced page**: back arrow; label + pill row per setting (rows 76 px: the page fits einkd's
   1100 px overlay surface).
5. **Power menu**: header "POWER", four toggles in a row: Shutdown (`power`), Reboot (`refresh`), Fastboot
   (`tool`), Android (`brand-android`); confirmation text below; Close.
6. **Settings**: header with back arrow; top page as a list with icons (WiFi `wifi`, Display and light
   `sun`, Sleep and power `battery`, Date and time `clock`, Soft keys `keyboard`, Info `info-circle`) and
   the current value on the right (network name, auto sleep, time zone); sub pages keep their content in
   the new button/segment/slider style.
7. **b6-screen** (Shutdown text fallback, restart messages): thin icon, title, text in Noto.

Not in scope now: einkterm's keyboard (einkd, not LVGL), KOReader's own UI.

## Status

- 2026-12-08 (Niklas): WiFi list rows show the state as text only ("connected", "saved", "unsupported
  security"), security as `lock` / `lock-open`, signal as `antenna-bars-1..5` (quality < 20 / 40 / 60 / 80 /
  above; out of range `antenna-bars-off`). Sliders: touch band 40 px around the track (`st_slider`), the
  default made them hard to grab. Quick panel: warmth row (`snowflake` / `flame`), light presets.
- 2026-12-07: deployed to the device (binaries, Tabler fonts in `/usr/share/fonts/tabler`, Noto link,
  KOReader port with `b6home`); `rootfs/build.sh` installs the fonts. The on-screen keyboard keeps no
  pressed style (`st_choice_ex(m, 0)`): with one, every key press redrew the whole keyboard.
- 2026-12-07 review (Niklas): choices rounded (pills), On/Off as switches, soft keys as list rows; the
  rest approved ("looks much better").
- 2026-12-07: references studied, tokens and screens above; host screenshots via `tools/ui_shots.py`
  (`work/ui-shots/before/`, `work/ui-shots/after/`). Waiting for Niklas's review before the device.
