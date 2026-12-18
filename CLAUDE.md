# CLAUDE.md

Context for Claude Code sessions in this repo. The session runs on Niklas's
Arch laptop with the Bigme B6 connected over USB.

## Project

Run a native Linux userland on a Bigme B6 e-ink reader (MT6765, Android 14,
stock kernel 4.19.191 with built-in e-ink driver). Current plan: stock kernel +
DTB with our own initramfs/rootfs; mainline only as a later, parallel effort.

**Start here:** `docs/STATUS.md` (verified / unverified / next steps / open questions).
Then the doc for the step you work on.

## Owner preferences

- Ask clarifying questions before large changes; efficient answers, no filler, no colloquial language.
- State confidence (certain / strong evidence / guess) for hardware claims.
- Point out gaps in assumptions.

## Working with the device

- Device states: Android (`adb`, **not rooted**), fastboot (LK), BROM (mtkclient).
- Boot loop (fixed 2026-12-06): caused by LK's persistent dm-verity state in `seccfg`, re-armed by every
  watchdog reset. If the device loops again (e.g. after a hanging test kernel): write `01 00 00 00` to
  `para`+0x1000 (`docs/boot-flow.md`). Workaround until then: hold the right-most soft key at power-on.
  (`docs/bootloader.md`). For steps that need button presses, tell Niklas what to press
  and wait for confirmation before continuing.
- **One root since 2026-12-13** (`docs/debian.md` "One root"): both kernel slots (`boot_a`, `boot_b`) carry the
  mainline kernel; the main root is Debian on p50 `linux` (45 GiB, grown over `userdata`, now a 64 MiB stub);
  the rescue root (same Debian, hostname `b6-rescue`) on p42 `super`. V1 (stock kernel + Alpine) is retired;
  backups in `work/backup/` (p50 V1 root, old p42), stock boot images in `dumps/`. Emergency path: BROM/mtkclient.
  Kernel updates from the running Debian: `b6-kernel install IMAGE` (other slot, 3-try trial, falls back);
  `b6-boot-ok` marks a good boot. `fastboot boot` (RAM boot) does not work on this LK.
- Every command that changes device state (flash, set-active, oem, reboot, mtk) needs
  explicit approval; `.claude/settings.json` enforces ask/deny rules. Do not work around them.
- Never write: preloader, lk, seccfg, nv*, proinfo, otp, protect*; never `flashing lock`
  or `oem key` (see `docs/safety.md`).
- Never drive the EPD PMIC (TPS65185, I²C 0x68) or panel timing directly from userspace;
  use only the stock driver's interfaces. Wrong voltages can damage the panel.
- Save every device log to `work/device/` (gitignored) and record findings in the
  matching doc with source and confidence.

## Rules

- Never commit raw dumps, extracted images, device logs with identifiers, `hwparam.json`,
  NV/identity partitions, `eink_key`, waveform data. Raw data lives in `dumps/` and `work/` (gitignored).
- `analysis/` holds only derived, non-sensitive text (config, DTS, strings).
- Tools: Python stdlib where possible; every tool gets a self-test in `tools/tests/`.
- Update `docs/STATUS.md` when a step is verified or the plan changes.
- Commits end with the Co-Authored-By trailer; push only when Niklas asks.

## Host requirements (Arch)

`android-tools` (adb, fastboot), `python`, `curl`, `xz`, `binutils` (ar), `picocom`,
`erofs-utils`, `e2fsprogs`, `qemu-user-static`, `qemu-user-static-binfmt` (rootfs build), `apk-tools` only for Alpine root builds (removed 2026-12-12; the Debian build needs no apt/dpkg: `tools/debian_toolroot.py`); optional `mtkclient`, `aarch64-linux-gnu-binutils` / `radare2` / Ghidra for disassembly.

## Tools

- `tools/device_check.sh` — read-only inventory via adb or fastboot → `work/device/`.
- `tools/bootimg_extract.py` — unpack boot (header v0–v2) or dtbo images; writes Image, ramdisk, DTB/DTS, kernel config.
- `tools/lpextract.py` — extract logical partitions from raw `super.bin`.
- `tools/collect_vendor.sh super.bin [slot]` — extract vendor/system_ext (`EXTRA_PARTS="system product"` for more), unpack, list e-ink related files.
- `tools/repack_boot.py` — repack a v0–v2 boot image from a template; no-op repack reproduces stock `boot_a` byte-for-byte.
- `tools/mkcpio.py` — build a newc initramfs without root (device nodes via `--dev`).
- `initramfs/build.sh dumps/2026-12-06/full/boot_a.bin` — test image with AVB footer (`INIT=init-ping` for the ping image); flash to `boot_b` (`docs/first-boot.md`).
- `tools/b6sh.py /dev/ttyACMx 'cmd'` — run a command on our Linux over the USB serial shell.
- `tools/logstore_extract.py expdb.bin outdir` — split the pl/LK log store in `expdb` into per-boot logs.
- `tools/gpt_split.py` — shrink a GPT partition and add one behind it (used for the `userdata`/`linux` split).
- `rootfs/build.sh` — Alpine root filesystem image for p50 `linux` (`docs/rootfs.md`).
- `rootfs/android-chroot.sh` — Android chroot from `work/super`: `fuelgauged` (battery %), connsys/WiFi daemons + modules + firmware, property shim `rootfs/android/b6prop.c`; built into the image.
- `tools/awf_dump.py waveform.bin` — decode the e-ink waveform (header, temperature ranges, mode blocks, `--seq` for one transition; key for OTA files via `--key-file work/re/wf_key`).
- `kmod/build.sh` — build own kernel modules for the stock kernel (`kmod/b6trace`: read-only e-ink driver trace); `tools/ksymvers.py` (export CRCs from the Image), `tools/ko_layout.py` (struct module check), `tools/b6trace_check.py` (frames vs. spec), `tools/eink_frames.py` (reference frame generator; `verify` against a capture; `--dither3` = stock DU/A2 dither). See `docs/porting-options.md` "Trace module"; `kmod/b6regdump`: read-only display register snapshot during a frame (`tools/tests/test_b6regdump.py`).
- `mainline/build.sh` — Linux 7.x test image for slot A (own MT6765/B6 DTS, LK stubs, test init: ramoops report + USB serial shell); trial boot with `b6slot set-active -t 1 _a` (`docs/mainline.md`); `B6_EXTRA_CONFIG=FILE` appends a config fragment for one-off debug builds (e.g. `CONFIG_FTRACE=y` for musb/gadget trace events); patches must not share context with later patches on the same file (`tools/tests/test_mainline_patches.py`). `tools/avb_footer.sh` signs boot images with the test key; `tools/hostbin/bc` replaces the missing `bc` in kernel builds.
- `tools/lk_vcom_patch.py check|patch|unpatch IMAGE [OUT]` — LK patch that stops the per-boot TPS65185 VCOM EEPROM programming (applied to both slots 2026-12-08; `docs/bootloader.md`).
- `mainline/drivers/b6-epd-pmic.c` — own TPS65185 driver (stock power sequence, window cap, panic/reboot notifiers; rails-on interface only with `CONFIG_B6_EPD_PMIC_POWER`); static test `tools/tests/test_b6_epd_pmic.py`. `initramfs/b6kms.c` (scanout test, refuses drive data), `initramfs/b6empty.c` (M4-3c empty update: rails on with drive-0 frames only), `initramfs/b6du.c` (M4-4 DU square, only generator frames and stock DU sequences), `initramfs/b6play.c` (M4-5 full-screen INIT/GC16 player, frames from `eink_frames.py raw`), `initramfs/b6peek.c` (guarded register reads; `musb_ep` = musb endpoint CSRs, FIFO data registers excluded; `u2phy` = USB2 T-PHY port bank 0x11cc0800).
- `mainline/drivers/mtk_eink.c` + `mainline/patches/0015-drm-mediatek-eink-crtc.patch` — E2 e-ink engine as the KMS driver of CRTC 0: plane (R8/XRGB8888, damage clips, properties `eink waveform` (auto, gc16, du, init, gl16, glr16, a2) / `eink full refresh`), logical mode from `mainline/drivers/panel-b6-eink.c`, hardware timing via `mode_fixup`, frames generated in the kernel, power through `b6-epd-pmic`'s in-kernel interface (`mainline/drivers/b6-eink.h`) or a stub without `CONFIG_B6_EPD_PMIC_POWER` (E2a); debugfs `b6eink/` (last, state, hash, pause = scanout pause depth / deep_rails, fault in fault builds); scanout pauses 1 s after the last update (`docs/power-mainline.md`). `initramfs/b6e2.c` = atomic KMS test client with its own engine model (`run`: E2a script, stub builds; `steps`: E2b rails-on steps, one process, waits for `/tmp/b6e2.go` between steps); tests `tools/tests/test_mtk_eink.py` (static), `tools/tests/test_b6e2.py` (model vs Python rules + reference generator). einkd's KMS backend for this driver: `einkd/einkd_kms.h` (SIGUSR1 = panel image to `/run/einkd/screen.pgm` (`EINKD_SHOT`); selected automatically when the e-ink plane exists; soft keys arrive as touches below the display on mainline; DU/A2 updates get the stock dither type 3 in einkd).
- `mainline/eink/` — portable e-ink engine core (waveform parser, mode map, index/last, frame generator) for the kernel driver; host harness `eink_host.c` (`EINK_FAST=1`: row fast path), test `tools/tests/test_eink_core.py` (`B6_WAVEFORM=dumps/waveform.bin` adds a real-file check); `eink_bench.c` = generation benchmark (static aarch64 build, runs read-only on the device).
- `mainline/drivers/mt6357-fg.c` — own MT6357 coulomb-counter fuel gauge (power_supply "battery"), battery data from `mainline/dts/b6-battery.dtsi` (generated by `tools/b6_battery_dt.py analysis/boot_a-dtb.dts` from the stock profile); test `tools/tests/test_mt6357_fg.py`; `docs/battery-gauge.md`.
- `kmod/b6wmttrace` — read-only trace of the stock CONNSYS/WMT bring-up on V1 (BTIF TX/RX, PMIC/regulator/clock calls with WMT callers; debugfs `b6wmttrace/`); `tools/wmt_decode.py` decodes its events into WMT packets (`docs/wifi-mainline.md` W2). The stock `wmt_drv` cannot be unloaded (hangs): cold-start captures need a V1 boot with the WiFi service held back.
- `mainline/drivers/b6-consys.c` — CONNSYS (WiFi/BT) power control on mainline, steps W1/W3a/W3b (debugfs `b6consys/power`: 1 = chip ID, 2 = + ROM patches into the reserved shared memory and MCU boot, 3 = + BTIF/STP/WMT bring-up incl. RF calibration, result in `b6consys/wmt`; rfkill switch `b6-consys-wifi` (type wlan, blocked at boot: unblock = CONNSYS + mt76, block = off; debugfs `b6consys/wifi` 1/0 does the same synchronously), used by `rootfs/overlay/usr/local/sbin/b6-wifi` on the mainline root (it also unblocks mt76's `phyN` switch); b6-consys switches WiFi off before system sleep and on after it (only other CONNSYS users refuse the sleep); `b6-wifi country [XX|auto]` = WiFi country backend (`/etc/b6-wifi.conf`, needs `wireless-regdb` with the upstream-signed alternative `regulatory.db-upstream`: the kernel rejects Debian's signature; minstrel `rc_stats` only in a debug build with `CONFIG_CFG80211_DEBUGFS` + `CONFIG_MAC80211_DEBUGFS` via `B6_EXTRA_CONFIG`); firmware in `/lib/firmware` of the mainline root); CONN power domain (patch 0017), TOPRGU reset (0018), CONNSYS LDOs in the DT; test `tools/tests/test_b6_consys.py`.
- `kmod/b6wlantrace` — read-only trace of the stock gen4m WiFi commands on V1 (kprobes on wlanSendSetQueryCmd/ExtCmd and kalEnqueueCommand; key material blanked; debugfs `b6wlantrace/`); `tools/gen4m_cmd_decode.py TRACE [--all] [--mask-mac]` decodes BSS_ACTIVATE, SET_BSS_INFO, UPDATE_STA_RECORD, CH_PRIVILEGE. Tests `tools/tests/test_b6wlantrace.py`, `test_gen4m_cmd_decode.py`.
- `kmod/b6wlanregs` — read-only snapshot of the WiFi MAC queue registers on V1 (PLE, ARB, DMASHDL, PSE, AGG, TMAC, WTBL-on, LMAC CFG, RMAC, WF DMA; never the WTBL entries: keys), taken in gen4m's TX path with driver own held; test `tools/tests/test_b6wlanregs.py`. b6-consys debugfs `peek` (write "ADDR WORDS", read binary): MCU-side reads over WMT REG_READ.
- `tools/vendor_src.sh` — fetch MediaTek's connectivity sources (Motorola GPL repos) at the commits matching the B6's stock modules into `work/src/moto/{gen4m,common,bt-mt66xx}-b6`; `tools/src_fingerprint.py MODULE.ko GIT_DIR` finds the source commit of a binary module (`__FILE__:__LINE__` markers or log strings; tests `test_src_fingerprint.py`, `test_vendor_src.py`). See `docs/vendor-sources.md`.
- `tools/b6_drainlog.sh` — battery discharge log on the device (synced per minute, power-off at 3.40 V); test `tools/tests/test_b6_drainlog.py`.
- `mainline/drivers/b6-pm.c` — power bring-up on mainline (debugfs `b6pm/`: `spm` = SPM firmware status / SPMFW index by SMC, allowlisted; `clkoff` = switch off unused PLLs MFGPLL/MMPLL; `mcdi` = SSPM MCDI mailbox, "ready"; `dvfsrc` = stock dvfsrc ATF sequence, "start" starts the SPM firmware (after `spm` "spmfw 1"); always on: CPU hotplug power-down SMCs, without them CPU_ON after CPU_OFF hangs; `suspend` = SPM system suspend registered as "deep" (opt-in through `/sys/power/mem_sleep`; settings `timer SEC`, `wdt keep|stop` (keep = watchdog on during the sleep, trials < 31 s), `gic stock|off`, `pins park|keep` (I2C0/1 pins 81–84 low during the sleep, as stock); read = IPI acks, SPM wake status, pending interrupts)); `kmod/b6spmtrace` — read-only V1 trace of the stock SPM suspend (kprobes: SSPM SPM_SUSPEND IPI, idle-state calls, TOPRGU snapshots; never probe `__arm_smccc_smc` on 4.19); test `tools/tests/test_b6spmtrace.py`; patch 0021; test `tools/tests/test_b6_pm.py` (checks the DVFSRC table against `work/boot/Image` when present); `docs/power-mainline.md`. `initramfs/b6peek.c` also reads iocfg (pin pad config 0x10002000-0x10002dff), topckgen, infracfg_ao, apmixedsys, mcucfg, chn0/chn1_emi, sspm_mbox3, dvfsrc and the ATF log buffer (0xbff30000, 256 KiB). `kmod/b6mcdi` — read-only V1 snapshot of the MCDI mailbox, SPM, MCUCFG, DVFSRC registers and SSPM mailboxes 0/2 (debugfs `b6mcdi/snap`, `stat`); test `tools/tests/test_b6mcdi.py`. Mainline root service `b6-pm` (`rootfs/overlay/usr/local/sbin/b6-pm up|idle on|off|cluster on|off|status`, boot runlevel): b6-pm setup, system sleep `deep` (SPM suspend, `SLEEP=deep|s2idle` in `/etc/b6-pm.conf`), then the core-off and cluster-off idle states (disabled at boot by patch 0022; b6-pm pauses cpuidle during CPU bring-up); test `tools/tests/test_b6_pm_service.py`. V1's ATF log: `/proc/atf_log/atf_raw_buf` (do not `cat` `/proc/atf_log/atf_log`: it blocks).
- `mainline/drivers/b6-cpufreq.c` — CPU DVFS on mainline as the stock "hybrid" cpufreq: OPP table (stock signoff table of this bin) into CSRAM 0x110c00, SSPM IPI (mailbox 0, pin CPU_DVFS) INIT_PTBL/INIT/CLUSTER_ON_OFF, OPP requests in CSRAM; the SSPM switches PLLs and VPROC. Patch 0023, DT `sspm-dvfs@110c00`; debugfs `b6cpufreq/` (`start` "start TOP", `state`, `csram`); started by `b6-pm up` (`CPUFREQ`, `CPUFREQ_TOP` in `/etc/b6-pm.conf`); test `tools/tests/test_b6_cpufreq.py` (table checked against `work/boot/Image` when present).
- Thermal on mainline: patch 0024 (`auxadc_thermal` MT6765 entry, stock formula), `mainline/drivers/b6-devinfo.c` + patch 0025 (LK's eFuse copy `/chosen/atag,devinfo` as read-only nvmem; the eFuse block reads zeros from Linux), DT `cpu-thermal` zone (85 °C passive, 117 °C critical, cpufreq cooling); test `tools/tests/test_b6_thermal.py`. Throttle check without heat: `echo 90000 > /sys/class/thermal/thermal_zone1/emul_temp` (never ≥ 117000: power-off), `echo 0` to end. `b6peek` also reads `thermal` (0x1100b000) and `auxadc`.
- Cover (hall) sensor on mainline: gpio-keys `cover-switch` (GPIO5, SW_LID, wake on opening) in the DT; test `tools/tests/test_b6_cover.py`. Wake settings in `/etc/b6-power.conf`: `USB_WAKE` (plug-in ends a sleep; MT6371 `wakeup-source`), `COVER_WAKE`; `b6-suspend` switches the kernel wake sources (`power/wakeup`) to match (test `tools/tests/test_b6suspend.py`).
- `rootfs/overlay/etc/init.d/b6-usb` — USB gadget (2 × ACM + MTP via umtprd); on mainline it adds MTP to the init's bound gadget; USB cable detection: the MT6371 charger sets the musb role (patches 0027/0028, `CONFIG_USB_MUSB_DUAL_ROLE`, DT `usb-role-switch`); MTP on mainline needs patch 0026 (musb kept flushing early OUT packets; test `tools/tests/test_musb_rx_patch.py`); USB across SPM sleep: patch 0029 (glue PM ops: L1 interrupt mask + PHY after the wake; test `tools/tests/test_musb_resume_patch.py`) and umtprd `rootfs/umtp/endpoint-shutdown.patch` (EINTR from the freezer no longer unbinds the gadget); test `tools/tests/test_b6_usb.py`. Never `strace` umtprd (kills its FunctionFS I/O thread); use ftrace. `rc-service b6-usb stop` also stops b6net/dropbear: use `restart`.
- `tools/b6_eem_table.py CAPTURE... [-o OUT]` — per-chip CPU voltage table from V1 `/proc/eem/EEM_DET_{L,2L}/eem_status` captures (per-OPP max, VPROC steps) for `/etc/b6-cpufreq-volt` on the mainline root (per-chip data, keep out of git; copy in `work/device/b6-cpufreq-volt`); `b6-pm` loads it plus `CPUFREQ_VOLT_MARGIN` into `b6cpufreq/volt` before the start; test `tools/tests/test_b6_eem_table.py`.
- eMMC on mainline: HS400 (DT `&mmc0`, pio register order in `mainline/dts/mt6765.dtsi`); test `tools/tests/test_b6_emmc.py` (`docs/mainline.md` eMMC).
- `tools/eink_stock.py tables DUMP --wf FILE --key-file K` — reference model of the stock mode pipeline (table builders: A2/DU auto clean 5 + 4 bit, DU3, GLX16; byte-exact vs the driver); `kmod/b6wftab` (read-only dump of the driver's waveform tables via its getters, debugfs `b6wftab/tables`), `kmod/b6pathtrace` (read-only kprobe call-order trace of 125 e-ink driver functions, debugfs `b6pathtrace/log`, `reset`); per-pixel paths `hd_index` + `dither4` (HD), `xrapid4` (Video), `du_slow5` (Default); `eink_stock.py verify` (b6trace capture vs model), `snapcheck` (b6idxsnap replay); `kmod/b6idxsnap` (read-only kretprobe on `sw_calc_index`: per pass index, last, new image, clean state; debugfs `b6idxsnap/ctl` arm N / disarm / clear, `snaps`); `mainline/eink/eink_stock.c` = the same Video/Default passes in C for the kernel; `tools/b6_dither2.py extract IMAGE -o OUT` (dither type 2 map from the stock Image → firmware `b6/dither2.bin`, added by `mainline/build.sh`; test `test_b6_dither2.py`); `tools/bigme_image.py` (model of Bigme's SurfaceFlinger contrast/brightness/colour-enhance shader, colour table `g_c001` from work/super, installed to `/usr/share/b6/g_c001` by `debian/build.sh`; einkd keys `contrast`, `brightness`, `color_enhance`, `dither`; checked in `test_einkd.py`); tests `test_eink_stock.py`, `test_eink_stock_c.py` (`B6_IDXSNAP=DIR B6_WFTAB=tables.bin` adds the stock replay), `test_b6wftab.py`, `test_b6pathtrace.py`, `test_b6idxsnap.py`. Spec: `docs/eink-driver.md` "Stock mode pipeline".
- `tools/b6_logo.py list|build LOGO.bin --debian SVG -o OUT` — boot logo (`logo` partition container; Bigme wordmark + Debian logo; no progress bar: tried and dropped); outputs in `work/logo/` (Bigme artwork: never in git); `logo` is write-protected by LK before the kernel: flash with `tools/b6_fastboot.py` + `fastboot flash logo` (`docs/bootloader.md` "Boot logo"); test `tools/tests/test_b6_logo.py`.
- `tools/b6_fastboot.py [SECONDS]` — LK fastboot through the preloader tool handshake (start it, then reboot the device; `reboot bootloader` does not reach fastboot on mainline); host needs uaccess for vendor 0e8d (`docs/bootloader.md` "Fastboot from mainline"); test `tools/tests/test_b6_fastboot.py`.
- `tools/kernel_vcom_patch.py check|patch|unpatch IN [OUT]` — same fix for the stock kernel (PROG at the first e-ink update of every boot); applied by `initramfs/build.sh`.
- `initramfs/b6vcomread.c` — one-time stored-VCOM read (WAKEUP toggle, reads only; run 2026-12-08, not in any image; do not rerun without Niklas's approval).
- `tools/debian_toolroot.py build|run` — amd64 Debian trixie tool root (`work/debian/toolroot`: mmdebstrap, apt, dpkg, arch-test) from verified Debian packages, run in a user namespace (subuid range); the host needs no apt/dpkg/AUR (`docs/debian.md`); test `tools/tests/test_debian_toolroot.py`.
- `debian/build.sh [OUT]` — Debian trixie root (systemd) for mainline → `work/debian/b6-debian.tar`; `debian/install.sh main|rescue --erase [HOST]` formats p50 (main) or p42 (rescue) from the running Debian and installs a fresh root (only the device-local files copied, on the device); the mainline init boots the main root (`linux`) and the rescue root (`super`) after 2 unsuccessful boots (`/b6boot.count`, cleared by `b6-boot-ok`) or with `b6-rescue once`; `b6-rescue main` (on the rescue root) returns; `b6-kernel status|install|both` = kernel A/B slots; `tools/gpt_split.py regrow` = the 2026-12-13 GPT change; units in `debian/overlay` (incl. `b6-watchdog`: systemd takes the watchdog from the init's pinger); `debian/firmware-deb.sh` = package `b6-connsys-firmware` from `work/super/vendor` (stays in work/); `debian/koreader-deb.sh` = KOReader's official arm64 .deb (pinned SHA-256, ARMv8.0-checked) repacked without the desktop dependencies; KOReader runs as user `b6` (uid 1000, books in /home/b6/Books); test `tools/tests/test_debian_build.py`. Debian's hostname is `b6-debian`; it is the default mainline root (`/b6root` on p42). UI font: `sans-serif` via `debian/overlay/etc/fonts/conf.d/60-b6-ui.conf` (Amazon Ember if `work/fonts/amazon-ember` exists at build time: Dalton Maag EULA, local only, never in git; else Noto Sans).
- `qt/sdk.sh arm64|amd64` — Qt 6.8 SDK roots (Debian trixie, in the tool root) in `work/qt/sdk-*`; `qt/build.sh ARCH` builds `qt/` (CMake) → `work/qt/stage-ARCH`; `qt/qpa` = einkd Qt platform plugin (`QT_QPA_PLATFORM=einkd`, window properties `b6Role`, `b6Refresh`, `b6RefreshNext`, … in `qt/qpa/qeinkd.h`), `qt/einktest` = panel test app; `qt/system` = `b6-system` (resident system app as user b6, unit `b6-system`: status bar (event-driven: uevents, rtnetlink, udc POLLPRI, realtime timerfd), overlay with quick menu / advanced refresh / power menu / battery notices, battery power-off via `b6-power empty`; root actions only through `debian/overlay/etc/polkit-1/rules.d/50-b6.rules`; German in `qt/system/i18n`); einkd draws its own power menu when the overlay does not answer (`EINKD_FONT`, `EINKD_POWER_CMD`); system rotation (Q6): `einkctl rotate [portrait|left|right|upside-down]` (CTL_ROTATE, stored in einkd's policy file; new CONFIGURE + ORIENT to every surface; `EINKD_FL_ROTATES` = KOReader keeps a portrait surface and rotates itself), quick-menu Rotate toggle, test `test_rotation` in `test_einkd.py`; auto-rotate (Q7): SC7A20 accelerometer on mainline (`st_accel`, DT mount matrix, udev rule `60-b6-accel.rules` = 100 Hz), `qt/system/autorotate.*` (poll 0.5 s while on, 3 reads; quick-menu Auto-rotate toggle when a sensor exists, state `/var/lib/b6/auto-rotate`), test `tools/tests/test_b6_accel.py`; `qt/launcher` = `b6-launcher` (home screen as user b6, port of Niklas's inkpad-office launcher at 98c2509: widgets Continue reading / Clock / Weather, dock, All apps, on-device editing; apps from `/usr/share/b6/apps/*.app` with `symbol=` Material code points; own keyboard (B6Ui), no Qt Virtual Keyboard; test `tools/tests/test_qt_launcher.py`); `qt/common` = shared QML module `B6Ui` (Style, Icons, components, Keyboard, Frontlight singleton); `qt/settings` = `b6-settings` (Settings as user b6; root only through `b6-settings-helper` (socket `/run/b6-settings.sock`, group b6, allowlist: power/clock-format keys, wpa requests, WiFi country, apt) and polkit (timedated, localed, UI restarts); test `tools/tests/test_qt_settings.py`, harness `SETTINGS_PAGE`/`SETTINGS_SCRIPT`); `qt/fetch-icons.sh` = Material Symbols Rounded icon font (pinned) into `work/src/fonts/material`; tests `tools/tests/test_qt_build.py`, `test_qt_qpa.py`, `test_qt_system.py` (`docs/system-app.md`).
- `sudo tools/b6net.py` — host side of the USB network (SLIP over the 2nd ACM port, NAT, DNS); device 172.16.42.1.

Run all self-tests: `for t in tools/tests/test_*.py; do python3 $t; done`

## Docs

| File | Content |
|---|---|
| `docs/STATUS.md` | current state, next steps, open questions |
| `docs/hardware.md` | SoC, display pipeline, PMICs, I²C addresses, input |
| `docs/partitions.md` | every partition, sensitivity, super layout |
| `docs/eink-driver.md` | stock driver internals, waveform, key, userspace interface |
| `docs/boot-flow.md` | boot chain BROM → preloader → LK → kernel, where the loop happens |
| `docs/bootloader.md` | LK, AVB states, fastboot commands, boot-loop plan |
| `docs/first-boot.md` | test image procedure and failure table |
| `docs/rootfs.md` | Alpine root filesystem: boot handover, services, build |
| `docs/user-environment.md` | KOReader port, einkd as display server, status bar, apps (analysis, open decisions) |
| `docs/eink-center.md` | plan: Bigme Eink Center functions (per-app policies, image settings) |
| `docs/settings-app.md` | plan: Settings app, quick panel, power-key menu, auto sleep, NTP |
| `docs/mainline.md` | mainline kernel (path C): upstream state, LK requirements, milestones, trial-boot procedure |
| `docs/m4-display-safety.md` | mainline display: panel-safety review, requirements, M4 step plan |
| `docs/battery-gauge.md` | mainline battery gauge: MediaTek's tuning (study), own coulomb-counter driver |
| `docs/wifi-mainline.md` | mainline WiFi (MT6765 CONNSYS): feasibility study, routes, steps W1-W5 |
| `docs/power-mainline.md` | mainline power: base consumption, idle states, cpufreq, suspend (findings, stock sources) |
| `docs/vendor-sources.md` | MediaTek connectivity sources: which version the stock modules are, where to look |
| `docs/eink-engine.md` | plan: e-ink engine as a mainline kernel driver (KMS UAPI, scanout coupling, user space on top) |
| `docs/debian.md` | plan: Debian (systemd, trixie) root for the mainline kernel, steps D1–D5 |
| `docs/system-app.md` | design: resident Qt system app (status bar, quick menu, power menu), einkd Qt platform plugin, steps Q0–Q5 |
| `docs/porting-options.md` | approaches, kernel limits, mainline assessment and odds |
| `docs/safety.md` | rules that protect the device and the panel |
