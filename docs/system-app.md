# Resident system app: status bar, quick menu, power menu (design, 2026-12-12)

Decided (Niklas 2026-12-12): status bar, quick menu and power menu become **one resident Qt app** on the Debian
mainline root; einkd keeps a minimal fallback for power-off/restart. KOReader and later apps run as user `b6`;
languages English (default) and German. Design reviewed by Niklas 2026-12-12 (decisions in section 12).

Context: einkd v2 protocol and roles (`docs/user-environment.md` "einkd v2"), visual tokens (`docs/ui-design.md`),
Settings/quick panel decisions (`docs/settings-app.md`), target architecture (`docs/eink-engine.md`: Qt 6 with an
own einkd platform plugin, software rendering, no Wayland). Today's LVGL programs (`b6-statusbar`, `b6-overlay`)
are the functional reference; they are retired when this app works.

## 1. Scope

| In the system app (`b6-system`) | Not in it |
|---|---|
| Status bar: clock, focused app's title, WiFi, USB, charging, battery % | Launcher/home screen: separate Qt app (proposal, open question Q1) |
| Quick menu (tap or swipe down on the bar): frontlight (on/off, −/+, presets), WiFi on/off, refresh mode of the focused app + full refresh, sleep now, "Settings…" | Settings app: separate Qt app (pages from `docs/settings-app.md`) |
| Power menu (power key held 1.5 s): Power off, Restart, Fastboot, Cancel | Rescue: 8 s hold → fastboot stays in b6keys (no UI involved) |
| System notices: low battery, battery critical → power off, charging complete, USB connected (stay awake) | KOReader's own sleep screen (KOReader draws it) |
| Off-screen / "Restarting" screens before power-off/restart (today `b6-power` via einkd) | |

## 2. Process model

- One process, `b6-system`, a systemd unit (`Restart=always`, `RestartSec=1`), started after einkd, **user `b6`**
  (proposal Q3). It holds **two einkd connections**: the bar surface (role `statusbar`) and the overlay surface
  (role `overlay`). einkd needs no change for this: one connection = one surface, and a process may open
  several (already true; the LVGL bar and overlay are two processes only by history).
- Qt side: two top-level `QQuickWindow`s; the einkd platform plugin (section 3) maps each window to its own
  einkd connection, the role taken from a window property (`b6.role` = `statusbar` | `overlay` | `app`).
- Resident: started once at boot, never exits on its own. Start-up cost (QML load, ~1 s guess on the A53) is
  paid once; opening the quick menu or the power menu is a visibility change of an already loaded window.
- If the process dies or hangs: systemd restarts it (bar back within ~2 s, guess). While it is gone, einkd's
  fallback power menu (section 6) and the 8 s fastboot hold keep the device controllable.

## 3. Prerequisite: Qt platform plugin `einkd` (QPA)

The system app, the launcher, Settings and every later Qt app draw through one plugin, so it comes first.

- Qt 6.8 from Debian trixie (`qt6-base`, `qt6-declarative`), **software rendering**: Qt Quick's `software`
  scene graph backend (no mainline GPU driver for the PowerVR GE8320; strong evidence), Widgets raster.
- Plugin `libqeinkd.so` (`QT_QPA_PLATFORM=einkd`), C++, on `einkd/einkd_client.h`:
  - `QPlatformIntegration` + `QPlatformScreen` (1072 × 1448, 300 dpi, Y8 shown as `Format_Grayscale8`);
  - per top-level window one einkd connection: HELLO with role/flags/app name, CONFIGURE → window geometry,
    backing store renders straight into the einkd shared-memory surface (Y8, no copy), `flush()` → DAMAGE with
    the dirty region's bounding rectangles;
  - **refresh class per update**: default `auto` (einkd picks the profile mode, A2 for fast sequences);
    windows/items can ask for a class: a window property for the default (`b6.refresh`) and a small C++/QML API
    (`B6Eink.requestRefresh(item, "full" | "ui" | "fast" | "a2")`) for the next flush, as PocketBook's inkview
    does;
  - input: einkd INPUT events → `QWindowSystemInterface` (touch as `QTouchEvent` with MT protocol B already
    reduced by einkd; soft keys as key events: Back = `Qt::Key_Back`, Menu = `Qt::Key_Menu`, …);
  - VISIBLE/HIDDEN → window exposure; PREPARE_SLEEP → a signal to the app (`B6Eink.prepareSleep`) and
    SLEEP_READY after the app's handler returns (≤ 2 s); FOCUS (bar only) → focused app title.
- Fonts: fontconfig with Noto Sans (KOReader's copy) + DejaVu fallback + Tabler Icons, as the LVGL apps.
- Same plugin for all Qt apps; the system app only adds roles (`statusbar`, `overlay`), which einkd allows once
  each.

## 4. UI technology

**Qt Quick (QML) + C++ backends** (proposal, Q2): QML for the screens, C++ for system access (sysfs, D-Bus,
einkd control). Reasons: Niklas's `inkpad-office` apps are Qt Quick + C++ (component reuse: launcher, lists,
dialogs), fast UI iteration, one style singleton for the tokens of `docs/ui-design.md`. The software scene graph
tracks dirty regions, so small changes (clock, battery) flush small rectangles. Widgets would be lighter but
would split the app track into two toolkits.

E-ink rules carried into the QML style (from `docs/ui-design.md`): no animations or transitions (all
`Behavior`s off; `Qt.application` animation driver disabled), black/white for pressed states (fast/DU), gray
only for static parts, page and menu opening as `full`/GC16 where gray appears, otherwise `ui`.

## 5. Status bar and quick menu: data sources

| Item | Source | Update |
|---|---|---|
| Clock | local time | once per minute at the minute boundary (one small DU flush) |
| Focused app title | einkd FOCUS message (bar connection) | on focus change |
| Battery %, charging | `/sys/class/power_supply/battery` (our MT6357 gauge), `mt6370-charger` | power_supply uevents (netlink via `QSocketNotifier`), plus every 5 min |
| USB host / charger | `mt6370-charger` `online`/`type`, b6-power-key's USB state | uevents |
| WiFi | systemd-networkd over D-Bus (`org.freedesktop.network1`: wlan0 operational state) + `b6-wifi.service` active state (systemd D-Bus) | D-Bus signals |
| Frontlight | `b6light status` / `/run/b6light` | on open of the quick menu and after own changes |
| Refresh mode of the focused app | einkd PROFILE / control request | on open |

No polling loops faster than once a minute; the bar redraws only changed items (e-ink and power: every redraw
is a panel update).

Actions:

| Action | How | Privilege (as user b6, Q3) |
|---|---|---|
| Frontlight | `b6light` (as today) | group b6 (done in D3) |
| WiFi on/off | systemd D-Bus StartUnit/StopUnit `b6-wifi.service` | polkit rule: group b6 may start/stop this unit |
| Refresh mode, full refresh | einkd control (`CTL_PROFILE`, clean) | einkd socket (0666) |
| Sleep now | start `b6-sleep.service` (oneshot: `b6-suspend`) | polkit rule for that unit |
| Power off / Restart | `b6-power shutdown|reboot` as root via `b6-power@.service` (off-screen first, then systemd) | polkit rule for that unit |
| Fastboot | `b6-power@fastboot.service` | polkit rule |
| Settings… | start the Settings app (launcher protocol, `LAUNCH settings`) | einkd |

## 6. Power menu and einkd fallback

- b6keys (root, power key): held 1.5 s → `einkctl overlay power` (as today); einkd sends PAGE(power) to the
  overlay client = `b6-system`, which shows its power menu.
- **Fallback in einkd** (new): if no overlay client is connected, or it does not answer PAGE within 1 s, einkd
  draws a minimal power menu itself (PSF font as einkterm: "Power off", "Restart", "Cancel", large touch
  targets), and runs `b6-power shutdown|reboot` on a tap (einkd runs as root). The fallback has no dependency on
  Qt, D-Bus or the system app.
- 8 s hold → fastboot directly (b6keys), unchanged.
- Off-screen: `b6-power` keeps drawing the off/restart screen through einkd (works without the system app).

## 7. Sleep, battery notices, idle

- The bar does not take part in the sleep handshake (only the focused app does). On RESUMED the bar redraws
  clock and battery once.
- Low battery: notice at 15 % and 5 % (overlay toast, one GC16), at the gauge's empty level (or 3 %) the app
  starts `b6-power@shutdown` with a "Battery empty" screen. Thresholds: proposal, Q5.
- Auto sleep after idle (Settings decision: default 10 min) stays in einkd/b6-suspend; the system app only shows
  the setting later in Settings.

## 8. Languages

Qt Linguist translations (`.ts` → `.qm`), English source strings, German translation; the language follows
`LANG` (`/etc/default/locale`, en_US.UTF-8 by default); the Settings app will offer the switch later (writes
`/etc/default/locale` through a polkit-allowed helper, restarts the UI units).

## 9. Build and packaging

- Native arm64 build in an arm64 trixie chroot under qemu-user (mmdebstrap in the tool root, as the Debian
  root; `qt6-base-dev`, `qt6-declarative-dev`, `qt6-tools-dev`, cmake). Cross-compiling Qt 6 with Debian
  multiarch is possible but fragile; the chroot build is slower (C++ under qemu: minutes) but needs no special
  setup. Host-side tests use an amd64 build of the same sources in the tool root.
- Output as Debian packages (`b6-qpa-einkd`, `b6-system`), installed by `debian/build.sh` like the firmware and
  KOReader packages; later in our signed apt repository (updates).
- Tests (`tools/tests/`): the plugin against the host einkd with the fake panel of `test_einkd.py` (offscreen
  amd64 build): HELLO/role, damage rectangles, refresh class, touch → QML tap; the system app with fake sysfs and
  a fake D-Bus (`dbus-daemon --session` in the tool root) for battery/USB/WiFi states and the action calls.

## 10. Steps

| Step | Content | Done when |
|---|---|---|
| Q0 | arm64 Qt build chroot, CMake skeleton, packaging, host test harness | a QML "hello" runs offscreen on the host |
| Q1 | QPA plugin `einkd`: one window, damage, refresh classes, touch, soft keys, sleep signal | a QML test app on the panel: taps, partial updates, GC16 on request (Niklas checks) |
| Q2 | `b6-system` status bar (replaces `b6-statusbar`) | bar on the panel, updates as listed in section 5 |
| Q3 | quick menu (replaces the overlay's quick panel and refresh-mode page) + polkit rules | all actions work as user b6 |
| Q4 | power menu + einkd fallback + off-screen path | power off/restart from both; fallback with `b6-system` stopped |
| Q5 | notices (battery), German translation, LVGL bar/overlay retired on Debian | — |
| Q6 | rotation (einkd composition + touch, CONFIGURE on change, plugin orientation), Rotate toggle | bar and a Qt app in landscape, touch correct |

Afterwards: launcher and Settings as Qt apps on the same plugin.

## 11. Open questions (for Niklas)

- **Q1 Launcher inside `b6-system` or separate?** Proposal: separate app (home screen with last book and app
  grid), so a crash of the launcher or a heavy home screen never takes the bar and the power menu with it; it
  shares the QML components and the plugin.
- **Q2 Qt Quick (QML) or Widgets?** Proposal: Qt Quick + C++ (as `inkpad-office`).
- **Q3 Privileges:** proposal: `b6-system` runs as user b6; root actions through narrow polkit rules (start/stop
  of `b6-wifi`, `b6-sleep`, `b6-power@*` units only). Alternative: run it as root like the LVGL apps (simpler,
  but a large Qt process with input handling as root). Needs the `polkitd` package (+ a few MB).
- **Q4 Quick menu contents:** frontlight, WiFi, refresh mode + full refresh, sleep now, Settings — anything else
  (e.g. rotation, USB/MTP on/off, screenshot)?
- **Q5 Battery thresholds:** notice at 15 % and 5 %, power off at 3 % (or the gauge's empty voltage)?

## 12. Decisions (Niklas 2026-12-12)

- **Q1**: launcher and Settings are separate apps; `b6-system` holds bar, quick menu, power menu, notices.
- **Q2**: Qt Quick (QML) + C++, to reuse parts of `inkpad-office`.
- **Q3**: `b6-system` runs as user b6; root actions only through the narrow polkit rules of section 5.
- **Q4** quick menu layout, top to bottom:
  1. row of circle toggles: **WiFi**, **Rotate**, **USB on/off**, **Full refresh**;
  2. **brightness** and **warmth** sliders, **presets** below them;
  3. **refresh modes** (of the focused app);
  4. divider, then a bottom row: **Advanced refresh** (per-app modes) on the left, **Settings** shortcut on the
     right.
  "Sleep now" is not in the menu (the power key does it).
- **Q5**: battery notice at 15 % and 5 %, automatic power-off at **2 %**.

Consequences found:
- **Rotate** needs work outside the system app: einkd composes, lays out the bar and maps touch for portrait
  only, and CONFIGURE is sent once. Rotation = einkd rotates composition and touch (90° steps), sends a new
  CONFIGURE to every surface (bar width changes to 1448), apps re-lay out (Qt: screen orientation change in the
  plugin); KOReader rotates internally and needs its own handling (it keeps a portrait surface or follows the
  CONFIGURE). Own step **Q6** after Q5; the toggle stays hidden until then.
- **USB off** stops the gadget (`b6-usb`: MTP, both serial ports, the USB network). That also removes SSH over
  USB and the serial fallback shell; WiFi SSH remains. Proposal: USB off lasts until the next unplug/replug or
  reboot, not permanently, so a lost WiFi never locks the device out.
- **Full refresh** as a toggle-styled button: one GC16 of the whole screen after the menu closes (the menu
  itself would otherwise be in the refreshed picture).
- Power-off at 2 %: the gauge's 2 % must lie above the voltage where the PMIC cuts off under load; the discharge
  run to cutoff (still open, `docs/battery-gauge.md`) checks that; until then also a voltage floor (3.45 V,
  proposal: just above the stock SHUTDOWN_GAUGE0_VOLTAGE 3.40 V, `docs/battery-gauge.md`).
