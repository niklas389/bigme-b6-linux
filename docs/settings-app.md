# Settings app and quick panel (plan, 2026-12-07)

Goal: one place for system settings that today need SSH or a config file, and a short quick panel in the
overlay for the things changed often. Status: plan, decided 2026-12-07 (Decisions, Implementation order).

## What exists and where it is set today

| Setting | Today | Mechanism |
|---|---|---|
| Soft keys | Settings app, Soft keys (was the overlay's Keys page) | einkd `CTL_KEYS`, `/etc/b6-keys.conf` |
| Display presets / Custom values | overlay, KOReader menu | einkd `CTL_APP_POLICY`, `/var/lib/einkd/policies` |
| Frontlight | Settings app, overlay quick panel, KOReader, soft key | `b6light` (state `/run/b6light`, "on" level `/var/lib/b6light/on`; driver cannot be read back) |
| WiFi on/off, network | SSH: `rc-service b6-wifi`, `wpa_passphrase` | service `b6-wifi`, `/etc/wpa_supplicant/wpa_supplicant.conf` (passphrase, 0600) |
| Sleep on USB, WiFi in sleep | SSH: edit `/etc/b6-power.conf` | read by `b6-power-key`, `b6-suspend` |
| Clock | automatic from the host over USB only (`b6-timesync`, RFC 868) | no NTP over WiFi yet |
| Time zone | image build (`TIMEZONE`, Europe/Berlin) | `/etc/localtime` |
| Battery, storage, versions, IP | status bar shows battery %, WiFi, USB | sysfs, `df`, `ip` |

Gaps found while collecting this (not decided, listed for the questions below):
- **No automatic sleep.** The device sleeps only on a power-key press. Bigme sleeps after an idle time.
  einkd sees all input, so it could run the idle timer and start the same `b6-power-key` path.
- **No clock over WiFi.** Away from the laptop the clock is only right until the next cold boot (the RTC
  keeps it across sleep; guess for cold boot). busybox `ntpd` over WiFi would fix it.
- **Frontlight has two owners.** KOReader keeps its own level; the soft-key action and a quick panel
  slider would write `b6light` behind its back (known gap of the soft keys). Solved in step 3.

## Architecture (proposal)

- **`b6-settings`**: an LVGL app like the launcher (role app, launcher tile "Settings", per-app display
  policy like any app). Pages as a list on the left edge or a page stack with Back: Display, Keys, WiFi,
  Frontlight, Sleep and power, Date and time, About.
- **Applying settings**: the app runs as root like the other UI programs (as today; no privilege split).
  It uses the existing interfaces only: einkd control requests, `b6light`, `rc-service`, `wpa_cli`, and
  rewrites small config files atomically (write + rename). No direct hardware access.
- **Quick panel**: the overlay's main page grows by one row: frontlight (− / level / +, on/off), WiFi
  on/off, and a "Settings..." button that opens the app. The overlay's Keys page moves to the app.
- **Text input** (WiFi passphrase): LVGL's keyboard widget in the app, drawn with the fast waveform. The
  passphrase goes only to `wpa_supplicant` (via `wpa_cli`, stored by wpa_supplicant in its 0600 config);
  never logged, never shown after entry.
- **WiFi**: `ctrl_interface=/run/wpa_supplicant` in the config; `wpa_cli scan / scan_results /
  add_network / save_config`; known networks listed with signal strength; forget a network.
- **Frontlight owner**: `b6light` state is the single truth; KOReader's powerd reads it back when its
  frontlight dialog opens (to check in its code), quick panel and soft key use the same tool.
- **Tests**: as the other UI apps (`tools/tests/test_ui.py` against a host einkd, fake sysfs, fake
  `wpa_cli`/`b6light` via env overrides); no device-changing command in tests.


## Decisions (owner, 2026-12-07)

- Pages: About/Info (with **system updates**), Keys, Display, Frontlight, WiFi (scan, connect), **Sleep and
  power** (with battery, charging and **usage**), Date and time.
- Add **auto sleep after idle** (einkd idle timer → the power-key sleep path) and **clock over WiFi** (NTP).
- Quick panel: frontlight (−/+, on/off), WiFi on/off, "Settings...".
- Frontlight: **the system owns it**; KOReader's dialog reads the system level and writes through `b6light`.
- **Power-key long press → menu**: Shutdown, Reboot, Recovery (today's 3 s action: LK fastboot), Reboot to
  Android **once** (the next start is Linux again).

## Issues found with these decisions

1. **"Reboot to Android once" cannot be done from Linux alone** (strong evidence). Linux boots from slot B,
   Android from slot A; LK picks the slot from the A/B data in `para` (`b6slot`). Setting A active works,
   but Android marks its slot successful on every boot (boot-control HAL), so LK keeps booting A
   afterwards. Making it one-shot needs something on the Android side that sets B active again:
   (a) root Android (Magisk) and a boot script that sets slot B active — rooting means a patched boot
   image, and slot A must not be flashed (CLAUDE.md), so this needs its own plan; (b) leave Android
   stock: "Reboot to Android" stays until the way back is taken by hand (fastboot `set_active b` from the
   laptop, or a key at power-on if LK has one for slot choice: unknown); (c) a "Back to Linux" app on
   Android: cannot write `para` without root (certain).
2. **System updates cover only Alpine packages today.** `apk upgrade` updates Alpine and our two `@b6`
   packages (from a local repository in the image, so never newer). Our own programs (einkd, UI apps,
   scripts, KOReader port) are copied files, not packages: updating them needs them packaged and a
   repository to fetch from (a server, or the laptop over the USB tunnel).
3. **Shutdown is untested** on this kernel: whether `poweroff` switches the PMIC off cleanly, and what LK
   does when USB power is connected (charger mode?). To be checked once, with the owner at the device.
4. **Long press and the rescue path.** b6keys' 3 s action (fastboot) works without einkd and the UI. If a
   long press opens a menu instead, the rescue path should stay: e.g. menu at ~1.5 s, fastboot directly at
   ~8 s (below the PMIC's ~10 s hard reset). Values to decide.
5. **Battery usage** needs history: a small logger (battery %, charging, awake/asleep, at each sleep/wake and
   every few minutes) under `/var/lib`, read by the Sleep and power page (drain per hour awake and asleep).

## Follow-up decisions (owner, 2026-12-07)

- Reboot to Android: a plain switch to slot A; the way back stays manual (fastboot `set_active b`) until
  rooting gets its own plan. Check whether LK offers a slot choice at power-on.
- Updates: the Info page runs `apk upgrade` (Alpine and the `@b6` packages); packaging our own programs and
  an update source are planned separately.
- Power key: menu after 1.5 s; holding on to 8 s reboots straight to fastboot (no UI needed).

## Step 5 decisions (owner, 2026-12-07)

- Auto sleep after idle (no touch, no key): default 10 min; choices Off, 2, 5, 10, 15, 30, 60 min.
- Not while USB is connected to a host (as `USB_STAY_AWAKE=yes`); on a plain charger it still sleeps.
- Usage view: numbers (battery, charging, drain per hour awake and asleep, time since the last charge) and
  a 24 h graph of battery %.

## Implementation order

Each step: host tests, deploy, check on the panel, docs.

1. **Skeleton + Info**: `b6-settings` (launcher tile), page stack with Back; Info page: battery, storage,
   IP/MAC, versions (kernel, Alpine, our build); "Update system" runs `apk upgrade` with its output shown.
   **Built 2026-12-07** (`ui/settings.c`, launcher tile `30-settings.app`; host test; deployed, panel check
   open): top page with "Info"; Info rows Battery, Storage, Network (per interface: state, IPv4, MAC),
   Kernel, Alpine, System build (`/etc/b6-release`, written by `rootfs/build.sh`: date + git commit; "unknown"
   on the device until the next image), Uptime; refreshed every 5 s while shown. "Check for updates" =
   `apk update` + `apk upgrade --simulate` (count of `(n/m) …` lines), then "Install N updates" =
   `apk upgrade`; output in a box below. Page changes as full refresh; Back key and button go up one page;
   no wake-ups while idle. On the device `apk upgrade --simulate` with the cached index: nothing to do.
   Verified on the panel 2026-12-07 (owner: "Works").
2. **Keys + Display**: the keys page moves from the overlay; default preset for new apps (`CTL_PROFILE`).
   **Built 2026-12-07** (host tests; deployed, panel check open): top page Display / Soft keys / Info.
   Display: Default/Magazine/Comic/Video for apps without their own; einkd now stores this default in its
   policy file (line `*<TAB>preset`, read at start, overrides `-p`); `CTL_PROFILE` with arg
   `EINKD_PROFILE_BACK` queries it (`einkctl profile`). Soft keys: the overlay's pages moved here unchanged
   (rows per key → choice page in groups); the overlay's main page is back to Advanced / Full refresh /
   Close (step 3 adds "Settings..."). Verified on the panel 2026-12-07 (owner: "Works").
3. **Frontlight**: system-owned level (`b6light` state), KOReader's powerd reads it back; Frontlight page
   (level, warmth, on/off); quick panel row in the overlay (light −/+ and on/off, WiFi on/off, Settings...).
   **Verified on the panel 2026-12-07** (owner: "Works"; page changes without the full refresh are fine;
   the merged page and the brighter mapping deployed afterwards, check open):
   - `b6light set C W` (both channels in one call); every level above 0 is also kept as the "on" level in
     `/var/lib/b6light/on` (survives reboots; `status` prints it as `on C W`); `toggle` restores it.
   - `ui/light.h`: one mapping for all, the same as KOReader's powerd. First version: intensity = sum of
     both channels up to 190 → far dimmer than Android (owner). Now (strong evidence: Bigme's app uses
     0..~190 **per channel**, docs/hardware.md): intensity 0..100 = level of the stronger channel up to
     190; warmth 0 = cold only, 50 = both at that level, 100 = warm only. Bigme's brightness curve,
     **measured on Android 2026-12-07** (certain: `settings get system ColdValue/WarmValue` and
     `screen_brightness_cold/_warm` polled while the owner moved the sliders,
     `work/device/2026-12-07_android_light_curve.txt`): two independent sliders, brightness (cold) and
     warmth (warm), each 0..36 and each driving only its own channel with the same table: 0 -> 0,
     1..9 -> 10 x v, 10..23 -> 102 + 6 (v - 10), 24 -> 184, 25 -> 188, 26..36 -> 190 + 2 (v - 26); maximum
     **210** (our cap of 190 is ~10 % dimmer at the top). Settings also hold `LightDay_Brightness`,
     `LightDay_ColorTemp`, `LastColdLight` (slider values).
     **Bigme's light presets** (certain: `xMenu.apk` `com.xrz.util.LightUtils`, jadx, 2026-12-08): table
     `warmLightBW2` (37 entries, index = slider step 0..36, the curve above, used for both channels);
     presets `LightMode` 0 Off (0/0), 1 Day (30/0), 2 Night (20/10), 3 Bed (15/10), 4 User (30/0) as
     (brightness step / warmth step), stored as `Light{Off,Day,Night,Bed,User}_{Brightness,ColorTemp}`;
     choosing a preset applies its values, a change of the light is stored into the active preset,
     `resetDefaultLight` writes the defaults back to all five. The owner wants this on our side (2026-12-08).
     **Built 2026-12-08** (owner: names by sense, no Off preset since the toggle exists, keep 0..100 %):
     `b6light preset day|evening|night|custom|reset`, `b6light presets`; file `/var/lib/b6light/presets`
     (channel pairs + `active NAME`); defaults Day 198/0, Evening 162/102 (Bigme "Night"), Night 132/102
     (Bigme "Bedding"), Custom 198/0. A change of the light (set/cold/warm/toggle, not `-t`, not `off`) is
     stored into the active preset. Quick panel: a warmth row under the brightness row (snowflake/flame = -/+10 %, slider;
     a change turns the light on at its kept level), preset pills below; Settings -> Display
     and light: pills under the Frontlight switch, "Reset light presets". Switching the light on restores
     the exact kept level (b6light toggle), so presets do not drift through the percent round trip.
     Percent <-> level on Bigme's curve, interpolated (`ui/light.h`, `powerd.lua`): 93 of 101 percentages
     give distinct levels; above 70 % a slider value can read back 1 % higher.
   - KOReader's powerd re-reads `/run/b6light` before it reports or switches the light (`sync`), so its
     dialog shows a level set elsewhere; it sets both channels with `b6light set`.
   - Overlay main page: `[-] [Light N %] [+] [WiFi on/off] [Settings...]` above Advanced / Full refresh /
     Close. −/+ step 10 %; "−" while off does nothing, "+" while off turns on at 10 %; the Light button
     toggles. WiFi starts/stops `b6-wifi` (label follows `/run/openrc/started/b6-wifi`). "Settings..." =
     new einkd request `CTL_LAUNCH` (closes the overlay, launcher starts or focuses the app; `einkctl launch NAME`).
   - Settings: "Display and light" (merged on the owner' request): frontlight On/Off, Brightness 1..100 % and
     Warmth 0..100 % sliders (applied on release), then the default display mode.
   - Experiment (the owner asked whether the black flashes are needed): Settings page changes no longer force
     a full refresh; they go out in the app's mode (Default: driver auto clean). The overlay keeps its full
     refresh, since it opens over apps in Comic/Magazine where the driver's cleaning is off.
4. **WiFi**: `ctrl_interface` in the config, `wpa_cli` scan/connect/forget, passphrase via LVGL keyboard.
   **Built 2026-12-07** (host test with a fake control socket; deployed, panel check open):
   - Top entry "WiFi" (first). Page: Off/On (service `b6-wifi`), connection line (network, IPv4, last
     message), Scan (also automatic when the page opens or WiFi comes up), up to 8 networks: saved and in
     range merged by SSID, current first, then by signal (`connected/saved · secured/open · N %`); hidden
     networks left out.
   - Network page: saved → Connect / Forget; new and secured → password field (masked, "Show" toggles)
     and an own on-screen keyboard (text-only key maps: LVGL's use symbol glyphs our fonts lack; digits
     row, abc/ABC/#+=, Del, space); open → Connect. Enterprise/WEP: not supported (shown).
   - Talks to wpa_supplicant's control socket directly (`ui/wpa.h`), not via `wpa_cli`: the passphrase is
     never in a process argument or log. New network: ADD_NETWORK, ssid as hex, psk (or key_mgmt NONE;
     SAE-only: key_mgmt SAE + ieee80211w 2), SELECT_NETWORK; once connected ENABLE_NETWORK all +
     SAVE_CONFIG and a DHCP renew (SIGUSR1 to udhcpc); after 25 s without a connection a new network is
     removed again and the others re-enabled. Forget: REMOVE_NETWORK + SAVE_CONFIG.
   - The device's config already carries `ctrl_interface` and `update_config=1` (wpa_supplicant 2.12.1
     has rewritten it before: its own `dik` keys). `b6-wifi` now creates an empty config if none exists.
   - Not tested on the device yet: WPA3-only networks, a network switch with the DHCP renew.
   - Verified on the panel 2026-12-07 (owner: "Wifi settings work"). The keyboard felt delayed in the
     profile's fast mode (two updates per key: press, release); while the keyboard is shown all updates now
     go out in A2, and leaving it does one full refresh. Still ~1 s per key (owner). Measured with
     `einkd -v` (`work/device/2026-12-07-einkd-kb-1.log`): per key two A2 updates of ~1048x1100 px — LVGL
     redrew the whole keyboard on press and release (it redraws a widget on a state change whenever a
     style exists for that state, even an empty one), and einkd merged that with the text field. Fixes:
     keyboard without a pressed look; einkd cut DU/A2 updates to the changed pixels. Keyboard responsive,
     but much more ghosting everywhere (owner) → reverted. Guess (not measured): this driver re-drives
     unchanged pixels inside a DU/A2 rect, which removed ghosting; changed-only updates lose that.
     Now: einkd sends two DU/A2 areas far apart as two updates instead of their bounding box (merged rect
     > 200 000 px and > 2x the parts); the keyboard shows a black box over the pressed key only (key area
     from LVGL's button matrix). Host test: ≤ 3 small updates per key. The owner: "Keyboard works good", but
     strong ghosting when the password page opens (the page itself was drawn in A2) → opening the
     keyboard page is now a full refresh as well. Verified on the panel 2026-12-07 (owner: "works,
     ghosting is gone"). Step 4 done.

## Requirements for the Qt settings app: WiFi (2026-12-10)

Backend for the country: `b6-wifi country [XX|auto]` (`docs/wifi-mainline.md` "Country"); the page shows the
effective value and whether it is automatic, and offers a list of countries plus "automatic (time zone)".

Key management (WPA3), found 2026-12-10 on mainline (router in WPA2/WPA3 transition mode):
- New networks with a password: `key_mgmt SAE WPA-PSK WPA-PSK-SHA256`, `ieee80211w 1` (2 for SAE-only networks),
  passphrase stored quoted (SAE needs the passphrase, not the 64-hex PSK). Today's LVGL page does this
  (`ui/settings.c`, since 8fee8e5).
- **Gap:** a network saved earlier (before 8fee8e5, or by hand) keeps `key_mgmt` unset (wpa_supplicant default
  WPA-PSK WPA-EAP) and connects with WPA2 although the AP offers WPA3; entering it again in Settings reuses the
  saved entry. Requirement: when the scan shows SAE for a saved PSK network whose entry lacks SAE, upgrade the
  entry (set key_mgmt/ieee80211w as above, save), as Android's "WPA3 auto-upgrade" does; never downgrade an entry.
- **Done 2026-12-19, in `b6-wifi` instead of Settings** (works without the app, needs root for the file): at every
  WiFi start, before wpa_supplicant runs, a saved network with a passphrase and no SAE gets
  `key_mgmt=SAE WPA-PSK WPA-PSK-SHA256` and `ieee80211w=1` (an explicit 2 stays), whatever the scan shows: the
  result equals a network entered today and still connects to WPA2-only access points. Open, enterprise,
  WPA1-only and SAE entries are left alone. An entry stored as a 64-digit key cannot be upgraded (SAE needs the
  passphrase): forget it and enter the password again. `b6-wifi wpa3` prints the counts; `WPA3_UPGRADE=no` in
  `/etc/b6-wifi.conf` switches it off. Verified on the reader (#170): the saved entry was upgraded at the WiFi
  restart, then `key_mgmt=SAE`, `pmf=1`, group 19, ping 0 % loss. No way back in the UI (by hand: remove the two
  lines). Test `tools/tests/test_b6wifi.py`.
- Verified on mainline #97: SAE group 19, PMF on, 5 GHz VHT80, ping and IPv6 multicast (group key) fine,
  stable (`work/device/w4b/run61-sae.txt`); set at runtime only, the saved entry is unchanged (WPA2).
  V1 (stock gen4m): not tested.

## References for the UI design (owner, 2026-12-07)

A better visual design of the system apps is planned for later. References:
[CrossPoint reader](https://github.com/crosspoint-reader/crosspoint-reader),
[PocketBook's repositories](https://github.com/pocketbook?tab=repositories), and the owner's PocketBook PB1030 dump
(`dumps/pb1030_stock_partitions/`, gitignored; never commit from it).
5. **Sleep and power**: battery logger (service) and usage view; USB stay awake, WiFi during sleep; auto
   sleep after idle (einkd idle timer, setting in minutes).
   **Verified on the panel 2026-12-07** (page, controls, laptop/wall charger detection, margins; the
   10-min auto sleep fired on its own on the wall charger, the owner 2026-12-07):
   - `b6-battlog` (service `b6-battlog`, every 5 min; `b6-suspend` writes "asleep" before and "awake" after
     a sleep): `/var/lib/b6/battery.log`, lines `EPOCH CAPACITY STATUS STATE`, last 4000 kept.
   - Page "Sleep and power": battery and charging state, use per hour awake and asleep over the last 24 h
     (awake gaps > 20 min left out as "off"; charger intervals left out; ≥ 30 min per state needed), time
     since the last charge, 24 h graph (LVGL chart, 10 min steps), "Sleep after" Off/2/5/10/15/30/60, "Stay
     awake while USB is connected to a computer". Analysis in `ui/battlog.h` (`test_battlog.py`).
     2026-12-30: "0.0 % per hour" asleep after a day of sleep with the clock on the sleep screen. The clock's minute wakes add up to the
     logger's 5 minutes about every 5.5 h; its sample then wrote "awake" inside the sleep, and the rest of the sleep counted
     as "device off" (36 min of the last 24 h were left, without a drop). Sleeps without the clock were logged correctly.
     Real value of these sleeps (journal, charge counter): 84.8 mAh in 11.5 h and 122.4 mAh in 16.4 h = 7.4-7.5 mA, 0.36 % per hour.
     Now it writes "asleep" while `b6-suspend` sleeps (`/run/b6-suspend.sleeping` = its PID), and no drop at all in less than
     4 h is "not enough data", not 0.0 %. The logger also starts after `b6-gauge` (its first sample of a
     boot was the voltage estimate: 77 % instead of 62 %).
   - Auto sleep: einkd counts time since the last touch/soft key (`AUTO_SLEEP` from `/etc/b6-power.conf`,
     default 10; `CTL_IDLE`, `einkctl idle [MIN]`) and then runs `b6-suspend auto`, which does nothing on
     USB to a computer or with the screen already off. Settings writes the config atomically and tells
     einkd. The power key (b6keys) is not counted: it sleeps anyway.
   - USB to a computer vs a wall charger: `usb_type` of the charger power supplies, `[SDP]`/`[CDP]` =
     computer, `[DCP]` = wall charger (BC1.2), unknown = computer (as before). `USB_STAY_AWAKE` applies
     only to a computer now (power key, auto sleep, wake handling). Seen: `mtk_charger_type/usb_type`
     `[SDP]` after the laptop (strong evidence); plugged into the laptop 2026-12-07: `mt6370_pmu_charger` and
     `mtk_charger_type` both `[SDP]`, `usb-host` = computer (certain, `work/device/2026-12-07-usb-laptop.log`).
     Wall charger 2026-12-07: both `[DCP]` (type `USB_DCP`), `usb-host` = not a computer, the gadget
     state still "configured" (certain, `work/device/2026-12-07-usb-wallcharger.log`).
   - Panel check: page works; the use line wrapped over "Last charged" → one line each for awake and asleep.
   - Margins (owner): status bar content 4 px lower; our apps' bottom content 12 px further from the
     edge (Settings keyboard, launcher status line, einkterm keyboard: 59 instead of 60 text rows).
     KOReader keeps its full screen.
   - WiFi during sleep: no setting; it stays off during sleep (no wake-on-WLAN; WiFi left on aborts
     every suspend, 2026-12-07). Shown as a note on the page.
6. **Date and time**: time zone list (`/etc/localtime`), NTP over WiFi (busybox `ntpd` while WiFi is up).
   Decisions (the owner 2026-12-07): server pool.ntp.org; zone by region, then city; manual setting with
   +/-; status bar 24 h by default with a 12/24 h setting.
   **Verified on the panel 2026-12-07** (zone lists, Sync now, 12/24 h, set by hand; list paging without
   black flashes after the einkd fixes, `docs/eink-driver.md` "Ghosting and stray images"). First NTP
   sync on the device within seconds of starting `b6-ntp`,
   RTC equal to the clock (certain, `work/device/2026-12-07-step6-deploy.log`); panel check open:
   - `b6-clock` (`sync`, `loop`, `set EPOCH`, `host`, `last`) and service `b6-ntp` (`b6-clock loop`):
     `ntpd -n -q -p NTP_SERVER` once while `wlan0` is up, every `INTERVAL` (3600 s), after a failure
     every `RETRY` (60 s). After every set the RTC is written (`hwclock -w -u`): the kernel reads the RTC
     at boot (`RTC_HCTOSYS`) but has no `RTC_SYSTOHC` (certain, kernel config). Last sync in
     `/var/lib/b6/clock.last` ("EPOCH network|host|manual"); `b6-timesync` (USB) calls `b6-clock host`.
     Config `/etc/b6-time.conf`: `CLOCK_FORMAT`, `NTP_SERVER`, `INTERVAL`, `RETRY`. `test_b6clock.py`.
   - Page "Date and time": date and time; time zone button → regions (Africa … Pacific, UTC) → cities
     (pages of 10, Previous/Next, current one marked; `ui/tz.h`, `test_tz.py`); last sync + "Sync now";
     clock format 24/12 h; set by hand (day, month, year, hour, minute; "Set" → `b6-clock set`).
   - Zone change: `/etc/localtime` link replaced atomically, `/etc/timezone` written. musl reads the zone
     once per process: the status bar follows the link (TZ from its target, checked every second);
     **KOReader shows the new zone only after its next start** (gap; it could follow the same way).
   - einkd's timers use `CLOCK_MONOTONIC`: a clock step does not trigger auto sleep (certain, source).
7. **Power menu**: b6keys long press 1.5 s → menu (Shutdown, Reboot, Recovery, Reboot to Android), 8 s →
   fastboot directly. Shutdown and the Android switch (A/B data in `para`, as `b6slot`) are tested once
   with the owner at the device; device-changing commands as approved there.
   Decisions (the owner 2026-12-07): a page of the overlay; Fastboot and Reboot to Android need a second
   tap; "Recovery" = LK fastboot, labelled "Fastboot"; after Shutdown a "Switched off" screen (later a
   custom image).
   **Built 2026-12-07** (host tests; device test open):
   - `b6keys -M CMD -m 1500`: runs the menu command while the key is still held; a release after that
     sleeps no more; held on to `-t 8000` → `reboot-bootloader`. Short press (< 1 s) sleeps as before.
   - `einkctl overlay power` (CTL_OVERLAY arg 2): einkd sends PAGE (`EINKD_PAGE_POWER`) to the overlay,
     then opens it. Overlay page "Power": Shutdown, Reboot (one tap), Fastboot, Reboot to Android
     (second tap, the line below says what happens), Close.
   - `b6-power shutdown|reboot|fastboot|slot-a` (`android` renamed to `slot-a`, button "Slot A", 2026-12-08: Android retired, slot A = test slot): message screen `b6-screen` (full screen, one GC16 thanks
     to the first-frame wait), `einkctl sleep` (panel done, einkd holds updates while services stop), then
     `poweroff` / `reboot` / `reboot-bootloader` / `b6slot set-active _a` + `reboot`. A failing final
     command resumes the panel (and sets slot B again). `test_b6power.py`.
   - `b6slot set-active _a|_b`: as LK's `fastboot set_active` (suffix field, target priority 15 / tries 7,
     successful kept, other slot 15 → 14); compared with the metadata LK wrote (`_b`, B 0x9f, A 0x9e).
   - Device 2026-12-07: menu and Reboot work (owner). The light stayed off after the reboot: fixed with
     `b6light restore` at boot (`docs/rootfs.md`).
   - Shutdown verified 2026-12-07 (owner, USB unplugged): "Switched off" stays, the reader is off, the
     power key starts it, frontlight restored. Fastboot and Reboot to Android from the menu: not tested
     yet (skipped by the owner).
   - Off screen image (2026-12-07, the owner): Shutdown shows an image instead of the text. Default
     `/usr/local/share/b6/off-screen.png` (the owner's sketch; not in git, `rootfs/build.sh` takes it from
     `work/off-screen.png`), set in KOReader under Settings > Screen > Shutdown screen (plugin
     `b6offscreen`: any image KOReader opens, scaled to the screen, gray PNG in `/var/lib/b6/off-screen.png`;
     "Default image" removes it). `b6-screen -I PNG` draws it; an unreadable file falls back to the text.
   - KOReader follows a time zone change at once (`device/b6/timezone.lua`: TZ = target of the
     `/etc/localtime` link, checked before every `os.date`/`os.time`), no restart needed.
   - Still open: what LK does on Shutdown with USB power connected (charger screen?), and what does LK do with USB power
     connected (charger screen?); Android boots after set-active; the way back with `fastboot set_active b`.
