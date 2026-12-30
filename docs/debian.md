# Debian root for the mainline kernel (plan, 2026-12-12)

## Decisions (owner, 2026-12-12)

| Item | Decision |
|---|---|
| Init | systemd (mainline 7.3 has everything it needs; the 4.19 stock kernel was the only reason against it) |
| Release | Debian 13 "trixie" (stable), backports where needed |
| Location now | beside the Alpine mainline root on p42 (`b6test`, 12 GiB ext4) until Debian matches it |
| Location later | kernel A/B slots + one large data partition shared by both (repartition; separate plan) |
| V1 | unchanged: stock kernel + Alpine root on p50 with the Android chroot (fallback) |
| Apps | rewritten (Qt 6 via an einkd platform plugin, `docs/user-environment.md`); the current LVGL apps are not ported |

## One root (2026-12-13)

Decisions (the owner 2026-12-13): kernels A/B, one main root, no more distribution changes; a broken root may be
reinstalled (data is synced elsewhere); fresh install, only the device-local files kept; p42 becomes a rescue root.

| Partition | Now | Use |
|---|---|---|
| `boot_a`, `boot_b` | mainline kernel (same image after an install) | A/B kernels; both verified 2026-12-13 (`boot_b` through the older `lk_b`) |
| p50 `linux` | ext4 `b6root`, 53.3 GiB (LBA 10207232–122005439; 45.3 GiB until 2026-12-26) | main root (Debian) |
| p47 `userdata` | 64 MiB stub, unused | kept so nothing LK might look for disappears (not verified that LK needs it) |
| p42 `super` | ext4 `b6rescue`, 4 GiB (12 GiB until 2026-12-26) | rescue root (same image, hostname `b6-rescue`, `/etc/b6-rescue`) |

- GPT change with `tools/gpt_split.py regrow` (userdata shrunk to 64 MiB, `linux` starts right behind it; backup GPT
  written first, then primary, each read back; old copies and the new ones in `work/gpt/2026-12-13/`). p42 cannot
  join: `vbmeta_b`, `vbmeta_system_b`, `vbmeta_vendor_b` and `vcom` lie between it and p47 (certain).
- Backups before the wipe: `work/backup/2026-12-13_p50_v1-alpine.tar.zst` (V1 root), `..._p42_b6main.tar.zst`
  (Alpine mainline root + old /debian), `zstd -t` ok.
- Init (`mainline/init-test.c`): main root = partition `linux`; boots counted in `/b6boot.count` there; at 2 boots
  without `b6-boot-ok`, with `/b6root.once` = `rescue` (`b6-rescue once`, consumed), or when the main root is
  missing, the rescue root on `super` (the legacy p42 layout still works there). `b6-rescue main` on the rescue
  root clears the counter. Verified 2026-12-13: main via A and B, rescue on request, rescue after 2 failed boots,
  back to main.
  Rescue root reinstalled 2026-12-19 with a fresh image (`debian/build.sh` 189 s, `debian/install.sh rescue
  --erase` 50 s over WiFi): booted once with `b6-rescue once` (hostname `b6-rescue`, root on p42, kernel #165,
  system "running", no failed unit, einkd/b6-suspend/Settings identical to the main root), back with
  `b6-rescue main`.
  Both roots reinstalled 2026-12-26 from the v1.0.0 packages (`B6_PKGDIR`): rescue first (from main), then main (from
  the rescue root), each booted and checked.
- `b6-boot-ok.service`: 30 s after the UI is up, if the display has shown at least one update, `b6slot mark` (LK stops counting the slot) and the counter removed.
- `b6-kernel install IMAGE` (from the running Debian): writes the slot not booted, reads it back, pre-arms `para`,
  checks `seccfg`, makes that slot active with **3** tries. After a mainline reboot LK finds no normal reboot
  reason in the RAM console (`exp_type 1`, "abnormal boot"), writes a crash dump to `expdb` and reboots once; that
  pass costs a try, so a 1-try trial from mainline never reached the kernel (LK log
  `work/device/2026-12-13_slotb/`; strong evidence). Open: write the normal reboot reason as the stock kernel does.
- `debian/install.sh main|rescue --erase`: formats the target from the running Debian (never the running or a
  mounted partition) and copies only the device-local files (SSH host keys, WiFi networks, WiFi MAC, per-chip CPU
  voltages, power/WiFi/pm settings).

## Small partitions moved, main root grown (2026-12-26)

The owner's decision: the rescue root keeps what it needs, the rest goes to the main root. Tool `tools/gpt_split.py`
(`relocate`, `growdown`); tables and copies list in `work/gpt/2026-12-26/`, logs `work/device/2026-12-26_gpt-*`.

| Partition | Start before | Start now |
|---|---|---|
| p42 `super` | 1622016 | same, ends at 10010623 (4 GiB) |
| p43 `vbmeta_b` | 26787840 | 10010624 |
| p44 `vbmeta_system_b` | 26804224 | 10027008 |
| p45 `vbmeta_vendor_b` | 26820608 | 10043392 |
| p46 `vcom` | 26836992 | 10059776 |
| p47 `userdata` (stub) | 26853376 | 10076160 |
| p50 `linux` | 26984448 | 10207232 |

1. From the main root: `e2fsck -fp`, `resize2fs 4096M` on p42; the five partitions copied into the freed space and compared
   (also with the dump of 2026-12-06); backup GPT, then primary, each read back; restart. The old places stayed intact
   as the way back (old table with mtkclient).
2. Test boots: slot a, slot b, rescue root. LK finds the partitions by name (certain: LK log of slot b shows
   `vcom` at 0x998000, "get vcom str:-2840", "set vcom success vcom =-2840 mv", no fallback; slot a booted with
   VCOM registers 0x1c/0x01). LK would use a default VCOM if `vcom` were missing; `b6-epd-pmic` checks the value.
3. `growdown` for p50, then the factory reset formatted it. Between the two the main root must not be restarted for
   anything else (its file system starts at the old place).

## Rescue system (2026-12-26)

The owner's request: recognisable on the screen, and minimal. An image of its own, `debian/build.sh --rescue` →
`work/debian/b6-rescue.tar` (977 MB on p42 with the factory image), installed by `debian/install.sh rescue --erase`.

- Content: the same `b6-base`, `b6-einkd`, `b6-ui`, firmware; **not** `koreader`, `b6-koreader-port`, `b6-kernel` (its postinst
  writes a kernel slot). Noto Sans regular/bold are copied out of the KOReader package. Marker `/etc/b6-rescue`, first line
  `minimal`.
- Screen: the status bar shows a black "Rescue system" mark instead of the title; the home screen is `b6-settings` in
  rescue mode (`RescuePage.qml`, role launcher, unit `b6-rescue-ui.service`; `b6-launcher.service` does not start there): why the
  reader is there, Start normal system, WiFi, Factory reset, Switch off. No Bluetooth toggle, no MTP (files copied
  there would seem lost); serial shell, USB network and SSH as on the main system.
- `b6-rescue status|main|start` (rescue root), `once|update` (main root); the app uses helper verb `rescue status|start`.
- Update: after a successful upgrade in Settings the helper runs `b6-rescue update`: WiFi networks taken over, then
  `apt-get upgrade` in a chroot on p42 (own mount namespace, `policy-rc.d` 101). A failure there does not fail the upgrade. A full
  copy from before (no `minimal` marker, or with `b6-kernel`) is left alone. The factory image is not updated.
- The home screen is up before the helper's socket, udev's partition links and WiFi: an answer that is not there yet is
  "Checking", asked again every 2 s (first boot 2026-12-26: "Start normal system" was wrongly "Not possible"; fixed and
  checked on the reader).
- A factory reset can be started there too (`b6-factory-reset request` on the rescue root starts `run` directly).
  While `run` checks, the request is put aside: a reader switched off then does not erase at a later rescue boot.
- Tests: `test_b6_rescue.py`, `test_b6_factory_reset.py`, `test_qt_settings.py`, `test_qt_system.py`, `test_debian_build.py`.

## USB network (2026-12-30)

The network over the second serial port (`b6net`, `sudo tools/b6net.py` on the computer) was always on. Now:

- `b6-usb network [on|off]`, Settings → WiFi → Advanced settings → "Network over USB"; stored as `USB_NETWORK=yes|no` in
  `/etc/b6-usb.conf` (written on the reader, not shipped). Default: off on the main root, on on the rescue root
  (`/etc/b6-rescue`), where it is a way in without WiFi.
- Off: `b6net.service` does not run (`ExecCondition`), no `usbnet0`, the computer sees one serial port + MTP. SSH then needs
  the WiFi address: `debian/install.sh … HOST` and `work/ssh/b6 ADDR` default to 172.16.42.1.
- On: `b6net` gives `usbnet0` a carrier (`TUNSETCARRIER`) only while the computer's side is heard: `tools/b6net.py` sends an
  empty SLIP frame every 5 s, 15 s of silence = no carrier. systemd-resolved then does not use its DNS server, and the
  route does not count (`ignore_routes_with_linkdown`). Before, the interface always had a carrier: resolved kept asking
  172.16.42.2 with nobody there (19 server switches in the minutes after one wake).
- An older `tools/b6net.py` sends no such frames: the carrier comes and goes with its traffic. Use the current one.
- The first serial port (`ttyGS0`, a root shell without a password) is not affected: whoever has the cable has root.

Checked on the reader (certain): off = `acm.GS0` + `ffs.mtp`, no interface; on = carrier 0 and resolved scope "none" without
the computer's side, carrier 1 with its frames, 0 again after 15 s. Not checked: a full session with `sudo tools/b6net.py`.

## Factory reset (2026-12-26)

Settings → Factory reset (two steps) → helper `factory reset` → `b6-factory-reset request`: checks battery (30 % or
charger) and the checksum of the image `/b6factory/image.tar.gz` on the rescue root, copies its script and unit there, writes the
request and restarts into the rescue root. `b6-factory-reset run` there formats p50, unpacks the image, takes over the
device's own files (host keys, WiFi MAC, CPU voltages, panel data, WiFi firmware), empties the WiFi networks of both
roots and restarts. `/etc/b6-mainline` is written last and the request removed at the end: after a power loss the init
finds no main system, starts the rescue root and the reset begins again. The kernel slots and the SD card are not touched. The
image comes from `debian/install.sh rescue`, or alone with `debian/install.sh image [HOST]`; it does not follow package
updates (they come again through Settings). Test with stand-ins:
`tools/tests/test_b6_factory_reset.py`. **Run on the reader 2026-12-26** through Settings by the owner (certain): new main root
on the grown p50, v1.1.0, no failed unit, WiFi networks gone from both roots, slots unchanged, SSH host keys kept.

## Layout on p42 (D1–D3, until 2026-12-13)

- Alpine stays at the top of p42 (as now).
- Debian in `/debian/` on p42 (its own `/`).
- The mainline init (`mainline/init-test.c`, `mainroot()`) reads `/b6root` on p42: `debian` = bind `/newroot/debian`
  as the new root; missing or anything else = Alpine as now. Switching back = edit one file from the other root,
  from V1 (p42 mounted) or over the serial shell.
- Debian `/etc/fstab`: p42 is mounted at `/mnt/p42` (to reach Alpine's files); its own root is the bind mount.

## Watchdog handover

The init starts a pinger child (`b6wdping`, ping 10 s, timeout 31 s, nowayout) that keeps `/dev/watchdog` open
across the root switch. On Debian systemd takes over (`b6-watchdog.service`, `usr/local/lib/b6/watchdog-handover`,
once D-Bus is up): stop the pinger (found by `pgrep -x b6wdping`; `pidof` matches argv[0] = `/init` and missed it),
clear the pretimeout by ioctl (WDIOC_SETPRETIMEOUT 0 through perl; the sysfs file is read-only), then set the
manager property `RuntimeWatchdogUSec` = 16 s over D-Bus, and systemd opens the device. No gap: with the hardware
running and the device closed, the kernel's watchdog core feeds it until the next open. A config value alone does
not work: at systemd's start the pinger still holds the device (EBUSY).

Why pretimeout 0 and 16 s: mtk_wdt always uses pretimeout = timeout / 2 and programs the hardware with
`timeout - pretimeout`; the first stage resets the device (its IRQ never reaches Linux). With 30 s the real deadline
was 15 s, exactly systemd's ping interval (timeout / 2): two resets under load (#138 after a manual handover, #140
during the D3 test while KOReader started; journald had not flushed either). Now one stage: deadline 16 s, systemd
pings every 8 s; frozen PID 1 (`echo 1 > /sys/fs/cgroup/init.scope/cgroup.freeze`) → reset exactly when `timeleft`
reached 0 (16 s, `work/device/wdt-freeze-16s-ml140.txt`). `kill -STOP 1` is no test: the kernel ignores signals
to PID 1 without a handler. Panel safety: `docs/m4-display-safety.md` (watchdog result).

## Build (host)

- Tool root: `tools/debian_toolroot.py build` unpacks an amd64 trixie system with mmdebstrap, apt, dpkg and
  arch-test into `work/debian/toolroot` from verified Debian packages (InRelease by gpgv, Packages.xz and every .deb
  by SHA256; own dependency closure; `ar` + `tar`, no maintainer scripts). `debian_toolroot.py run DIR CMD` runs a
  command in it: user namespace with the subuid range (`unshare --map-auto --map-root-user`), own mount/pid
  namespaces, `work/` bound in. The host needs no apt, dpkg or AUR package (2026-12-12: the AUR mmdebstrap failed,
  its upstream source host answered HTTP 500; the owner removed apt/dpkg afterwards).
- Verified 2026-12-12: 109 packages, 209 MB; `mmdebstrap --mode=root --architectures=arm64 --variant=essential
  trixie` inside it: 59 s, arm64 through the host's qemu binfmt (F flag).
- `debian/build.sh`: the B6 root with mmdebstrap in the tool root, our packages and overlay, output a tarball
  unpacked into `/debian` on p42.
- Host requirements: python3, gnupg (gpgv), binutils (ar), tar, xz, zstd, util-linux (unshare), shadow
  (newuidmap, subuid range), qemu-user-static + qemu-user-static-binfmt; the first tool-root build uses Arch's
  `debian-archive-keyring` (later runs: the keyring from the verified .deb in `work/debian/toolroot-cache`).

## Port of the Alpine mainline root

| Alpine (OpenRC) | Debian (systemd) |
|---|---|
| `b6-pm` boot service | `b6-pm.service` (oneshot, before `sysinit`-late; same script) |
| `b6-wifi` (rfkill, wpa_supplicant, udhcpc) | `b6-wifi.service` + `wpa_supplicant@wlan0`, systemd-networkd (DHCP); `wireless-regdb`, country backend unchanged |
| `b6-usb` (gadget: 2 × ACM + MTP, umtprd) | `b6-usb.service`; `umtp-responder` (Debian package) |
| `b6net` (SLIP on the 2nd ACM port), dropbear | `b6net.service`; `openssh-server` (key-only, as now) |
| `b6keys`, `b6-power-key`, `b6-suspend`, `b6-power.conf` | logind: `HandlePowerKey=ignore`, `HandleLidSwitch=ignore` first (our policy stays in `b6-suspend`); later decide whether logind's lid/power handling replaces parts of it |
| einkd, KOReader | einkd rebuilt against glibc; KOReader official arm64 `.deb` + our backend overlay |
| `b6-time` (NTP) | systemd-timesyncd |
| `b6-battlog`, `b6_drainlog.sh` | unchanged scripts, timer units |
| `b6-gauge` | fuel gauge state of charge across boots: `b6-gauge.service` (restore at boot, save at shutdown), `b6-gauge.timer` (save every 10 min); `docs/battery-gauge.md` |
| firmware (`/lib/firmware`: CONNSYS ROM patches, N9) | copied from the Alpine root (not in git) |

## Steps

- **D1** (done 2026-12-12, #138, see below): minimal Debian boots on mainline: systemd PID 1, serial shell on ttyGS0, SSH over b6net, watchdog
  handover, `b6-pm` (deep sleep default), journal persistent. Alpine reachable by switching `/b6root` back.
- **D2**: hardware services at parity: WiFi, USB gadget + MTP, battery, frontlight, power key, sleep/wake settings,
  cover; boot time and idle/sleep current compared with Alpine (same kernel).
- **D3**: einkd + KOReader on Debian; then the Qt 6 app work starts on this root.
- **D4**: Debian becomes the default mainline root; Alpine mainline root kept until D5.
- **D5**: partition plan: kernel A/B slots + shared data partition (needs its own safety review: GPT changes).

## D1 result (2026-12-12, kernel #138)

`debian/build.sh` (tool root, mmdebstrap minbase + systemd, 135 s, 215 MB tarball), `debian/install.sh --once`
(from V1), trial boot: `b6-debian`, systemd PID 1, `running` with no failed units after one fix; boot 19.5 s (12.7 s
kernel + 6.8 s userspace); 257 MB RAM used; dropbear with the Alpine host keys (same SSH alias); WiFi through
b6-wifi + wpa_supplicant@wlan0 + networkd, same address as Alpine (DHCP client ID = MAC); b6-pm (deep default,
cpufreq), b6net, serial shell; SPM sleep with WiFi off/on through the `rc-service` shim (10 s, RTC wake);
persistent journal with the kernel log.

Fixes found on the way:
- wpa_supplicant 2.11 (Alpine) writes global `dik`/`dik_cipher` lines that trixie's 2.10 rejects (whole file
  refused): install.sh drops them while copying. The error message printed the `dik` value; that boot's journal
  was vacuumed on the device.
- networkd's default DHCP client ID (DUID) got a new lease (.27): `ClientIdentifier=mac`.

Next (D2): USB gadget + MTP (b6-usb as a unit), battery log, frontlight, power key (b6keys/b6-power-key on logind),
b6-suspend and the sleep settings, cover; idle and sleep current compared with Alpine.

## D3 (2026-12-12, #140)

einkd (KMS backend), einkterm and the interim LVGL UI (status bar, launcher, overlay with quick and power menu,
Settings; static binaries, unchanged) as units; KOReader from its official arm64 package
(`debian/koreader-deb.sh`: pinned SHA-256, ARMv8.0-checked, repacked with Depends: libc6 only, version
`2026.07.1-1+b6.1`) with the B6 port (koreader/) as **user b6** (uid 1000, module overlay in /run/b6/koreader).
Shared paths for group b6 (`tmpfiles.d/b6.conf`: /run/b6, /run/b6light, /var/lib/b6, /var/lib/b6light; udev rule
for the backlight `brightness` files); MTP storages create files as b6 (umtprd `uid=1000,gid=1000`); books and
KOReader settings moved to /home/b6 by install.sh. Locales en_US.UTF-8 (default) and de_DE.UTF-8. The LVGL apps'
WiFi switch reads OpenRC's `/run/openrc/started/b6-wifi`: b6-wifi.service creates/removes it.
Verified by the owner: launcher and status bar, KOReader with a book (runs as b6, writes lastbook), frontlight from
KOReader, power-key sleep/wake, power menu; 7 min without a reset after the watchdog fix.

Decided (the owner 2026-12-12): status bar, quick menu and power menu become one resident Qt system app (einkd keeps
a minimal fallback for power-off/restart); KOReader and later apps run as user b6; languages English (default)
and German.

## Open

- Size: trixie minbase + systemd + WiFi + SSH ≈ 400–600 MB, Qt 6 + fonts ≈ +1 GB (guess); p42 has room.
- Boot time with systemd on this eMMC (HS200): measure at D1.
- Endurance finding (2026-12-12): USB does not re-enumerate after an SPM wake with a host connected (kernel item,
  independent of the root).

## Boot order (2026-12-25)

Times since the kernel start, one boot each, from the journal and `b6eink/trace` (certain).

| | before | now |
|---|---|---|
| einkd ready | 7.15 s | 5.0 s |
| terminal on the panel | 8.8 s | never |
| home screen's update starts | 9.6 s | 7.5 s |

- `einkterm.service` is not started at boot any more: the Terminal app starts it, and the launcher's `OnFailure` (5 crashes
  in 30 s).
- einkd clears the panel at once (the driver has to: INIT) and then holds back every update until the first app and the
  status bar have drawn (`EINKD_START_HOLD`, 8000 ms at most, set in its unit; 1 s for the bar after the app's frame).
- `basic.target` comes 2 s after `sysinit.target`, because systemd handles the device events of about 60 eMMC partitions
  first. `b6-panel-data`, `einkd`, `b6-launcher`, `b6-system` and `b6-pm` therefore have `DefaultDependencies=no`; the
  two UI services do not wait for einkd in systemd, the Qt plugin waits for its socket (`qt/qpa`, up to 5 s).
- `b6-clockfont` runs 5 s later.
- What is left: kernel and init 2.9 s, systemd until the UI services 1.9 s, the launcher's own start 2.2 s.
