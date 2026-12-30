# Status and next steps

Last update: 2026-12-07 (local Claude Code session; device on USB, dumps in `dumps/`).

## V1 (2026-12-08, git tag `v1`)

The owner: "capture the current state as V1". Images in `work/releases/v1/` (not in git: eink_key, stock
kernel): `alpine-rootfs.img(.gz)` built from the tag (checked against the device: same programs,
services, configs, KOReader port), `boot_b.live.img` (read from the device) and `boot_b.img` (rebuilt:
same kernel/DTB/cmdline/handover, newer rescue console). Restore steps in its README.md; gap: the
command used to write p50 the first time is not recorded.

**After V1 (2026-12-08):** assessment and decisions in `docs/porting-options.md` ("Assessment after V1"):
stay on Alpine; GPL source request drafted (`docs/gpl-request.md`, to be sent by the owner); slot A (Android)
to be retired and used as the mainline test slot (plan there, not started).
E-ink reverse engineering (same section, "Without the GPL source"): waveform format, mode mapping, output path,
TPS65185 sequence written up in `docs/eink-driver.md`. Read-only trace module `kmod/b6trace` run on the
device 2026-12-08: frames and TPS65185 sequence match the written spec (`docs/eink-driver.md` "Observed on the
device"). RE step 3: reference frame generator `tools/eink_frames.py` reproduces all four captured updates byte for
byte, and a known-image capture (grey ramps) from the images alone.
**Path C (mainline) chosen 2026-12-08** (`docs/mainline.md`): Linux 7.3.8 (7.4 since 2026-12-22, both slots; `docs/mainline.md` "Kernel version update") boots from slot A (M1 reached:
CPUs, memory, GIC, timer, watchdog, ramoops log read back from slot B after the automatic fallback). M2
reached the same day: eMMC (HS 52 MHz, Alpine partition mounts) and a USB serial shell (MUSB + tphy). M3 in
progress: shell chrooted into Alpine (read-only); PMIC, power key, RTC (stock year base 1968 mapped, read verified), touch
controller on i2c0 and frontlight (LM3630A) on i2c2 and charger (MT6371) on i2c5 work. Open in M3: none. Next: M4 display; panel-safety review done (`docs/m4-display-safety.md`), M4-0 done (EPD pin levels after LK). LK patched on both slots 2026-12-08: no more VCOM EEPROM programming per boot (`tools/lk_vcom_patch.py`); stock kernel patched too (`tools/kernel_vcom_patch.py`, `boot_b`). Stored VCOM read back: −2840 mV, correct. M4-1 (MT6765 display path, rails off): drivers probe on mainline (trial 1); trial 2 read the state LK leaves: path configured as stock, larb0 display ports physical, SMI clocks on; ICN6211 unpowered until a modeset; trial 3: first mainline modeset, 20 s all-zero frame, ICN6211 stock table read back equal (24/24), no errors; byte order: RDMA swap = DRM_FORMAT_BGR888, DSI PSCTRL kept as LK/stock by patch 0012; trial 4: PSCTRL and MEM_CON equal to stock during scanout. M4-1 done; rails-on safety review written (F12–F20, R10–R12, revised M4-2…M4-5); design A (own TPS65185 driver) decided; M4-2 done (template frame scanned out, byte-exact, rails off); M4-3: own driver `mainline/drivers/b6-epd-pmic.c` written (read-only build; power code behind CONFIG_B6_EPD_PMIC_POWER), lockup/watchdog config, test plan M4-3a (probe, temperature, watchdog sysfs, panic notifier) and M4-3b (watchdog expiry, boot-loop recovery). M4-3a passed (probe, pins, temperature, panic notifier drops the rails); watchdog not running under mainline → test init starts it; M4-3b passed: frozen pinger → hardware reset after 28 s, LK cleared the dm-verity state via the pre-armed `para` flag, V1 without key press. R10 met. Watchdog design review: kernel starts it at probe (patch 0014), nowayout, pretimeout IRQ → panic governor. Next: one trial M4-3c (first rails on, "empty update" with `b6empty`, drive 0) + M4-3d (watchdog v2 expiry), image 0682f02b…: empty update electrically as planned (rails on 170 ms, PG after 9 polls, no faults, off afterwards; no visible change on the panel (owner) → M4-3c passed. M4-4 passed: DU square black (rails 219 ms) and back to white (243 ms) exactly where predicted, nothing else changed, no PMIC faults (the owner watched). LK hands over with the watchdog running (WDT_MODE 0x7d). b6du DC pairing fixed. M4-5 passed (image 4a9048e9…): INIT, GC16 white → 16 grey bands → white, all as expected (owner), rails 413–680 ms, no faults; first attempt stopped safely in the rails-off dry run (read-back from write-combined buffers, fixed). Black dots under a flashlight, unchanged by a second INIT → fixed panel features; also present through LK's INIT and on V1 (owner). Target architecture decided (PocketBook model: KMS e-ink kernel driver, option b in mediatek-drm + engine library; einkd; Qt 6 apps via an own einkd platform plugin; Debian; no Wayland). Mainline first: E1 engine core done (`mainline/eink/`, byte-identical to the Python reference); E0 passed (kernel scanout hook + engine spike, rails off by construction: 12 updates byte-identical, one frame per 12.13 ms vblank, 0 underruns); next E2 (KMS driver with damage/mode property and the in-kernel power path): review and plan written (`docs/m4-display-safety.md` "E2"); E2a passed 2026-12-08 (image 99571c68…, power stub: e-ink CRTC with logical 1072 × 1448 mode on the 432 × 1089 hardware timing, engine, `b6e2` 15 updates byte-identical to the model, faults handled, no panel change); E2b (rails on, kernel switches the panel power): trial 2026-12-08 passed all 7 steps (INIT, GC16 bands/white, DU square, GL16/GLR16 first time; the owner confirmed each, no PMIC faults); a repeat was refused safely by a too-strict temperature recheck (27/28 °C jitter), fixed (±2 °C tolerance, image 2e01a989…); re-test passed (INIT, GL16, GLR16, no faults). **E2 done**; next E3 (einkd KMS backend): plan written (`docs/eink-engine.md` "E3 plan"), decided: D1 Bayer dither in einkd (stock dither RE in E5), D2 own writable mainline root on p42 `b6test`. **E3a passed without touch** (image 3bff25ab…: einkd/einkterm on the KMS driver, sleep/resume; findings: touch probe fails since M4-3a, einkd needs its own auto clean on KMS, drain not exercised). E3a-2: einkd auto clean (GL16) verified on the panel; touch cause found: GPIO72 (ICN6211 switch) also powers the touch controller and was off until the first modeset; DT fix (always on, as stock) verified in E3a-3. **E3a done** (einkd + einkterm on the KMS driver with touch, soft keys, auto clean, sleep/resume). Next: E3b (Alpine root on p42 with einkd, status bar, launcher, KOReader). **E3b in progress** (host only, nothing built or written): decisions (owner): b6net + SSH, power key unused for now, all V1 UI; mainline init: 2nd ACM port + handover to p42 when it carries `/etc/b6-mainline`; `PROFILE=mainline rootfs/build.sh` (label b6main, p42 fstab, no vendor data, no b6slot/b6light/fuelgauged/WiFi). **E3b passed 2026-12-08**: mainline boots into its own Alpine root on p42 (launcher, status bar, Settings, KOReader with a book, SSH over USB). Gaps: battery %, WiFi, power key, MTP. **Frontlight on mainline verified 2026-12-08** (owner: overlay, presets, sliders, KOReader): `b6light` writes `/sys/class/backlight/frontlight-{cold,warm}` when present; fades between levels (≤16 steps × 12 ms, both kernels; `-i` immediate). **E4 passed 2026-12-09**: queued updates chained without a power cycle (71 of 120 chained, 0 failures; `docs/m4-display-safety.md` "E4 trial"). Next: native battery % and WiFi on mainline (no Android components). Battery: MediaTek's gauge studied, own coulomb-counter driver **works on the device 2026-12-09** (start SOC from OCV, status/current sign verified by unplugging; `docs/battery-gauge.md`); long-discharge validation prepared (`tools/b6_drainlog.sh` runs on mainline; the real run starts when the owner unplugs USB at the end of the day); idle draw ~175 mA on mainline noted. WiFi: feasibility study done (`docs/wifi-mainline.md`): CONN power domain, supplies, XO, shared memory missing on mainline; MediaTek route (WMT/BTIF + gen4m, ~300k lines) vs lean route (own consys + minimal WMT + mt76); route B chosen (the owner 2026-12-09); W2 done: stock cold start traced (supplies, power domain, EMI patches, ~20 WMT commands over BTIF, WiFi itself over WFDMA); W1 passed 2026-12-09 (CONN power domain, supplies, MCU reset on mainline; chip ID 0x10020300, HW/FW 0x8a00 as stock); W3a passed 2026-12-09 (shared memory at 0xbf000000, ROM patches copied, CONNSYS MCU boots: state 0x1d1e); W3b passed 2026-12-09 (own BTIF PIO driver, STP, the stock WMT sequence incl. MCU patch and RF calibration, all values as stock; BTIF TX byte-wise, RX polled, PIO RX interrupt unusable); W4a in progress 2026-12-09 (mt76 MT6765 variant, patch 0020: probe, wlan0, N9 firmware download work; trial 3: firmware starts after copying its DL_TO_EMI regions into the shared memory; trials 4–7: MCU answer pairing (LP_INFO), V2 command set, PM_STATE_CTRL skipped → `wlan0` up on mainline 2026-12-09; trial 8: TX drains (ring 0 + gen4m DMA scheduler/GLO_CFG), RX ring 0 empty, false CCA 0; trial 9 (no EFUSE_BUFFER_MODE): unchanged; the firmware acknowledges EXT CHANNEL_SWITCH without tuning (gen4m never sends it) → needs firmware-driven scan/BSS commands (gen4 set); mixed mode step 1 (firmware scan + gen4m BSS_ACTIVATE_CTRL, WTBL 32): trial 10 first reception (channel 1 only: mt76 dropped frames of other channels); trial 11 **scan works on mainline** (10–13 BSS on 2.4 + 5 GHz, levels as V1); step 2: stock connect captured on V1 (`kmod/b6wlantrace`, `tools/gen4m_cmd_decode.py`), gen4m connect implemented (`mt7615/mt6765.c`); trial 13 **first authentication on mainline** (open auth, status 0); trials 14–17: association on 2.4/5 GHz, WPA2 handshake completes when EAPOL goes through the ALTX queue; data in the station AC queues is never sent (TX_DONE: flushed, count 0); firmware disassembled (NDS32, ~98 % plain); trials 19–29 (V1 register comparison `kmod/b6wlanregs`, MCU memory peek over WMT): data frames were queued in WMM set 1 (PLE DRR_STA_WMMID_ERR), the firmware rate table is not adapted, and LDPC TX is not received → fixed (WMM set 0, minstrel rate as fixed TXD rate, no LDPC): **WiFi works on mainline at 2.4 GHz** (DHCP, ping 0 % loss, HT MCS7 65 Mbit/s, trial 28/29); open: 5 GHz link drops ~4 s after connect unless the channel is kept, and unicast RX fails on 5 GHz (VHT TX works); CONNSYS ROM reads back as zeros (not dumpable over WMT); WiFi off/on fixed (b6-consys use count: `wifi 0` powers CONNSYS off, `wifi 1` starts it, trial 30: 3 cycles clean); 5 GHz VHT80 works (#88: no 160 MHz caps, connected BSS info on key install, no VHT RX LDPC on mac80211's band copy; RX VHT MCS 9); stock driver version identified (Motorola gen4m `f72d1f101aae`, `docs/vendor-sources.md`); WiFi starts at boot on the mainline root (`b6-wifi` via b6-consys, fixed MAC shared with V1; #89: BTIF RX interrupt off, no more IRQ storm; #90: no mt76 NAPI warnings on WiFi off, 3 restarts clean); WiFi power: 2.4 GHz connected idle +47 mA on mainline vs +45 mA on V1 (equal), 5 GHz VHT80 +82 mA; mainline base system ~43 mA above V1 with WiFi off (105 vs 62 mA: base-system power item, not WiFi); battery hang = stale auto-sleep config on p42 (fixed); #91: link monitoring by the firmware (beacons stop reaching the host ~30 s after connect: mac80211 reported beacon loss and probed every second; now 0 losses, 2.4 + 5 GHz); router-off tests: reconnect fixed in #94 (a failed authentication left the join channel grant with the firmware: later scans saw channel 1 only), loss detection via firmware beacon timeout + mac80211 connection monitor (#93; power-pull test detected and reconnected); scan watchdog (#92) and stale scan-done filter (#93) as protection; country: `wireless-regdb` + `b6-wifi country [XX|auto]` (default from the time zone; DE/ETSI active on #97); the firmware domain command (gen4m 0x0f) hangs the firmware when sent during the WiFi start (#95/#96) → off by default (quirk bit 14) until its timing and the empty scans after it are understood; WPA3-SAE works on mainline (#97, PMF, transition-mode AP); saved networks from before the WPA3 change stayed WPA2 until 2026-12-19: `b6-wifi` now adds SAE and optional PMF to saved passphrase networks at a WiFi start (`b6-wifi wpa3`; verified on the reader: SAE, PMF, 0 % loss; `docs/settings-app.md`); power work started (`docs/power-mainline.md`): no cpuidle/cpufreq on mainline; 7 cores off saves only ~5 mA (100 vs 105 mA) → the 43 mA gap to V1 is system-wide (SODI/DRAM/Vcore, SPM); PSCI CPU_ON after CPU_OFF fixed (#107: the stock kernel powers the parked core down by SiP POWER_DOWN_CORE/CLUSTER from another CPU, b6-pm P5); SPM firmware started on mainline as the stock dvfsrc driver does (#106, SPM/DVFSRC registers equal to V1, b6-pm P4); PSCI core-off idle state works (#109, disabled at boot by patch 0022, enabled after the b6-pm setup; enabled at boot it hung #108); mainline base now 65–67 mA vs V1 62 mA (WiFi off; core-off saves 8–10 mA); b6-pm boot service on the mainline root does the setup and enables the idle state; cluster-off idle works (#112, cpuidle paused during CPU bring-up as stock): **mainline base 62 mA = V1** (WiFi and light off); SODI gains nothing on V1 (61/60/62 mA on/off/on), not ported; **suspend works on mainline as s2idle** (power key sleep/wake, WiFi off during sleep, #115), s2idle sleep current ~33 mA vs V1 < ~6.5 mA (SPM suspend); Vcore DVFS runs on mainline (700 mV = V1); CPU DVFS studied 2026-12-12 (B6 bin 2.2/1.6 GHz, signoff table found in the stock Image; SSPM hybrid route chosen; **CPU DVFS works on mainline #117** (`b6-cpufreq`: SSPM switches PLLs/VPROC as stock, schedutil, top OPP 8 = 1750/1050 MHz until thermal limits exist, idle VPROC 644 mV vs 800 mV before, started by `b6-pm up`; open: current measurement, EEM; `docs/power-mainline.md`); **thermal limits work on mainline #121** (`auxadc_thermal` MT6765 entry with the stock formula, calibration from LK's eFuse copy `atag,devinfo` via `b6-devinfo`, CPU zone with the stock trips 85 °C passive / 117 °C critical, cpufreq cooling verified by emulation; idle 30 °C = V1); **per-chip CPU voltages on mainline #122** (V1's EEM results + 25 mV, static table `/etc/b6-cpufreq-volt` via `b6-pm`, stock caps; VPROC 800 vs 850 mV at the top OPP, stress tests clean; full EEM port in the backlog); speed modes (#123: normal = 1750/1050 MHz cap by default, `b6-pm cpufreq mode performance` = 2.2/1.6 GHz); **eMMC HS200 on mainline #123**, **HS400 since #140** (pio register order fixed in our mt6765.dtsi: drive/pull fields went to the wrong block; stock pin drive and data strobe DLY3 = 20; reads 198–210 MB/s vs 147 MB/s in HS200, writes 171 MB/s, backup comparison and 1 GiB write/read-back clean, survives SPM sleep; `docs/mainline.md`); **MTP works on mainline #126** (upstream musb flushed early-arrived OUT packets when a request was queued, and raced with arriving ones; patch 0026 drops the flush; KDE: list, 1 B–32 MiB up/down hash-equal, delete; 5.2/9.6 MB/s up/down in PIO; `docs/rootfs.md` "Books over USB"); **USB cable detection on mainline #129** (charger sets the musb role: device on a computer, none on unplug/wall charger, PHY off; replug restores serial + MTP; `docs/mainline.md`); **WiFi power through rfkill #129** (`b6-consys-wifi`: unblock = CONNSYS + mt76, block = off; kernel switches WiFi off for system sleep and on after it; `docs/wifi-mainline.md`); **SPM suspend works on mainline #134** (opt-in `deep` in `/sys/power/mem_sleep`, s2idle stays default; stock sequence traced on V1 with `kmod/b6spmtrace`: SSPM IPI SPM_SUSPEND/RESUME, SiP SPM_SUSPEND_ARGS 0x80098, PSCI CPU_SUSPEND 0x01010005; 10-s sleeps wake by RTC via EINT as stock; the SPM interrupt stays masked (no polarity on mainline), I2C2 multi-channel DMA mode restored by SiP after the wake (frontlight); **sleep current 6.8 mA (#136, 15 min; s2idle 33 mA; V1 < ~6.5 mA)**; I2C0/I2C1 pin parking as stock (#135); long-power-press reset recovers a sleep with the watchdog off (owner); **deep is the default since #137** (`b6-pm up`, `SLEEP` in `/etc/b6-pm.conf`); USB plug-in and cover opening wake it (settings `USB_WAKE`, `COVER_WAKE`, verified #137); endurance run 50/50 SPM cycles ok (#137); its two open items fixed 2026-12-13 (#148): WiFi did reconnect after a kernel-path sleep but with a random MAC (b6-consys keeps the MAC in the DT), USB with a host connected survives the SPM sleep (patch 0029: glue interrupt mask + PHY after the wake; umtprd `endpoint-shutdown.patch`: EINTR from the freezer unbound the gadget); 10/10 + 5/5 sleeps with the laptop connected, MTP afterwards; **One root since 2026-12-13 (#151)**: V1 retired, mainline kernel in both slots (A and B verified), Debian main root on p50 (45 GiB, GPT `regrow`), rescue root on p42 (automatic after 2 failed boots, verified), `b6-kernel` A/B updates with 3-try trials (LK's extra crash-dump pass after mainline reboots; `docs/debian.md` "One root"); boot 10 s faster since #152 (init polls for UDC + root instead of sleeping 10 s: launcher at 9 s); einkd boot progress bar tried and dropped (launcher up before the first panel update, logo ghosting); new boot logo flashed through LK fastboot (LK write-protects `logo` before the kernel; fastboot via the preloader handshake `tools/b6_fastboot.py`, since `reboot bootloader` does not reach it on mainline); sleep screen fix 2026-12-13 (KOReader's corner redraw after SLEEP_READY became an 8-pass Video job over the GC16 sleep screen: half drawn, partly negative; einkd now holds non-GC16 updates after SLEEP_READY and sends them on resume; the negative drained GC16 at display off explained and fixed 2026-12-18: the engine drove its pending updates after the bridge chain was off; the queue is now finished before the output goes off (`docs/eink-engine.md` "Display off")); standby drain fixed 2026-12-18 (#156): long sleeps drew ~20 mA because every system resume left the CONN power domain on (genpd powers it on, cannot switch it off without the CONNSYS supplies; the chip then keeps the 26 MHz clock requested in all sleeps after the first 90-min timer wake); b6-consys now cycles CONNSYS on/off after each resume, 3 sleeps deep in a row (`docs/power-mainline.md` "Standby drain"); battery-empty power-off no longer frozen by the sleep loop; open: long unplugged sleep to confirm the current; **WiFi loss on a weak 5 GHz link fixed 2026-12-18 (#160)**: the TX status of gen4m fixed-rate frames lost bandwidth and guard interval, minstrel never saw the failures of the rate in use and stayed on VHT80 MCS 9 (up to 100 % ping loss at −70 dBm; now 0 % in 7 of 8 runs, rate moves MCS 7–9; `docs/wifi-mainline.md` "TX status of fixed-rate frames"); the WiFi country had not been applied on the Debian root (Debian-signed `regulatory.db` rejected by our kernel: upstream-signed alternative selected, `country DE: DFS-ETSI` verified); rate fallback inside a frame since 2026-12-19 (trial kernel #170 in slot A, #165 kept in slot B): the driver writes minstrel's rates into the WTBL rate table as on every other mt7615 and the hardware falls back (2 tries per entry); the firmware's own table is static and failed completely because our station record carried the peer's LDPC bit (now cleared, as stock); verified at −62 dBm (0 % loss, 16 MiB in 1.2 s, table walk seen), **open: check on a weak link (≤ −70 dBm)** (`docs/wifi-mainline.md` "Rate table"); **display items closed 2026-12-18 (#163)**: flash-then-mode as one request ("eink stock" bit 20: the HD/Regal pass behind a GC16 is no longer lost), a GC16 with its own dither (bit 21; stock gives it the last job's), sleep screen as one 16-grey GC16 with dither 4 in every app mode (`EINKD_SLEEP_MODE`, verified in `b6eink/last`; visual check by the owner pending), `b6/dither2.bin` load error at every suspend gone, frame hash off by default; **sleep/wake faster (#163)**: wake interrupt → screen complete 1.16 s (was 1.75 s + 0.15 s of script work), touch resume no longer blocks the system resume (patch 0031), sleep settle 0.6 s (`docs/power-mainline.md` "Sleep and wake speed"); sleep-screen mode in Settings → Display and light since 2026-12-19 (einkd `CTL_SLEEP_MODE`, `einkctl sleep-mode`, stored in einkd's policy file); open: partial anti-flicker type 3 (unused), first update generated during the bridge enable; **sleep screen came back after a wake: fixed 2026-12-18 (#165; the owner 2026-12-19: wake-up looks right)**: the first update after an enable goes through the waveform path and did not reach the stock engine's image, so the next partial HD update (KOReader's clock tick) redrew the last stock job, the sleep screen, outside its own area (replayed in `test_eink_stock_c.py`; `docs/eink-engine.md` "Sleep screen back after a wake"); **frontlight and the sleep/wake refresh (2026-12-18)**: `b6-suspend pre` puts the light out before the sleep screen is drawn (owner: the flashes were lit), `post` brings it back when the wake update is on the panel (`WAKE_LIGHT=after|with` in `/etc/b6-power.conf`; einkd's resume reply "redraw" says whether an update follows; confirmed on the panel by the owner 2026-12-19); #165 in both slots since 2026-12-19; rescue root reinstalled 2026-12-19 from a fresh image and booted once (`docs/debian.md`); driver #154: a pending GC16/INIT is no longer replaced by a later non-flash request (leaving a book in Magazine for KOReader's home screen: GC16 + 3 EXTREME within 0.4 s, the GC16 was dropped, strong ghost); KOReader plugin crashes fixed (b6offscreen `path` taken by PluginLoader, b6einkmode loop `_` hid gettext); **reboot path fixed 2026-12-18 (#163)**: `b6-bootreason` clears the kernel part of LK's RAM console as the stock kernel does (no crash-dump pass after a reboot), `reboot bootloader` reaches LK fastboot in 10 s, einkd exits on SIGTERM (reboot to shell 16 s, was ~120 s; `docs/bootloader.md` "Fixed 2026-12-18"); **Debian root on mainline: D1 #138, D2 + D3 #140** (default mainline root since 2026-12-12; MTP, power-key sleep/wake, USB plug-in wake, frontlight, battery log; systemd owns the watchdog (16 s, pretimeout 0: with mtk_wdt's pretimeout the real deadline was half the timeout and equal to systemd's ping interval → resets; fixed and measured); WiFi firmware and KOReader (official arm64 build, repacked) as packages; einkd, interim LVGL UI, KOReader as user b6, locales en/de; next: resident Qt system app (status bar, quick menu, power menu; design `docs/system-app.md` with the owner's decisions; Q0 Qt SDK, Q1 einkd Qt platform plugin, Q2 Qt status bar (Material Symbols icons), Q3 quick menu + advanced refresh + power menu (polkit for root actions) done and verified on the panel; Q4 einkd fallback power menu verified; Q5 battery notices/power-off + German done on the host; Qt launcher (port of the inkpad-office launcher) verified on the panel; Qt Settings (all LVGL pages + language, WiFi country, apt; user b6 + allowlisted root helper + polkit) deployed, panel test pending; **Settings 2026-12-18**: network details on the WiFi network page (signal, link speed, channel and width, standard, security, addresses, gateway, DNS, MACs, country) and an own System updates page (package list with versions and sizes, progress bar from apt's status lines, apt output only under Details or after a failure, never interactive; a check takes ~10 s on the device; first real check: 3 security updates listed; installed through the page by the owner 2026-12-19, versions verified with dpkg); e-ink refresh modes: stock A2 + dither type 3 reverse-engineered and byte-exact (`docs/eink-driver.md` "Stock A2 and dither type 3"), A2 waveform in the mainline driver and einkd (host, panel trial pending); stock mode pipeline decompiled and traced 2026-12-13 (`docs/eink-driver.md` "Stock mode pipeline": path per Bigme preset, remap/dither/history rules, all six built tables byte-exact in `tools/eink_stock.py`; auto clean = multi-pass per-pixel clean in the driver, not a repaint), per-pixel paths HD (GLX16 + dither 4), Video (xrapid_4bit_af, 8 passes) and Default (du_slow_5bit, 4 passes) byte-exact against V1 snapshots (`kmod/b6idxsnap`; models `tools/eink_stock.py`, `mainline/eink/eink_stock.c`), mainline port done (plane property "eink stock", einkd sends Bigme's codes); 2026-12-13: dither types 1/2/3/4/7/8 byte-exact incl. partial areas (type 2 map as firmware `b6/dither2.bin`), Video pass index in 6 bands (5 kthreads) + PASS_WAIT_MS 25 against the rails power cycle between passes ("second draw" seen by the owner), Bigme's SurfaceFlinger contrast/colour-enhance shader ported to einkd (Comic 90/90, Magazine 80; `docs/eink-driver.md` "Image processing"), own per-app dither setting; deployed (kernel 721d89ca…), panel check 2026-12-13 (owner: looks right); quick menu no longer drawn over by app damage under it; launcher dock grey #cccccc (#e3 vanished under Default's dither 3, as on stock); UI font Amazon Ember and KOReader default Bookerly from a local copy only (Dalton Maag EULA: never in git or a shared image; `work/fonts/`), Noto Sans otherwise; open: partial anti-flicker type 3 (never used by Bigme); Q6 rotation 2026-12-13 (portrait + both landscapes, system-wide, KOReader follows; panel check OK) and Q7 auto-rotate (SC7A20 accelerometer on mainline, Auto-rotate toggle; `docs/system-app.md` "Q6", "Q7")); open: longer sleep-current comparison (12.7 vs 6.8 mA, short run), cover → sleep) — D1: (`docs/debian.md`: systemd, trixie, in /debian on p42 beside Alpine, selected by `/b6root[.once]`; boots in 19.5 s, SSH, WiFi, b6-pm, SPM sleep; built with `debian/build.sh` in a tool root without host apt/dpkg; next D2: USB/MTP, power key, sleep policy, battery, frontlight); `docs/power-mainline.md` "SPM suspend"); **cover (hall) sensor on mainline #136** (GPIO5, gpio-keys SW_LID, wakes on opening); USB plug-in wakes since #137 (MT6371 `wakeup-source`); overnight 6.2 h without a hang, 153 mA average with WiFi on 5 GHz; discharge to cutoff still open (stopped at 56 %); Motorola MT6765 power sources (4.14) fetched; SPMFW index by SMC does not fix CPU_ON; unused PLLs off: ~1 mA; **display scanout runs nonstop on mainline: 30 mA** (103 vs 73 mA with the CRTC off; stock stops scanout between updates); scanout pause in the e-ink CRTC (stop DSI video + RDMA 1 s after the last update, rails only after 2 vblanks of the restarted scanout) works (#101: 12 resumes, all updates ok) but saves only ~6 mA; DSI power-down adds ~3 mA; ~17 mA remain in the mm path/ICN6211 (V1 keeps both on); DCM ruled out: on MT6765 LK sets it for both kernels, the stock kernel writes no DCM register; V1 likely saves via SODI (SPM); `docs/wifi-mainline.md` "W4a"); discharge run on mainline kernel #53 started 2026-12-09 ~03:25; stopped at 03:30: einkd's auto sleep (V1 power config, AUTO_SLEEP=10) ran `b6-suspend`, kernel suspend ("mem") on mainline never resumed (no wake by power key, watchdog stopped in suspend), 99 % → 67 % (V1 reading) by 12:40, ~80 mA (guess); fix: mainline profile AUTO_SLEEP=0 + SYSTEM_SLEEP=no (`b6-suspend` refuses system sleep); mainline suspend stays a power to-do; discharge run to be repeated: einkd KMS backend, drain on CRTC disable, 200 ms minimum PMIC off time (datasheet), soft-key zone (`docs/m4-display-safety.md` "E3a") (`docs/m4-display-safety.md` "E0"); apps afterwards); watchdog: hang → reset ~17 s after the last ping, pretimeout IRQ never reaches Linux (ATF FIQ, guess); "started at boot" not logged, cause open (`docs/m4-display-safety.md`). Verified with the owner (M3e): touch, soft keys, power key, frontlight (cold/warm, full range); charger charges under mainline.

## Verified

- Partition dump analysed (boot, dtbo, lk, vcom, waveform, super layout) → `docs/partitions.md`, `docs/hardware.md`
- Stock kernel 4.19.191 with built-in e-ink driver; userspace interface identified
  (`/dev/mtk_disp_mgr` DISP_IOCTL_*, `/dev/graphics/fb0`) → `docs/eink-driver.md`
- Tools tested offline: `bootimg_extract.py`, `lpextract.py` (also on the real super.bin),
  `repack_boot.py` (no-op repack == stock boot_a), `mkcpio.py`
- `initramfs/build.sh` produces `work/b6-linux-test.img`
- Dumps taken with mtkclient; target config SBC/SLA/DAA all off → `docs/bootloader.md`
- mtkclient reads work from the looping state (preloader mode, no buttons); `boot1`/`boot2` dumped
- Cold-boot loop characterised from the host: preloader-only enumeration, fixed ~30 s
  cycle with two resets, never reaches fastboot/adb → `docs/bootloader.md`
- Books over USB as an MTP device (our umtprd package with a reconnect patch + FunctionFS,
  message-queue shim; Dolphin copy both ways, survives reconnects, 2026-12-07) → `docs/rootfs.md` "Books over USB"
- Overnight suspend: 6 h 41 min, 95 % → 94 %, 9 gauge/SPM wake-ups each re-slept (2026-12-07)

## Not yet verified (needs the device)

- **Installer for other readers (plan written 2026-12-27: `docs/installer.md`; backup and compatibility check
  built (`installer/`), not yet run on a real reader; first step built and run on this reader 2026-12-27 (#240: own VCOM accepted, six wrong values refused, trial boot marked good): VCOM, CPU bin and panel type from the reader itself instead of built-in values):** a way for others to switch their B6 to this system.
  Needs at least: a full backup first, unlocking, the storage layout, the reader's own waveform and WiFi firmware from its
  own partitions, both roots, both kernel slots, a tested way back. The owner's decisions are open (end of the plan).
- **Factory reset** (2026-12-26): run on the reader through Settings by the owner, worked (`docs/debian.md` "Factory reset").
- **Partitions** (2026-12-26): rescue root 4 GiB, main root 53.3 GiB; small partitions incl. `vcom` moved, LK finds them by
  name (certain; `docs/debian.md` "Small partitions moved").
- **USB after a boot without a cable, battery usage asleep** (2026-12-30, not released): the computer never saw a reader started
  without a cable (USB PHY force bits; patch 0034, `docs/mainline.md` "USB cable"); Settings showed 0.0 % per hour asleep
  (`docs/settings-app.md` step 5). Both installed on the reader (kernel #241, slot b). Open: a real boot without a cable, the
  usage shown after a night.
- **USB network optional, quiet journal** (2026-12-30, not released): the network over USB is off by default on the main root
  (Settings → WiFi → Advanced settings, `b6-usb network on|off`; the rescue root keeps it on) and has a carrier only while
  the computer's side answers, so no DNS requests go there otherwise (`docs/debian.md` "USB network"). After a good boot the
  journal gets only the kernel's warnings and errors; the clock's minute wakes no longer write to the eMMC
  (`docs/power-mainline.md` "eMMC during the clock"). On the reader: kernel #242, slot a, marked good. Open: a night on battery.
- **Release v1.2.1** (2026-12-28): published, signature and checksums verified, installed through Settings, kernel trial marked good. After it (not released): the update page says at once that there is no network
  (the USB network keeps a default route without a cable, so `apt` waited), shows the last check as its headline, and Info shows the version of `b6-release`.
  Releases carry only the packages that changed (`docs/packages.md`, from 1.2.2). VCOM, CPU bin
  and panel type from the reader itself, sleep fix, cheaper clock.
- **Release v1.2.0** (2026-12-26): published, installed through Settings, kernel trial marked good, factory image on the
  reader = v1.2.0.
- **Rescue system** (the owner's request 2026-12-26): minimal image with its own home screen and a mark in the status bar;
  installed on p42, first boot checked with the owner, updated from the main root to v1.2.0 (18 s, three packages; certain).
  Open: the update started by the Settings helper itself (from the release after v1.2.0), a factory reset started on the
  rescue system (`docs/debian.md` "Rescue system").

- **Plan (the owner 2026-12-20):** 1. awake current, 2. finish the display work, 3. WiFi fully working (**closed by
  the owner 2026-12-20** after the power save fix, #190; leftovers in `docs/wifi-mainline.md` "Power save" "Open"); sleep-current
  runs over night in between (the #174 run is not started yet); a full discharge 100 % → automatic power-off in
  the next days. **Bluetooth (2026-12-25):
  start, scan, WiFi off/on beside it and a paired LE keyboard (reconnects after a sleep) work; idle current open** (`docs/bluetooth.md`). **SD card:
  slot in the kernel, no card tried yet** (`docs/mainline.md` "SD card"). **Home screen as the first picture after a
  boot, 7.5 s after the kernel start instead of 9.6 s, no terminal before it** (`docs/debian.md` "Boot order"). Later: audio
  (microphone with a switch that blocks all access). Not wanted: USB host mode. GPS: treated as absent (the
  CONNSYS chip could do it and the stock image declares it, as it declares telephony; no sign of an antenna).
  **Packages from GitHub Actions through an APT repository: in work (2026-12-25).** Decisions (owner): the
  repo becomes public (archive on its GitHub Pages), the kernel is part of the pipeline, publishing on version
  tags (every push only builds and tests). Done: boot image without panel data (#228: the engine loads
  waveform and dither map from `/lib/firmware/b6/` at the first modeset; `b6-panel-data` copies the reader's
  own `waveform` partition; build without the stock dump, `tools/boot_template.py`); on the reader since
  2026-12-25 ("waveform v5 loaded" 7.3 s after boot, updates run). History audit for going public: no device
  identifiers, keys or large binaries in 432 commits. Licence: GPL-3.0-or-later, kernel parts GPL-2.0-only,
  KOReader port AGPL-3.0 (`LICENSE`). Built 2026-12-25 (`docs/packages.md`): packages `b6-base`, `b6-einkd`,
  `b6-ui`, `b6-koreader-port`, `b6-kernel` (`debian/pkg.sh`, pure-Python `.deb` writer), archive tools, workflow
  `.github/workflows/packages.yml`. Verified locally (certain): the image built from the packages equals the
  previous image file for file (paths, modes, owners); the workflow's build steps run in a clean copy of the
  repository without any dump (tool root, Qt SDK roots, kernel, packages: 39 min on the laptop); apt in the tool
  root accepts the signed archive and refuses another key; 101 self-tests pass. Archive key created by the owner
  2026-12-25 (public half in `debian/b6-archive.asc`, secret set on GitHub). Repository public,
  Pages set up. **The owner's reader runs on the packages since 2026-12-25** (all five; settings kept, packaged
  kernel #228 booted from slot a, trial marked good); **release v1.0.0 published and the reader installed from scratch with it 2026-12-26**
  (main and rescue root, release kernel in slot a; updates in Settings: "up to date"). Update to v1.0.1
  through Settings installed by the owner the same day, kernel included (`docs/packages.md`).
  First CONNSYS power-on of a boot: chip ID 0, the automatic second try 40 ms later works (2 of 2 boots looked at,
  2026-12-26); possibly related to the stuck CONNSYS below (guess).
- [ ] **Standby current** (2026-12-19/20): the scattered sleep readings (0.9–15.8 mA) were the MT6357 gauge's own
  sleep mode, which stock switches off and our driver did not; fixed in #172 (A/B: 9.73 mA ± 0.29 with the mode
  off). The real standby current was 9.7 mA (9 days). Night run on #173 (132 sleeps): the touch/ICN6211 supply
  (GPIO72) left on in sleep costs 2.81 mA, the frontlight chip not shut down 0.37 mA, I2C pin parking 0.60 mA.
  #174 (2026-12-20): GPIO72 supply off in sleep, LM3630A shut down in sleep, TPS65185 in SLEEP during suspend as
  stock (disassembly); function check passed (owner: touch, soft keys, light work). **Measured 2026-12-21
  (night on #193, 7.4 h, five sleeps): 5.7 mA**, about 15 days of standby from a full charge with the stock
  charging profile (95 % of the profile's 2162 mAh; 14 days with the 4.35 V charge before #195; was
  9.76 mA, 9 days). Remaining consumers searched 2026-12-22/23 (`docs/power-mainline.md` "Standby minimum"):
  the SoC sleeps as deep as MediaTek defines; a night of 60 sleeps with single switches (unclaimed pins,
  PMIC rails off in sleep, MT6371 backlight block) found no large one (stock state 5.72 mA; VIO28 −0.19,
  VAUX18 −0.16, VEMC −0.07, backlight block −0.09 mA, pins nothing; VAUD28 must stay: the gauge stops
  counting without it). Confirmation run 2026-12-23 (#225, 30 sleeps): the small ones together save
  nothing (5.61 against 5.65 mA), VMODEM off costs 3 mA: **5.65 mA is the floor, nothing is changed**.
  **Open (found 2026-12-25): CONNSYS stuck after that run** (every power-on read chip ID 0 for two days:
  no WiFi, CONN domain on, sleeps at ~19 mA, battery 96 → 53 %; a reboot cured it; trigger not found, not
  reproduced by 20-s and 10-min VMODEM-off sleeps). #226: `b6-consys` keeps the power state of the
  first such fault (debugfs `b6consys/fault`, `b6-suspend` saves it to `/var/log/b6-consys-fault.log`) and
  no longer floods the journal; tested by fault injection. #227: the user is told (status bar warning icon,
  notice with Restart / Later, warning on Settings → WiFi; no automatic reboot, the owner's decision; seen
  on the panel with an injected fault, the owner 2026-12-25). No cure
  yet: needs one recorded occurrence.
  Clock cost: measured and cut 2026-12-27 on v1.2.0 → #239 (37 → 24 µAh per minute wake, 8.3 → 7.5 mA calculated; night of 2026-12-27: 7.3–7.5 mA measured in the undisturbed stretches (certain), but 14 mA on average: once an hour a wakeup event of the battery gauge aborted a suspend entry and `b6-clocksleep` gave up, 10 minutes awake each time; fixed the same day (retry) and confirmed: 7.1 mA over 13 h 14 min in one sleep, 7 aborted entries retried; 16 µAh with the option "Lower-power clock", `digits=dots`, off by default by the owner's decision): `docs/power-mainline.md` "Clock wake". Kernel
  slots (2026-12-21): A = #209 (active), B = #208.
- [x] **Live CPU voltage tracking** (2026-12-20, #184–#186): stock's EEM ported (`mainline/drivers/b6-eem.c`, started by
  `b6-pm` before the DVFS start, `EEM=on|dry|off`, `EEM_MARGIN` default 2 steps); values within one step of V1's,
  all 16 OPPs under load without errors, sleep and cold fallback checked; the static per-chip table is the
  fallback. Found with it and fixed: the CPU thermal sensor read 0 °C after every system sleep (no throttling,
  no critical trip); patch 0024 now restores the controller after the wake (`docs/power-mainline.md` "Live
  voltage tracking"). Open: saving in mA, long-term run.
- [x] **Energy-aware scheduling** (2026-12-20, #183): energy model from `b6-cpufreq` (stock coefficients 275 / 85); light
  tasks go to cpu4-7 (94–96 % of samples), busy ones to cpu0-3; saving in mA not measured (`docs/power-mainline.md`).
- [x] **Settings WiFi page** (2026-12-20): scan = refresh icon and three dots → Advanced settings in the header; country and a
  power-save switch (`b6-wifi powersave`, on by default since #190) on that page. Checked on the reader with the page script.
- [x] **Display output off at idle** (2026-12-21, awake-current step b): einkd switches the output off 2 s after
  the last update and touch (`EINKD_IDLE_OFF_MS`), on again at a touch (in parallel with the app) or with the
  next update. 16 mA less at idle (61 instead of 77 mA with light and WiFi on; `docs/power-mainline.md`
  "Display output off at idle"). Bridge enable shortened for it (#206: 10 ms instead of 100 ms wait when the
  supply stayed on, read-back checked, board timing as fallback): about 85 ms less; the owner on #206: no difference felt to
  before the output off. Step c (sleep while a page is shown): measured (touch as wake source costs 4.4 mA
  asleep; about 16 instead of 35 mA estimated while reading) and **not built** (the owner 2026-12-21: no delay on
  every page turn; fast interaction and use come first). The awake-current step of the plan is closed with this.
- [x] **WiFi power save** (2026-12-20, #187–#190, first step of the awake-current work): works, on by default.
  Cause of the lost frames: mt76's write of the RX routing register raced with the firmware's and took the
  management frames away from it in about 6 of 10 WiFi starts (no beacon sync). With the firmware seeing them it
  runs block ack itself: its events now feed mac80211, mac80211 sends no ADDBA requests, and a PMF connection gets
  its IGTK into the firmware (without it every agreement was deleted). 10 starts with power save: 457 pings, 0
  lost, median 4 ms; 100–110 Mbit/s down, 180–200 up; good after sleep and roams. Open: saving in mA (battery
  run), broadcast deauthentication with BIP untested (`docs/wifi-mainline.md` "Power save").
- [x] **Power key presses in a row** (2026-12-20): `b6-power-key` ignored every press for 3 s after a screen-on, and
  presses during the sleep entry or the wake-up were lost. Now every press counts (phase files mark the wake press;
  a press during the wake-up sleeps again); the light fades out and WiFi stops in parallel with the sleep screen.
  Checked on the reader with the key script (six presses in a row). `docs/power-mainline.md` "Power key presses in a row".
- [ ] **Reader asleep again right after a wake** (the owner 2026-12-21, real key): the wake press was taken as a
  request to sleep. Cause (strong evidence, journal): a press during the kernel's suspend entry did not stop the
  sleep and its mark cancelled the wake press's mark. #193: the power key is a wakeup event on every edge (patch
  0032); presses before the screen is on after a wake are ignored; the light returns after the first update, not
  after the HD pass. **Open: the owner's check with the real key.** `docs/power-mainline.md` "Reader asleep again
  right after a wake".
- [x] **E-ink temperature = min(PMIC NTC, battery)** as stock (2026-12-20, #191): `docs/eink-engine.md` "Battery
  temperature source". On the reader: PMIC 28, battery 27.7 → 27, range 8 (PMIC alone: 9).
- [x] **Sleep screen as one update** (2026-12-20, einkd): KOReader's four full flashes (2.2 s) are one GC16 of the cover
  now (1.2 s from the key to display off); `docs/eink-engine.md` "Sleep screen as one update". To be looked at on the
  panel by the owner.
- [x] **First update after a wake** (2026-12-21, #192): the output is enabled by a commit that shows nothing ("eink stock"
  bit 22), the update follows with its own mode and dither (before: every wake was a plain whole-plane GC16);
  `docs/eink-engine.md` "First update after an enable". The A2 rules (partial A2, dither history, anti-flicker) were
  already in the kernel's stock engine: seen live on #192 (`requeued` GU16); the docs called them open by mistake.
- [x] **einkd's own sleep screen** (2026-12-21, the owner: as PocketBook): an app without a sleep screen (launcher, Qt apps)
  gets the screen blurred and faded with a small sleeping reader at the bottom right; one GC16 off, one on.
  `docs/eink-engine.md` "einkd's own sleep screen". The owner 2026-12-21: looks good; the picture's white card
  removed on request (the reader and the letters lie directly on the faded screen). Options (2026-12-21): own sleep screen on/off, blur
  strength, "show the last page at once after waking" (off by default) in Settings → Display and light →
  Sleep screen (`docs/eink-engine.md` "Sleep-screen options"); to be looked at on the panel by the owner. 2026-12-21 (#218): follow-up passes
  that drive only a few pixels are skipped (23 of 62 updates in a test sequence, rails 7.3 s instead of
  10.2 s); the output chain stays on 120 ms after the rails; power-key presses back to back no longer queue
  up on USB; einkd's own sleep screen is decided per sleep (takes over when KOReader is set to "Leave screen
  as is"); launcher dock grey #d0: no dither band beside the All apps tile under Magazine
  (`docs/eink-engine.md` "Grey areas under Magazine"; confirmed by the owner 2026-12-22); clock on the
  sleep screen (Off / While charging / Always; `docs/eink-engine.md` "Clock on the sleep screen"): works with
  the screen off on USB and across system sleeps on battery (the owner 2026-12-22); asleep with `clock=always` 8.4 mA against 5.7 mA without (19.95 h on 2026-12-22, about 45 µAh per minute wake, standby about 10.7 instead of 15.7 days). 2026-12-22 (#219): the gauge keeps 100 % shown until 1 % below full after
  unplugging (`docs/battery-gauge.md`); sleep-screen option `cover=frost` (an app's sleep screen frosted; look to
  be judged by the owner). **Open fault
  (2026-12-21):** twice the panel showed an update that stopped part way (sleep cover inverted; KOReader home
  washed out) while the driver reported "ok"; cause not found; kernel #211 records every update in
  `b6eink/trace` for the next occurrence (`docs/eink-engine.md` "Update trace"). One
  observation to watch (the owner 2026-12-21): the first sleep after the new picture was installed showed a white screen with the
  picture, the second the faded screen. That sleep came 20 s after einkd and the UI had been restarted for the
  install; not reproduced (einkd's image right in three sleeps, with the output off and on before the sleep;
  `work/device/2026-12-21_idleoff/sleep-hash.log`). Cause not known.
- [x] **Grey updates at 22–24 °C** (2026-12-19): negative sleep screen and wrong cover in KOReader the first time
  the reader was that cool; frames and table choice are verified, cause not found. **Not seen again**: panel at
  20 °C on #171 (2026-12-19) and at 15–23 °C on #192/#193 (2026-12-21, normal use): "all images looked fine"
  (owner). Closed as not reproduced (`docs/eink-engine.md` "Negative sleep screen at 22–24 °C"); the test
  switch `b6eink/colder` is removed (#209, the owner 2026-12-21; documented in `docs/eink-engine.md` "Test switch
  b6eink/colder").
- [x] **Battery percentage fell at a reboot** (100 % → 87 %, 2026-12-21): two causes. The driver called the
  charger's "full" 100 % of the battery profile, but the charger stops at 89 % of it (4.35 V / 250 mA; the
  profile's 100 % is a rested 4.39 V, stock charges to 4.40 V / 150 mA); and every boot started again from the
  voltage. #194: displayed 100 % = the charger's full point (DT `bigme,charge-full-percent` 89, attribute
  `full_soc`), and `b6-gauge` keeps the state of charge across boots (file `/var/lib/b6/gauge`, saved every
  10 minutes, before a sleep and at shutdown; the driver takes it only within 15 % of what the voltage says).
  Checked on the reader: full → reboot → 100 %, stored value taken, a contradicting one refused. Not checked:
  a reboot on battery at a middle charge (needs the reader off USB); the empty end (full discharge run).
  **Stock charging profile** (the owner 2026-12-21, #195–#198): the gauge driver programs the charger with
  4.40 V / 150 mA from the battery node and stops charging below 0 °C / from 50 °C as stock (mainline charged at
  any temperature; patch 0033 `charge_behaviour`, battery `health`). Checked on the reader with the test
  attribute `chg_temp_test`. Full point with this profile: 95 % (#199, counted over the first complete charge:
  about 2054 mAh per charge, 1924 before). **Awake while charging** (the owner 2026-12-21, #201): the driver stops
  charging for every system sleep, `b6-suspend` does not sleep while the charger charges (screen off, awake
  until full), a full battery rests (#204: charging stopped from the charger's "full" until 2 % down, status "Full"; the
  charger feeds the system: asleep on a charger the battery loses about 1 mA, awake 20–27 mA from loads on
  the battery side); **stock charge currents**
  for wall chargers (1.8 A in / 1.5 A) and charging ports. Checked on the computer port; open: a run on a wall
  charger (currents, waiting, heat) with the owner; the check of the full point against a rested voltage
  (`docs/battery-gauge.md` "Stock charging profile").
- [ ] **One early-boot crash to watch** (2026-12-21, second boot of #194): `systemd-tmpfiles-setup-dev-early`
  ended with SIGSEGV 3.8 s after the kernel start (before `b6-pm` runs; system "degraded", nothing else
  affected, a restart of the unit succeeded). The only such line in the journal of all boots; no kernel message
  with it; cause unknown (`work/device/2026-12-21_gauge/tmpfiles-segv.txt`). In the same boot
  `/dev/disk/by-partlabel/para` was missing 25 minutes later (`b6-kernel install` failed on it before writing
  the slot state; present again after the next boot, 50 links). Five boots since without either. Act if it
  happens again.
- [ ] **One core at 100 % in the night of 2026-12-21** (owner, before the reboot at 02:48): `koreader.service`
  had used 2 min 44 s of CPU in 19 minutes, and at the stop a second `reader.lua` process (forked after 02:37)
  was still alive and had to be killed: a KOReader background subprocess (strong evidence). Which job: not
  known; the cover cache was last written on 2026-12-17 (not CoverBrowser), the user-installed X-Ray plugin
  scans a book in a subprocess when it is opened and wrote its files at 02:46–02:47 (guess). Not our code; to
  confirm, watch `ps` while the same book is opened (`work/device/2026-12-21_cpu/`).
- [x] `fastboot boot` (RAM boot) supported by LK → **no**: LK panics `boot image decapsulate fail` (2026-12-06)
- [ ] Test image boots: frontlight blink, USB ACM shell, RNDIS network
- [ ] Device runs stably without Android userspace (hang detect / watchdog)

## Boot loop: fixed (2026-12-06)

Cause: dm-verity corruption state in `seccfg` → invisible warning → `mt_power_off` → loop (`docs/boot-flow.md`).
Fix applied 18:51: `para`+0x1000 = `01 00 00 00` via `mtk w para` (original: `work/parafix/para.pre.bin`).
Result: Android boots without key (`ro.boot.veritymode=enforcing`, was `eio`); a cold power-on by
power button alone boots Android (owner, 2026-12-06). Not yet checked: LK reset `para`+0x1000 to 0.
Test images need an AVB hash footer (LK panics `hdr_loaded` without one); `build.sh` adds it now.

## First kernel run: ping test passed (2026-12-06)

Signed ping image in `boot_b`, slot B active → stock kernel ran our `/init` and rebooted into LK fastboot
(strong evidence, `docs/first-boot.md`).
**Full test image: root shell over USB serial works** (certain, 2026-12-06 19:24). RNDIS network fails (MTK RNDIS
rejects host packets). Inventory in `work/device/2026-12-06_linux1/`, findings in `docs/hardware.md`.

## E-ink output from our Linux: works (2026-12-06)

`initramfs/eink-test.c`: legacy ION buffer, **Y8**, `ioctl(/dev/mtk_disp_mgr, 0x40444fe4)`, mode 0x04 → white, black,
geometry pattern (all 4 borders) and grey steps shown correctly (certain, the owner). Interface: `docs/eink-driver.md`.
Image (0,0) = physical top-right (buttons at the bottom); image x runs down, y right→left.
File transfer: `tools/b6sh.py --push` (raw, ~0.5 s for 660 KB).
Display service `einkd` (2026-12-06): shared canvas + socket, Bigme presets as profiles, automatic GC16 clean;
verified on the panel. All Bigme modes mapped and compared (`docs/eink-driver.md`); Regal works with the device's
own `eink_key` copied to `/vendor/system/` in RAM. Hyper (0xb7) is rejected by this kernel.
Text terminal `einkterm` on einkd: shell output readable on the panel (67×45 at 16×32 px); input via FIFO so far.
**Boot image with e-ink console (2026-12-06, flashed to boot_b):** init starts einkd, einkterm (header, init
messages, then a shell) and `b6keys`. Panel showed the expected boot screen (owner). Rescue key verified: holding
power ~3 s → LK fastboot (`0e8d:201c`); the panel keeps the last image. The 90 s reboot-to-fastboot fallback now
only runs if einkd does not start. Serial shell: init sets `stty cols 250 rows 50` (fixes garbled long/early
command lines; verified by hand, in the next image build).
`userdata` split 2026-12-06: p47 userdata 15 GiB, new p50 `linux` 31 GiB (`docs/partitions.md`); Android reset once and boots.
Alpine edge boots from p50 `linux` (`docs/rootfs.md`): e-ink console, USB serial shell, slot marking verified after a reboot from Alpine. USB network via SLIP over a 2nd ACM port (`tools/b6net.py`): internet, `apk`, SSH (dropbear) on the device. Power: frontlight (`b6light`), battery percentage (MediaTek `fuelgauged` in a chroot), deep sleep verified (display blanked first; power key wakes; 26 MHz clock off; panel works after resume). Sleep/wake on a short power-key press (`b6-suspend` + `b6-power-key`, `/etc/b6-power.conf`): sleep, wake, frontlight restore, stay awake on USB verified 2026-12-06; wake by plugging USB in verified 2026-12-07 (awake 4 s after plug-in; unwanted RTC/gauge wakes go back to sleep). Open: cover (hall) wake, sleep current.
Slot B fell back to A after its retry counter ran out → `b6slot mark` in init: flashed to boot_b and verified 2026-12-06 (B: successful, tries 1).
On-screen keyboard `einkkbd` + soft keys: typing on the device works (tested by pushing to RAM; in the next image build).

## Next steps, in order

0. **New full backup:** done 2026-12-06 (`dumps/2026-12-06/full/`, verified against GPT) — the owner copies it to the NAS.
   `seccfg` now reads as *locked* (was unlocked in March) → clarify before step 1 (`docs/partitions.md`). Restore-path test done 2026-12-06: `mtk w boot_b` + read-back identical (`docs/safety.md`).
   Disable automatic system updates on the device (an OTA rewrites the inactive slot).
1. ~~Read-only device check~~ done 2026-12-06 (`docs/bootloader.md`, slot A, locked, green, veritymode eio).
   Was: **Read-only device check:** boot with Vol-Down held, then `tools/device_check.sh` (fastboot getvar all, product,
   slots, unlock state) → record results in `docs/bootloader.md`.
2. **Boot-loop log:** after a failed loop, boot via Vol-Down → `adb reboot bootloader`
   → `fastboot oem dump_pllk_log > work/pllk.log`. Analyse, update `docs/bootloader.md`.
3. **First boot:** `initramfs/build.sh dumps/2026-12-06/full/boot_a.bin` → flash to `boot_b`, slot B active
   (`fastboot boot` is broken; ping test passed).
   Follow `docs/first-boot.md`. Collect `dmesg`, `/proc/fb`, `/sys/class/graphics`,
   `/sys/kernel/debug/eink_debug`, `/sys/class/leds`, `/sys/class/udc`, `/tmp/pstore-prev`
   into `work/device/` and summarise in docs.
4. ~~**E-ink userspace API:**~~ done 2026-12-06 (above). Was: disassemble `libminiui.so` (fb0 path) and `hwcomposer.mt6765.so`
   (frame config) from `work/super/vendor` → `eink_update_config` struct + ioctl numbers.
   Then a small static test program that draws a pattern and triggers a GC16 update.
5. ~~Rootfs~~ done: Alpine edge with OpenRC on p50 (`docs/rootfs.md`).
7. **User environment** (decided 2026-12-06): KOReader as the reader app, plus a launcher and basic apps
   (settings, file manager, SSH access, …). Several apps take part in sleep → move the sleep policy to
   **elogind** (HandlePowerKey/HandleLidSwitch, PrepareForSleep + delay inhibitors for sleep screens),
   with `b6-suspend pre|post` as its system-sleep hook; needs **eudev instead of mdevd**. Keep
   `b6-power-key` until then. Open: hall sensor event type (SW_LID?).
   KOReader analysis 2026-12-07 (`docs/user-environment.md`): pure-Lua port on Alpine's package is feasible;
   einkd should become a display server (surfaces, input routing, status bar). A prepare-for-sleep message in
   its protocol may replace elogind: decide with the protocol design.
   **Decided 2026-12-07:** einkd display server with its own protocol (PREPARE_SLEEP replaces the elogind
   plan; mdevd stays), LVGL for system apps, browser later as one einkd client via a nested compositor.
   **Step 1 done (2026-12-07):** einkd v2 (protocol, surfaces, composition, input routing, sleep
   handshake), einkctl, einkterm with built-in keyboard; host self-tests pass; verified on the panel.
   **WiFi works (2026-12-07):** service `b6-wifi` at boot, WPA2 + DHCP, IPv4/IPv6, 30 Mbit/s
   (`docs/rootfs.md` "WiFi"). WiFi is off during sleep and reconnects on wake (verified);
   fixed MAC.
   **KOReader port (2026-12-07, step 2):** Lua port written (`koreader/`, `b6-koreader`, service
   `koreader`); verified under qemu against a host einkd (file manager, open a book by tap, sleep screen +
   SLEEP_READY, resume). Alpine's `koreader` package dies with SIGILL on the Cortex-A53 (ARMv8.1 LSE
   atomics, built with `-march=native`); our rebuild `koreader@b6` (`koreader/build-apk.sh`) runs: file
   browser and opening a book verified on the panel 2026-12-07 (`docs/user-environment.md` "KOReader port").
   **LVGL status bar + launcher (2026-12-07, step 3)** and **refresh-mode overlay with per-app profiles**
   (KOReader: per book + by file type): verified on the panel 2026-12-07 (text readable, overlay opens on a
   bar tap, mode change = GC16 + redraw in the new mode at once; `docs/user-environment.md` "LVGL apps",
   "Refresh modes"). Open: ghosting of Video (A2) vs Default (DU) with moving content; edge-swipe and
   per-book restore not explicitly confirmed. **Eink Center plan** (2026-12-07): `docs/eink-center.md`
   (per-app policies, Custom preset, contrast etc.; open questions for the owner there). Step 1 (policy model,
   `einkctl app-policy`) done 2026-12-07; step 2 (scroll in A2 for all presets, every-N clean) done, scrolling
   verified on the panel (about Android speed). Step 3 (overlay settings rows) verified on the panel.
   Step 4a: the driver's contrast/brightness only work on RGB layers (einkd sends Y8); step 4b (table in
   einkd, overlay rows Contrast/Brightness/Dark level/Bleach) verified on the panel; the setting rows moved
   to an "Advanced" sub page of the overlay (verified on the panel). Step 5: text enhance (einkd) and
   anti-flicker (driver debugfs switch) verified on the panel; anti-alias has no driver effect (not built).
   Cleaning changed to Bigme's (driver `clean_a2` instead of einkd's delayed GC16; refresh-every counted as
   Bigme), verified on the panel (no redraws after taps; ghosting unchanged). Next: step 6 (KOReader menu).
   Overlay opens and switches pages with GC16 (verified on the panel 2026-12-07); the owner: display behaviour
   "as good as it gets" for now.
   **Next Android boot (slot A), record for comparison** (decided 2026-12-07): KOReader page turns and its
   menus, and the Eink Center dialog over a Comic/Magazine app (auto clean off; not in any log yet). `adb logcat`
   without root shows the hwcomposer commits (mode, area, clean), enough for most of it; root (owner: allowed if
   necessary) only for driver debugfs/screen reads. Gap: rooting means a patched boot image, and slot A must not
   be flashed (CLAUDE.md) → decide the way first (e.g. a patched image in `boot_b`, Android booted from B).
   **Image rebuild 2026-12-07:** `rootfs/build.sh` failed with apk-tools 3 (tagged `@b6` repositories);
   fixed, the image (`work/alpine-rootfs.img`) now matches the device's programs, configs and KOReader
   port (checked file by file; WiFi credentials are not in it by design). Not flashed: the device is current.
   **Soft keys configurable** (2026-12-07, `docs/user-environment.md` "Soft keys"): verified on the panel;
   the keys page moves to the Settings app later. Eink Center step 6 (KOReader menu "Custom settings")
   verified on the panel: the Eink Center plan is done (Android comparison at the next Android boot).
   **Settings app**: plan decided 2026-12-07 (`docs/settings-app.md`, 7 steps); step 1 (skeleton + Info) verified on the panel;
   step 2 (Display, Soft keys moved from the overlay) verified; step 3 (frontlight in "Display and light", quick panel
   in the overlay, KOReader follows the system light level) verified; brighter per-channel mapping verified; step 4
   (WiFi page, on-screen keyboard) verified; step 5 (Sleep and power: battery history and graph, auto
   sleep after 10 min, USB to a computer vs wall charger) verified on the panel, auto sleep fired on its own. Step 6 (Date and time: NTP over WiFi, time zone,
   12/24 h, set by hand) verified on the panel. einkd: merged GC16 updates and the focus refresh waiting
   for a new app's first frame fixed black flashes and stretched ghosts (docs/eink-driver.md). Step 7
   (power menu: 1.5 s menu, 8 s fastboot, b6-power, b6slot set-active) verified for menu, Reboot,
   Shutdown and Fastboot (2026-12-07: LK fastboot, slot B kept); Reboot to Android verified 2026-12-07 (Android from slot A; `adb reboot` boots A again, the way back
   `adb reboot bootloader`, `fastboot set_active b`, `fastboot reboot` worked; LK's `getvar current-slot` still
   says `a` until the reboot). Frontlight restored at boot.
   Shutdown image (default + chosen in KOReader) verified 2026-12-07; KOReader following the time zone: built, device test open. Status bar: USB icon = USB logo, shown only with cable
   power (the UDC state stays "configured" after unplugging). System app redesign (PocketBook Line style, `docs/ui-design.md`): mockups approved 2026-12-07,
   verified on the panel 2026-12-07 (owner: "everything else looks good"; Info page network row now
   lists only interfaces with an IPv4 address); last-book card and "Continue reading" verified.
   Light presets (Day, Evening, Night, Custom; Bigme's curve up to 210): built and deployed 2026-12-08, panel
   check open.
6. Parallel, low priority: mainline headless boot (see `docs/porting-options.md`).
7. Later (the owner 2026-12-08: keep noted): GPU. Mainline has no GE8320 support (`docs/eink-engine.md` "GPU");
   the third-party open-source PowerVR Vulkan driver `img-pvr` (Mesa-based, tested on a GE8320 in a MediaTek
   phone) runs on the vendor DDK 1.11 kernel driver, the kind the stock 4.19 kernel has: a possible GPU path for
   V1 (check the stock driver's DDK version first). Also watch Imagination's upstream 8XE (GE8300, R-Car D3)
   work for mainline.

## Main root file system reported errors (found 2026-12-22, closed 2026-12-26)

Replaced by the fresh install of 2026-12-26: `e2fsck -fn` clean afterwards. Before the format p50 was read completely without
an I/O error and the eMMC reports life time 0x01/0x01, so the storage itself is good. Notes from before:

Decision (the owner 2026-12-22): no `e2fsck` now; the storage is set up from scratch once at the end of the
project, which replaces this file system.

`/dev/mmcblk0p50` (ext4, main root): state "clean with errors", error count 530, first error 2026-12-13 20:17
(the day of the GPT regrow / fresh install; `ext4_validate_inode_bitmap`), and at every boot
`ext4_validate_block_bitmap: bg 81: bad block bitmap checksum` (same on 7.3.8 and 7.4: not from the kernel
update). No fsck has run since the format (the init has no e2fsck). Certain: the errors are recorded in the
superblock. Guess: left from the resize/install of 2026-12-13, limited to group 81. Needed: `e2fsck -f` on the
unmounted partition from the rescue root; not done without the owner's approval (it changes the file system that
holds the books and settings).

## Open questions for the owner

- UART test pads: **answered 2026-12-12: no.** the owner will not open the device (no known teardown, risk of
  damage, poor vendor support). All mainline work continues without a serial console: ramoops/pstore, LK's
  expdb log store, USB serial shell, watchdog + `para` recovery.
- Bootloader was relocked by the owner after unrooting (answered); loop persists while locked. Unlocked again 2026-12-06 via `fastboot flashing unlock`.
- Android was factory-reset 2026-12-06 (SystemUI crash loop); `veritymode=eio` then — cleared by the loop fix (now `enforcing`).
- Were the OTAs installed after the March dump and before unlocking, or after? (Relates the loop to a build.)
- Is restoring via mtkclient (BROM) confirmed working? Needed before any flash.
  (Dumps were taken with mtkclient; SBC/SLA/DAA off — answered 2026-12-06.)

## Local file layout expected by tools and docs

```
dumps/          raw partition dump (boot_a.bin, lk_a.bin, super.bin, …)   gitignored
work/super/     tools/collect_vendor.sh output (vendor, system_ext trees)   gitignored
work/           build output, device logs                                  gitignored
```
