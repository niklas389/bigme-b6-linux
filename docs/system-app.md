# Resident system app: status bar, quick menu, power menu (design, 2026-12-12)

Decided (the owner 2026-12-12): status bar, quick menu and power menu become **one resident Qt app** on the Debian
mainline root; einkd keeps a minimal fallback for power-off/restart. KOReader and later apps run as user `b6`;
languages English (default) and German. Design reviewed by the owner 2026-12-12 (decisions in section 12).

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
  einkd connection, the role taken from a window property (`b6Role` = `statusbar` | `overlay` | `app`; as built
  in Q1, list in `qt/qpa/qeinkd.h`).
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
    windows can ask for a class: window property `b6Refresh` (default) and `b6RefreshNext` (next flush only,
    reset by the plugin); as built in Q1;
  - input: einkd INPUT events → `QWindowSystemInterface` (touch as `QTouchEvent` with MT protocol B already
    reduced by einkd; soft keys as key events: Back = `Qt::Key_Back`, Menu = `Qt::Key_Menu`, …);
  - VISIBLE/HIDDEN → window exposure; PREPARE_SLEEP → a signal to the app (`B6Eink.prepareSleep`) and
    SLEEP_READY after the app's handler returns (≤ 2 s); FOCUS (bar only) → focused app title.
- Fonts: fontconfig with Noto Sans (KOReader's copy) + DejaVu fallback + Tabler Icons, as the LVGL apps.
- Same plugin for all Qt apps; the system app only adds roles (`statusbar`, `overlay`), which einkd allows once
  each.

## 4. UI technology

**Qt Quick (QML) + C++ backends** (proposal, Q2): QML for the screens, C++ for system access (sysfs, D-Bus,
einkd control). Reasons: the owner's `inkpad-office` apps are Qt Quick + C++ (component reuse: launcher, lists,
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
| Q1 | QPA plugin `einkd`: one window, damage, refresh classes, touch, soft keys, sleep signal | a QML test app on the panel: taps, partial updates, GC16 on request (the owner checks) |
| Q2 | `b6-system` status bar (replaces `b6-statusbar`) | bar on the panel, updates as listed in section 5 |
| Q3 | quick menu (replaces the overlay's quick panel and refresh-mode page) + polkit rules | all actions work as user b6 |
| Q4 | power menu + einkd fallback + off-screen path | power off/restart from both; fallback with `b6-system` stopped |
| Q5 | notices (battery), German translation, LVGL bar/overlay retired on Debian | — |
| Q6 | rotation (einkd composition + touch, CONFIGURE on change, plugin orientation), Rotate toggle | bar and a Qt app in landscape, touch correct |
| Q7 | auto-rotate: accelerometer (SC7A20) on mainline, `b6-system` follows it, Auto-rotate toggle | turning the device rotates the UI; off keeps the orientation |

Afterwards: launcher and Settings as Qt apps on the same plugin.

## 11. Open questions (for the owner)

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

## 12. Decisions (the owner 2026-12-12)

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
  CONFIGURE). Own step **Q6** after Q5; the toggle stays hidden until then. Done 2026-12-13 (section 13, "Q6").
- **USB off** stops the gadget (`b6-usb`: MTP, both serial ports, the USB network). That also removes SSH over
  USB and the serial fallback shell; WiFi SSH remains. Proposal: USB off lasts until the next unplug/replug or
  reboot, not permanently, so a lost WiFi never locks the device out.
- **Full refresh** as a toggle-styled button: one GC16 of the whole screen after the menu closes (the menu
  itself would otherwise be in the refreshed picture).
- Power-off at 2 %: the gauge's 2 % must lie above the voltage where the PMIC cuts off under load; the discharge
  run to cutoff (still open, `docs/battery-gauge.md`) checks that; until then also a voltage floor (3.45 V,
  proposal: just above the stock SHUTDOWN_GAUGE0_VOLTAGE 3.40 V, `docs/battery-gauge.md`).

## 13. Progress

**Q0 done 2026-12-12.** `qt/sdk.sh arm64|amd64`: Debian trixie roots with Qt 6.8.2 (+ private headers, Linguist)
in `work/qt/sdk-*` (amd64 1.3 GB, ~1.5 min; arm64 ~3 min under qemu), built by mmdebstrap in the tool root;
`tools/debian_toolroot.py run` now also binds the repo read-only at `/repo`. `qt/build.sh ARCH`: CMake/Ninja in the
SDK, output `work/qt/build-ARCH`, staged install `work/qt/stage-ARCH`. `qt/hello`: QML smoke test (software scene
graph, `--grab` renders one frame). Test `tools/tests/test_qt_build.py` (static; with the amd64 SDK: build and
offscreen render checked pixel by pixel).

**Q1 done 2026-12-12.** Plugin `qt/qpa/qeinkd.cpp` (`libqeinkd.so`, `QT_QPA_PLATFORM=einkd`): one einkd
connection per top-level window (HELLO from the window's `b6*` properties, waits ≤ 3 s for CONFIGURE, maps the
surface), RGB32 backing store converted to Y8 on flush (up to 4 DAMAGE rects, else their bounding rect), touch
(MT type B → QTouchEvent, mouse synthesised by Qt), soft keys (evdev code → Qt key, code as native scan code),
VISIBLE/HIDDEN, PREPARE_SLEEP (`b6Sleeping`; SLEEP_READY after the next flush or after deadline / 2, ≤ 1.5 s),
FOCUS/PROFILE/PAGE/LAUNCH as properties; logical DPI 300 with base DPI 300 (device pixel ratio 1: the tokens are
pixels; fonts in points come out at true size). Finding: Qt's fontconfig engine setup dereferences
`QPlatformIntegration::services()`; the plugin must provide it (QGenericUnixServices), else every text crashes.
`einkd_proto.h` maps `_Static_assert` for C++. Test app `qt/einktest`. Host test `tools/tests/test_qt_qpa.py`
(fake-panel einkd from `test_einkd.py`, surfaces in /dev/shm shared with the SDK chroot): first frame → focus
GC16 with the QML content (8 distinct gray steps), tap → non-GC16 update, `b6RefreshNext = "full"` → GC16, Menu
key, sleep screen before `einkctl sleep` returns, Back quits.
On the panel (owner, Debian #140, app as user b6): taps switch black/white fast, followed by einkd's GL16 self
clean; "Full" switches with the GC16 (the box changes completely, so the flash is barely visible; GC16 drives
unchanged pixels too, `awf_dump.py`); Menu key, sleep screen, wake, gray steps even. The Home soft key put the
launcher in front (einkd as designed); Back inside the app not yet tried on the panel.
Device: Qt runtime from Debian's packages (`qt/sdk.sh --print-runtime`, now in `debian/build.sh`; plugin in
`/usr/lib/aarch64-linux-gnu/qt6/plugins/platforms`). The root grows ~600 MB, ~180 MB of it Mesa + LLVM pulled by
libqt6gui6's hard GL dependencies although nothing renders with GL: to trim later with a dummy GL vendor
package (open).

**Q2 done 2026-12-12.** `qt/system` = `b6-system` (unit `b6-system`, user b6, replaces the LVGL `b6-statusbar`
on Debian): status bar in QML (`StatusBar.qml`, tokens `Style.qml`, icons `Icons.qml`), state in C++
(`systemstate.cpp`): battery and charging from the gauge's uevents, WiFi from rtnetlink, USB from any
`/sys/class/udc/*/state` = configured (sysfs_notify, POLLPRI; mainline names it `musb-hdrc.3.auto`, so the LVGL
bar never showed USB on Debian), clock from a CLOCK_REALTIME timerfd at the next minute (absolute: correct at
once after a sleep; re-armed when the time is set), 5 min fallback. Icons: **Material Symbols Rounded** (the owner
2026-12-12: Material icons for a fresher look in the Qt apps; Google, Apache-2.0, variable font, axes FILL/wght;
`qt/fetch-icons.sh` pins commit and SHA-256; 15 MB, subsetting possible later): `wifi`, `usb`,
`battery_android_frame_1..6/full/bolt/alert`. Host test `tools/tests/test_qt_system.py` (fake /sys, focus title,
12/24 h, glyphs differ). On the device: 49 MB RSS, idle 2 wake-ups per 45 s, no CPU time.
Verified by the owner: look and icons, KOReader covering the bar and the bar coming back current, USB unplug/plug
(icon, charging bolt), clock correct right after a sleep.

**Q3 done 2026-12-12** (with the power menu from Q4). `qt/system/Overlay.qml` (einkd role overlay, replaces the LVGL
`b6-overlay` on Debian): quick menu as decided (toggles WiFi / USB / Full refresh, Rotate hidden until Q6;
brightness and warmth sliders with Day/Evening/Night/Custom; refresh modes of the focused app; Advanced refresh |
Settings), the Advanced refresh page (the app's einkd policy, as the LVGL page) and the power menu (Power off,
Restart, Fastboot with a second tap, Cancel; Slot A dropped: Debian itself runs on slot A). Black and white only
(rings for off, black discs with filled icons for on): crisp with DU. No Light toggle (not in the layout): the sun
icon switches the light, the warmth icon jumps cold/warm. Actions (`actions.cpp`): einkd control requests on own
connections; `b6light`; `systemctl` as user b6, allowed by polkit only for start/stop `b6-wifi`, restart
`b6-usb`, start `b6-power@{shutdown,reboot,fastboot}` (`etc/polkit-1/rules.d/50-b6.rules`; checked: other units and
`b6-power@slot-a` refused). USB off: flag `/var/lib/b6/usb-off`, `b6-usb` keeps the whole gadget unbound while it
exists (owner: kept until switched on). Plugin fix: screen format ARGB32 (Grayscale8 made the transparent corners
of Qt's cached rounded shapes black). Host test drives every page (`test_qt_system.py`).
Verified by the owner: layout, light sliders/icon/presets, refresh mode, Advanced refresh, Settings link, Full refresh,
WiFi off/on, USB off/on, power menu at 1.5 s, Fastboot confirmation, Cancel. Restart run as user b6 through the same
path (polkit, `b6-power@reboot`): message, reboot (LK reports mainline restarts as "Watchdog": the restart goes
through the watchdog reset, strong evidence). Power off not tried yet (shutdown on mainline untested).
Open for Q4: einkd's own minimal power menu when no overlay client answers.

**Q4 done 2026-12-12.** einkd's own power menu: `einkctl overlay power` (b6keys, 1.5 s hold) without an overlay
client, or with one that does not redraw within 1 s, makes einkd draw a box (y 360..1100) with Power off / Restart /
Cancel in the console PSF font (`EINKD_FONT`, default `/usr/share/einkd/font.psf`) and run
`EINKD_POWER_CMD` (`/usr/local/sbin/b6-power`) shutdown|reboot as root itself; modal (app updates only reach the
surfaces), Back / Cancel / a tap outside close it. English only (fallback). Host test `test_einkd.py`
`test_power_fallback`. Verified by the owner with `b6-system` frozen (SIGSTOP): menu after the hold, Cancel, tap
outside and Back close it, Back does not reach the app. After the thaw the hold shows the Qt power menu again (owner).

**Q5 done on the host 2026-12-12.** Battery watch in `SystemState` (only while the status is "Discharging"):
notice at 15 % and 5 % (overlay page 3 "Battery low", OK; once per level, a rise of 3 points or the charger
re-arms), power off at <= 2 % or after two reads in a row below 3.45 V (`voltage_now`; floor until the discharge run
to cutoff checks the gauge's 2 %), through `b6-power empty` ("Battery empty" screen, then poweroff; polkit allows
`b6-power@empty`); below 5 % re-read every 30 s. A notice while einkd sleeps is retried at the next minute.
German translation (Qt Linguist, `qt/system/i18n/b6-system_de.ts`, embedded; language from `LANG`); the host test
runs in German. LVGL status bar and overlay were already retired (Q2/Q3); launcher, Settings and `b6-screen` stay
LVGL until their Qt versions. Not on the panel yet: the notice and the power-off (battery full); open: the
"charging complete" notice from the table in section 2, and a wake from system sleep at low battery (the app
cannot act while the system sleeps).

**WiFi fault (2026-12-25, kernel #227).** `b6-consys` reports a WiFi chip that does not power on (sysfs
`/sys/bus/platform/devices/18002000.wifi-consys/fault` 1, change uevent; `docs/power-mainline.md` "CONNSYS
stuck"): warning icon (`Icons.wifiFault`) in the status bar while it stands; one notice when it begins (overlay
page 4 "WiFi does not start": Restart = `b6-power@reboot`, Later closes; shown after the battery notice or a
sleep if it could not open at once); Settings → WiFi shows the same warning as text. No automatic reboot.
Notices (battery, WiFi fault) open the overlay only after their page has been drawn (`onFrameSwapped`, 300 ms
at the latest): a closed overlay holds the quick menu's picture and einkd showed that first. Checked on the
reader 2026-12-25 with an injected fault (owner): notice opens directly, status bar icon and Settings warning
correct, all gone when the fault ends.

**Q6 rotation 2026-12-13 (panel check by the owner: works; a turn between the two landscapes kept blank surfaces at
first: einkd now keeps surfaces when the size stays, only ORIENT).** Decisions (the owner 2026-12-13): portrait and both
landscapes (no upside-down in the UI; einkd supports it), one system-wide setting, KOReader follows it.
- einkd (`CTL_ROTATE`, `einkctl rotate [0-3|portrait|left|upside-down|right]`, stored as `!rotation` in the policy
  file): rotation = how the device is turned, KOReader's DEVICE_ROTATED_* values (1 = clockwise, soft keys left;
  3 = counter-clockwise, keys right). Surfaces are composed in screen coordinates (1448 × 1072 in landscape) into a
  second canvas; every request copies its rect rotated into the portrait screen of the pipeline, so dither, auto
  clean, KMS and stock backends are unchanged. Touch: driver (portrait) → screen; the soft-key zone stays physical.
  On a change every surface client gets a new surface (new file name) by CONFIGURE plus `ORIENT`; the focus GC16
  waits for the app's redraw (as at app start). The overlay is at most screen height − bar (1008 in landscape);
  einkd's fallback power menu is centred.
- `EINKD_FL_ROTATES` (with FULLSCREEN): the client keeps its portrait surface and portrait touch and draws rotated
  itself; einkd maps its pixels into the canvas. KOReader uses it: `ORIENT` → `SetRotationMode` (as its G-sensor
  path), re-applied when a book opens (a book restores its own rotation); its rotation map for keys is disabled
  (soft keys keep their meaning).
- Qt plugin: screen geometry and orientation follow `ORIENT`, windows the new CONFIGURE; property `b6Rotation`.
- Quick menu: Rotate toggle (third of five since the Bluetooth toggle, 2026-12-26; on in landscape; taps cycle portrait → keys left → keys right →
  portrait). Advanced refresh rows 70 px apart in landscape (page 970 px).
- Tests: `test_einkd.py` (`test_rotation`: CONFIGURE/ORIENT, pixel mapping and update areas for 1/2/3, touch,
  storage, FL_ROTATES), `test_koreader_b6.py` (ORIENT reaches KOReader, surface stays portrait),
  `test_qt_system.py` (Rotate toggle, Qt surfaces resized, landscape touch on the overlay).

**Q7 auto-rotate 2026-12-13 (panel check by the owner on #150: follows portrait and both landscapes, off keeps the orientation).** Decisions (the owner 2026-12-13): phone model (toggle "Auto-rotate": on = follows
the device, off = keeps the current orientation), ~1.5 s steady before a turn.
- Sensor: Silan SC7A20 at 0x18 on i2c2 (stock `CONFIG_MTK_SC7A20`, overlay fragments 7/27; WHO_AM_I 0x11 read on
  the device; certain). Mainline `st_accel` (`silan,sc7a20`, LIS3DH register map), IIO sysfs. Mount matrix measured
  2026-12-13 (`work/device/2026-12-13_accel_axes.log`: upright sensor +y, soft keys left sensor +x, flat sensor −z):
  device x and z flipped, = stock `direction = 4`. The driver's first rate is 1 Hz: every sysfs read powers the
  sensor up and waits 2 samples (2 s per axis); the udev rule `60-b6-accel.rules` sets 100 Hz (3 axes in 86 ms).
  The sensor is powered down between reads. Its interrupt (EINT 76) is not used.
- `b6-system` (`qt/system/autorotate.*`): a worker thread reads the three axes every 0.5 s, only while auto-rotate is
  on; gravity through the IIO `mount_matrix`; decision: more than ~27° from flat and within ~34° of an axis; up =
  portrait, right edge down = rotation 1 (keys left), left edge down = 3; upside down and in-between keep the
  current one. 3 matching reads → `CTL_ROTATE`. State file `/var/lib/b6/auto-rotate` (exists = on). Without a sensor
  (V1, host) the quick menu keeps the manual Rotate toggle.
- Cost: with auto-rotate on, two short wake-ups per second while the system is awake (none in system sleep, none
  with it off); not measured yet.
- Tests: `test_b6_accel.py` (DT, config, udev rule, rule against the measured values), `test_qt_system.py` (fake IIO
  device: toggle, 3 reads, both landscapes, upside down kept, off keeps the orientation).

**Launcher (L1) 2026-12-12.** `qt/launcher` = `b6-launcher`, a copy of the owner's inkpad-office launcher
(`device/launcher`, commit 98c2509; the owner: copy, then adapt), replaces the LVGL launcher on Debian. Kept: home
grid with widgets (Continue reading, Clock analog/digital, Weather with details and sub-views, Open-Meteo), dock,
All apps with categories, hide/show, own PNG icons, boot app, on-device editing of grid and dock (owner: keep
all). Changed for the B6: apps from `/usr/share/b6/apps/*.app` (new key `symbol=` = Material Symbols code point,
shown on tiles; id = file name without the `NN-` prefix); start = `/bin/sh -c exec` detached, a running app
(einkd LIST, its `client`) is brought to the front (einkd FOCUS); einkd LAUNCH (soft key `app:NAME`) through the
plugin's `b6Launch`; "Continue reading" from b6home's `/var/lib/b6/lastbook` + cover (new: cover and progress bar)
and the open request `/run/b6/koreader-open`; config, icons and weather cache in `~/.config/b6-launcher`; boot app
once per boot (marker in `/run/b6-launcher`, `RuntimeDirectoryPreserve`). Removed: Planner and Notes widgets
(apps not on the B6), InkView task API, PocketBook theme icons, crash-loop hand-over (systemd restarts it). Text
fields use an own QML keyboard (`Keyboard.qml`, QWERTZ + umlauts under de_DE): Qt Virtual Keyboard needs Qt
Multimedia, ~130 MB of codecs. Runs as user b6; app starts that need root go through units allowed by polkit
(`koreader`, `einkterm` start/restart, `b6-settings` start; Settings is still the LVGL app, now
`b6-settings.service`). 83 MB RSS on the device. Test `tools/tests/test_qt_launcher.py` (offscreen pages and taps,
host einkd: role, LAUNCH, focus of a running app). Strings are English (inkpad's); German later.
Verified by the owner on the panel: layout, Continue reading opens the book, a running app is brought to the front,
Settings, weather place search with the own keyboard, All apps and grid editing. Fixed after the test: digital clock
smaller (it filled the widget), weather condition and wind on separate lines. Start after a reboot not tried yet.

**Settings (S1) 2026-12-12.** `qt/settings` = `b6-settings`, replaces the LVGL Settings on Debian (owner: all LVGL pages
plus Language, WiFi country and apt updates; user b6 with a root helper; the b6-system style, shared). Shared QML
module `qt/common` (`B6Ui`, static): Style, Icons, Icon, RoundToggle, Pills, LevelSlider, Keyboard (second sign page
for passphrases) and the `Frontlight` singleton (moved out of b6-system's Actions); used by b6-system, the launcher
and Settings.
- Pages (page stack, Back arrow and Back key; lists in pages of whole rows, no scrolling): WiFi (on/off, state,
  Scan, networks: current first, then by signal, hidden left out; network page: password with the keyboard, Show,
  Connect, Forget; WiFi country: automatic or a country from `iso3166.tab`), Display and light (frontlight sliders
  and presets as the quick menu, display mode for apps without their own, since 2026-12-19 the sleep-screen
  mode: 16 greys / Magazine / Comic / As the app = einkd `CTL_SLEEP_MODE` gc16 / hd / regal / app), Sleep and power (battery, use per hour
  awake/asleep, last charge, 24 h graph from `b6-battlog`, sleep after Off/2…60 min, USB stay awake, USB wake,
  cover wake), Soft keys (5 keys; actions System / Apps / KOReader), Date and time (zone by region and city, network
  time on/off, Sync now, set by hand with −/+, 12/24 h), Language (English/Deutsch: localed, then b6-system,
  launcher and Settings restart), System updates (own page since 2026-12-18, below), Info (battery, storage,
  interfaces, kernel, Debian, build, uptime).
- Network details (2026-12-18, the owner: more network info): the page of a network lists, for the connected one,
  signal (dBm and %), link speed, band / channel / frequency / width, Wi-Fi generation, key management and
  cipher, IPv4 address with prefix, gateway, DNS servers, IPv6 address, the access point's and the device's MAC,
  country; for a network in range signal, channel, security and the number of access points. Sources: wpa
  `STATUS` and `SIGNAL_POLL` (new on the helper's allowlist), the interface's addresses, `/proc/net/route`,
  systemd-resolved's `/run/systemd/resolve/resolv.conf`. Rows are only touched when their text changes (the page
  polls every 2 s).
- System updates (2026-12-18, the owner: own page, overview, progress bar, no terminal output by default): state
  line with icon ("3 updates available", download size, time of the last check), Check for updates, Install, a
  paged list of the packages (name, old → new version, size), a progress bar with the current step while a check
  or an install runs, and "Details" for apt's output (shown by itself after a failure, with apt's error line as
  the subtitle). The helper runs `apt-get update` (any failed download counts: no network is "The check failed",
  not a stale "up to date") and `apt-get --print-uris upgrade` with an empty archive directory (one line per
  package: file name with the new version, size); the app reads the installed versions from
  `/var/lib/dpkg/status`. A simulated upgrade for the same list takes 8.6 s on the B6, the URI list 5.8 s; a check
  is about 10 s. Install = `apt-get upgrade -y --with-new-pkgs` (new dependencies come, nothing is removed),
  never interactive: noninteractive frontend, `--force-confdef --force-confold`, stdin `/dev/null`, 60 s lock
  wait. Progress: apt's `APT::Status-Fd` lines (`dlstatus`, `pmstatus` with a percentage) reach the app as `STA`
  frames; downloads fill the first 30 % of the bar, dpkg the rest; the page is updated at most every 0.4 s and
  only for steps of 2 % or a new step text (e-ink). The helper finishes an upgrade when the app goes away (it
  ignores SIGPIPE and drains apt; systemd would otherwise kill the dpkg run with the helper) and keeps the last
  status line in `/run/b6-update.status`; a reopened page shows that upgrade and checks again when it is done.
  `/run/reboot-required` adds "Restart the reader to finish". Not covered: a package that needs an answer no
  default exists for (apt then fails; the output is under Details), our own programs (not packaged).
  Verified on the device 2026-12-19 (owner): three security updates (dropbear, dropbear-bin, libtomcrypt1)
  installed through the page; versions checked with dpkg, no failed unit, status file gone afterwards.
- Root side, by purpose: `b6-settings-helper` (C, `qt/settings/helper`, socket `/run/b6-settings.sock` root:b6 0660,
  systemd `Accept=yes`: one process per connection, peer checked again with SO_PEERCRED) does only `conf` (AUTO_SLEEP,
  USB_STAY_AWAKE, USB_WAKE, COVER_WAKE in `/etc/b6-power.conf`, CLOCK_FORMAT in `/etc/b6-time.conf`, fixed values),
  `wpa` (allowlisted wpa_supplicant requests; `GET_NETWORK … psk` refused; passphrase 8–63 printable ASCII, SSID as
  hex), `country` (`b6-wifi country`), `powersave` (`b6-wifi powersave [on|off]`), `apt check|upgrade` (frames OUT = output, STA = status line). Time zone, clock, network time and language go to
  systemd's timedated/localed, allowed for group b6 by polkit (`50-b6.rules`), as are restarts of b6-system,
  b6-launcher, b6-settings and systemd-timesyncd. einkd requests (keys, default mode, auto sleep) need no rights.
- Found on the device: localed writes `/etc/default/locale` and `/etc/locale.conf`; timedated sets only the
  `/etc/localtime` link, not `/etc/timezone` → `b6-wifi country auto` now reads the zone from the link first.
- WPA3 auto-upgrade of networks saved as WPA2 (requirement in `docs/settings-app.md`): not done. wpa_supplicant
  never shows whether a saved psk is the passphrase (SAE needs it) or the derived 64-hex key, so an automatic
  upgrade could break a working network; re-entering the network (Forget, Connect) stores it with SAE.
- "Network over USB" (2026-12-30) on the WiFi page's Advanced settings: helper verb `usbnet [on|off]` → `b6-usb network`.
- WiFi page layout (2026-12-20): the header carries icon buttons for the page: refresh = scan, three dots =
  "Advanced settings" (opens the page directly: a one-entry menu would cost a tap and a panel update). That page
  holds the country and the power-save switch ("Experimental", off by default; `b6-wifi powersave`; switching it
  on restarts WiFi when the running session was started without it, `systemctl restart b6-wifi.service`, allowed
  by polkit). The button list of a page is constant and the buttons have fixed positions: with a list that was
  rebuilt on every state change, both buttons sat on one spot until the next layout pass and a tap on the scan
  icon opened the advanced settings (seen on the reader, not on the host).
- 69 MB RSS on the device. Test `tools/tests/test_qt_settings.py`: helper allowlists (conf, wpa, country, apt) and,
  offscreen with the real helper behind a socket, fake wpa_supplicant/systemctl/timedatectl/localectl and a host
  einkd: every page, a WPA2/WPA3 connect with the exact wpa requests, power settings, soft keys, display mode, time
  zone, network time, language, network details, System updates (check, install with progress, Details, failed
  check, an upgrade running for a closed app, helper finishing an upgrade without its client), German. Harness: `SETTINGS_PAGE`, `SETTINGS_SCRIPT` (taps by
  objectName, text dumps, screenshots).
