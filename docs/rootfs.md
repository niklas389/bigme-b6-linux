# Root filesystem (Alpine on partition `linux`)

Decision 2026-12-06 (`docs/porting-options.md`): Alpine **edge**, ext4, on p50 `linux` (31 GiB,
`docs/partitions.md`), built offline on the host.

Status 2026-12-06: **Alpine boots on the device** (initramfs handover, OpenRC, e-ink console with
keyboard, first-boot resize). Image written to p50 (6.6 s, read-back identical), boot image on `boot_b`.
First boot found two bugs, fixed on the device and in `rootfs/overlay` (image in `work/` not rebuilt yet):

| Bug | Cause | Fix |
|---|---|---|
| USB serial flooded with shells, input scattered across them | init starts `b6-serial` as group leader → busybox `setsid` forks and returns → respawn every second (`/var/log/messages`) | `setsid -c` as a background job + `wait` (certain: shell count stays 3) |
| Gadget not bound after boot (`UDC` empty), service said ok | bind written via `ls … \| head > UDC`: a failed write is not seen. Why the bind failed at boot is unknown; a manual `echo musb-hdrc > UDC` later worked | bind with check + 10 retries, log in `/var/log/b6-usb.log`. Second boot: bound at the first attempt, gadget on the host 34 s after `reboot` (certain). The first-boot failure was not reproduced; cause unknown |

## Boot flow

1. LK → stock kernel → our initramfs (`boot_b`).
2. `initramfs/init` mounts /proc, /sys, a tmpfs /dev (`mdev -s`; no devtmpfs), then:
   - **left-most soft key (Menu, KEY_MENU 139 on `fts_ts_b6`) held or pressed within 1.5 s** →
     stays in the RAM system (rescue: e-ink console, serial shell, telnet);
   - otherwise mounts `linux` (ext4, rw) and, if `/sbin/init` exists, moves /dev, /proc, /sys into it
     and `switch_root`s. Any failure falls through to the RAM system.
3. Alpine: busybox init + OpenRC.

| Runlevel | Services |
|---|---|
| sysinit | devfs (keeps the moved /dev), dmesg, sysfs, **mdevd** + mdevd-init (netlink uevents — the kernel's hotplug helper is forced to an Android path, `CONFIG_STATIC_USERMODEHELPER`) |
| boot | bootmisc, hostname, sysctl, syslog, seedrng, **b6keys** (power 3 s → fastboot), **b6-resize** (first boot: grow ext4 to the partition) |
| default | **b6-usb** (configfs gadget 2 × ACM + MTP), **b6net** (USB IP tunnel), **b6-time** (clock from the host), **dropbear**, **einkd**, **einkterm** (einkd app with on-screen keyboard, runs `/usr/local/sbin/b6-console`), **fuelgauged** (battery gauge, chroot `/opt/android`), **b6-wifi** (WiFi, below), **b6slot** (`after *`: mark the slot successful) |
| inittab | `::respawn:/usr/local/sbin/b6-serial` — root shell on ttyGS0 (tty size set inside) |

Shells on the panel and on USB serial are root shells without login (as in the RAM system).

## Network: IP over the second USB serial port (2026-12-06)

RNDIS drops every host packet (`docs/first-boot.md`), the kernel has no ECM/NCM/PPP_ASYNC, but TUN.
(Debian: off by default since 2026-12-30, `docs/debian.md` "USB network".) The gadget is 2 × ACM: `ttyGS0` = shell (host `/dev/serial/by-id/usb-Bigme_bigme-b6-linux-if00`),
`ttyGS1` = tunnel (`…-if02`). `b6net` (device, OpenRC service, `provide net`) and `sudo tools/b6net.py`
(host) carry IP packets in SLIP frames: device `usbnet0` 172.16.42.1 ↔ host `b6net0` 172.16.42.2.
The host script adds NAT (firewalld runtime changes, else nftables), relays DNS from 172.16.42.2:53 to
the host's first IPv4 nameserver and undoes everything on Ctrl-C.

DNS via the tunnel only when WiFi has no address: b6net leaves `/etc/resolv.conf` to WiFi's
udhcpc otherwise. Before 2026-12-07 a b6-usb restart (it restarts b6net) took DNS away from WiFi.
Verified 2026-12-06 (certain): ping both ways ~1.5 ms, internet ping ~8 ms, DNS, HTTPS download of the
4 MB minirootfs in ~0.5 s (checksum ok), `apk update` + `apk add dropbear dropbear-openrc` on the device.
dropbear listens on 172.16.42.1:22 only (`/etc/conf.d/dropbear`); password login (debug), root password
set on the device with `passwd`.

Load average ~14 on an idle system (CPU 98 % idle): ~14 MTK kernel threads (eink, battery, charger,
hang_detect, …) sleep in state D and count towards the load. Harmless (strong evidence, `top`/`ps` 2026-12-06).

Clock: the device boots with the kernel build date (May 2026), which breaks TLS certificate checks
(apk). `tools/b6net.py` serves RFC 868 time on 172.16.42.2:37; the `b6-time` service
(`/usr/local/sbin/b6-timesync`) runs busybox `rdate -s` every 15 s until it succeeds, then hourly.
Timezone Europe/Berlin (`tzdata`, `/etc/localtime`; build option `TIMEZONE`).
Since 2026-12-07 also NTP over WiFi (service `b6-ntp`, `/usr/local/sbin/b6-clock`, `/etc/b6-time.conf`),
the RTC is written after every sync (no `RTC_SYSTOHC` in the kernel), and Settings → Date and time sets
the zone, the 12/24 h status bar clock and the time by hand (`docs/settings-app.md` step 6).

## SSH (2026-12-07)

dropbear accepts **keys only** (`-s`) on all interfaces (USB tunnel 172.16.42.1 and WiFi). `rootfs/build.sh`
installs `work/ssh/authorized_keys` (public keys, gitignored) as `/root/.ssh/authorized_keys` and sets `-s`;
without that file the image falls back to the overlay's setting (USB tunnel only, password login).

## Books over USB: MTP (2026-12-07)

The gadget has a third function, MTP (`ffs.mtp`, FunctionFS), served by our `umtprd` package with
`/etc/umtprd/umtprd.conf`: storage "Storage" = `/root/Books` (KOReader's home) and, since 2026-12-08,
"KOReader" = `/root/.config/koreader` (KOReader's data: settings, history, `plugins/`; KOReader loads
plugins from there as well as from `/usr/lib/koreader/plugins`, which the package replaces on updates;
b6-usb creates both directories). A changed config needs `rc-service b6-usb restart` (its `stop`
unbinds the gadget and stops umtprd). Both read/write,
`sync_when_close`. The laptop sees the device "B6 (bigme-b6-linux)" next to the two serial ports;
the system keeps running and the directory stays mounted (unlike USB mass storage, which would need
Linux to give up the filesystem while connected).

- The kernel has no POSIX message queues (`# CONFIG_POSIX_MQUEUE is not set`); umtprd exits at
  `mq_open` (ENOSYS, certain). `rootfs/umtp/b6mq.c` (`/usr/local/lib/libb6mq.so`, `LD_PRELOAD`)
  replaces `mq_*` with a FIFO `/run/b6mq.<name>`: umtprd uses the queue as a single-instance lock and
  for `umtprd -cmd:...`. Test: `tools/tests/test_b6mq.py`.
- b6-usb starts umtprd before binding (FunctionFS needs the descriptors first) and waits up to 5 s for
  the endpoint files; otherwise it removes the function and binds with the serial ports only
  (log `/var/log/b6-usb.log`).
- **Our package `umtprd@b6`** (`rootfs/umtp/APKBUILD`, `tools/abuild-chroot.sh rootfs/umtp work/umtpbuild`):
  upstream master at a pinned commit instead of Alpine's 1.8.1, for two reasons:
  1. After any USB reconnect, 1.8.1 never answered again (certain: reproduced with a software
     disconnect, `echo disconnect > /sys/class/udc/musb-hdrc/soft_connect`). Debug trace: the
     DISABLE/ENABLE events arrive in order, a new I/O thread starts, but the endpoint files
     opened before the disconnect return `ENODEV` on every read (strace). Upstream keeps them open on
     purpose. `reopen-endpoints.patch` closes them on DISABLE, and ENABLE reopens them. The patch also
     keeps endpoint descriptors >= 3: umtprd treats a handle <= 0 as "not open", and fd 0 was free
     (closed stdin, and umtprd closes it again internally). An endpoint on fd 0 was never
     closed, so its reopen failed with EBUSY (seen at the first real replug). b6-usb also starts it with
     stdin on /dev/null. Verified: three software reconnects, then listing works; physical replug, Dolphin
     shows the files (2026-12-07, certain). The cause is probably MediaTek's f_fs/musb (which
     also forbids a second open of an endpoint file); no source to confirm (guess).
  2. Upstream added path traversal checks after 1.8.1 (`build_full_path`); umtprd runs as root.
  The device and the image install it from the local repository `/var/lib/b6-apk/umtprd` with
  the tag `@b6` (`/etc/apk/repositories`); the key `work/abuild-key` (gitignored, shared by all our
  packages) is in `/etc/apk/keys`. Rebuild: `tools/abuild-chroot.sh`, copy the repository, `apk add -u umtprd@b6`.
- Upstream master installs a SIGTERM handler that did not end the process once; b6-usb stops it
  with TERM, then KILL after 2 s. umtprd's output: `/var/log/umtprd.log`.
- Verified 2026-12-07 (certain): KDE (Dolphin, `kioclient`) lists, copies both ways, deletes. Plasma's
  MTP service claims the interface, so `mtp-detect` / `mtp-files` report "device is busy" while it
  runs. libmtp calls the VID/PID unknown (generic PTP class match works). Not tested: Windows, macOS,
  GNOME, large files, unplug during a transfer.

- **Mainline: works since #126 (2026-12-12, certain).** The mainline init binds its own gadget (`acm.GS0/GS1`)
  before the handover; `b6-usb` unbinds it once, adds `ffs.mtp` + umtprd and binds again (no duplicate serial
  ports). Verified with KDE (`kioclient`): listing of both storages; uploads of 1, 400, 500, 511, 512, 600, 1024,
  8180, 8192, 100000 bytes, 1 MiB and 32 MiB, downloads of 7 of them, all sha256/cmp-equal; delete and
  re-upload. Speed (musb in PIO mode, `CONFIG_MUSB_PIO_ONLY`): 5.2 MB/s up, 9.6 MB/s down for 32 MiB (V1 not
  measured). Faster: musb Inventra DMA (backlog).
  - Cause (certain, ftrace of musb/gadget events, `work/device/mtp-trace-ml124.txt`, `mtp-up600-trace-ml125.txt`):
    upstream `musb_ep_restart()` flushed the RX FIFO whenever a request was queued on an OUT endpoint.
    (1) An OUT packet that arrived while no request was queued (umtprd re-queues its read only after it
    answered; the host is often faster) was ACKed by the controller and then flushed: KDE's GetDeviceInfo was
    lost after OpenSession, 20 s timeout, "Could not open MTP device" (#124). (2) The flush also raced with a
    packet arriving between its RXCSR read and write: SendObjectInfo's data phase lost, umtprd answered later
    packets with 0x2005, uploads of some sizes failed and left empty files (#125). Patch 0026 drops the flush
    and calls `rxstate()` (unloads a waiting packet, no-op without one in PIO); test
    `tools/tests/test_musb_rx_patch.py`. ACM never hit it (several reads queued).
  - Debugging notes: `strace -p` on umtprd interrupts its blocking FunctionFS read (request dequeued, -104) and
    umtprd's io_thread exits: MTP then stays dead until re-enumeration; use ftrace (`B6_EXTRA_CONFIG` debug
    build, events `musb`, `gadget`). KDE's `kmtpd` keeps one device object per USB port: after a quick
    unbind/rebind, or after a `kioclient` that was killed mid-transfer, it can keep a stale handle (PTP I/O
    errors with no USB traffic); unbinding the UDC for ~15 s clears it. Deleting files on the device behind
    kmtpd's back leaves them in its cache ("Access denied" on overwrite). `rc-service b6-usb stop` also stops
    `b6net` → `dropbear`, `b6-time` (they need it); use `restart`, or start them again.

## WiFi (2026-12-07)

- `b6-wifi up|down|status` (`/usr/local/sbin`): connsys bring-up in Android's order: `insmod wmt_drv` →
  `wmt_loader` → `wmt_launcher` (stays running) → `insmod wmt_chrdev_wifi wlan_drv_gen4m` → `echo 1 >
  /dev/wmtWifi` → `wlan0`. The daemons run in `/opt/android` (`rootfs/android-chroot.sh`) with
  `LD_PRELOAD=/system/lib64/libb6prop.so`, a file-backed `property_get`/`property_set`
  (`/opt/android/data/vendor/b6prop`). `/vendor/firmware` → `/opt/android/vendor/firmware` (LK passes
  `firmware_class.path=/vendor/firmware`). `wlan0` stays registered after `echo 0`; `echo 1` while on is a no-op.
- Service `b6-wifi` (default runlevel, after fuelgauged and b6net): `b6-wifi up`, then `wpa_supplicant`
  (nl80211) and `udhcpc` (daemon). Without `/etc/wpa_supplicant/wpa_supplicant.conf` it creates an empty
  one (0600: `ctrl_interface=/run/wpa_supplicant`, `update_config=1`). Stop: both killed, WiFi function off,
  DNS back to the USB tunnel. Networks are added in Settings → WiFi (`docs/settings-app.md` step 4);
  wpa_supplicant stores them with the passphrase in that config, which is not in the image or the repo.
- Routing: WiFi default route metric 309 (udhcpc), USB tunnel 500 → internet over WiFi, SSH over USB keeps
  working. IPv4 and IPv6 (SLAAC, `use_tempaddr` 2) work.
- Measured 2026-12-07 (`work/device/2026-12-07_alpine/wifi*.txt`): bring-up 1.7 s; WPA2-PSK, 2.4 GHz ch 6,
  −65 dBm, link 72 Mbit/s, **30 Mbit/s** sustained HTTPS download; 3 × service stop/start OK. In the first
  seconds after a start, IPv6 connections timed out once (addresses still settling; guess).
- MAC: the driver reads its MAC from Android's NVRAM, which it does not have here (`glLoadNvram: Nvram not
  available`), and picks a random `00:08:22:…` address on every power-on (6 different ones seen; certain). Every
  WiFi start then got a new DHCP lease. `b6-wifi up` generates a random locally administered MAC (`02:…`) once,
  keeps it in `/var/lib/b6-wifi/mac` (per device, not in the image) and sets it before `wlan0` goes up.
  Verified: same MAC and DHCP address over restarts and a sleep.
- Suspend: without wake-on-WLAN the driver disconnects on the suspend attempt and wpa_supplicant's
  reconnect aborts every attempt (WLAN wakeup sources; 6 aborts in 7 s, `wifi10_suspend.txt`). So
  `b6-suspend` stops a running `b6-wifi` service right before the first real suspend attempt (only then, not
  for screen-off on USB) and starts it in the background after the wake (`WIFI_SLEEP=off` in
  `/etc/b6-power.conf`). Verified 2026-12-07 on battery: 81 s sleep, power-key wake, WiFi connected again
  about 1 s after the wake, same address (`wifi13_suspend.txt`). No wake on network traffic in sleep.

## Build (`rootfs/build.sh`)

Our own packages (`B6_APKS`, default umtprd): local repositories built with `tools/abuild-chroot.sh`
are copied to `/var/lib/b6-apk/<name>` and installed with the tag `@b6`; missing ones are skipped
with a message.

Host packages: `apk-tools`, `qemu-user-static`, `qemu-user-static-binfmt` (plus the usual
cross toolchain, e2fsprogs, gpg). No root: the package scripts run in a user namespace
(`unshare --map-root-user --map-auto`, needs `/etc/subuid`/`/etc/subgid` ranges) where apk can
chroot; aarch64 scripts run via qemu binfmt. `mke2fs -d` inside the namespace gives correct owners.

Trust chain: Alpine release key (GPG, fingerprint `0482 D840 22F5 2DF1 C4E7 CD43 293A CD09 07D9 495A`,
from alpinelinux.org) → signature of the latest-stable aarch64 minirootfs (+ SHA-256 from
`latest-releases.yaml`) → its `usr/share/apk/keys` → apk verifies every index and package.

Image: 512 MiB ext4 (`-O ^orphan_file`: needs kernel ≥ 5.15; f2fs is not in the stock kernel),
label `b6root`, grown on the device at first boot. Contains `eink_key` if present locally (the kernel
reads it from the current root) → the image must not be shared.
`work/` paths: `rootfs/root` (tree with namespace owners: delete with
`unshare --map-root-user --map-auto rm -rf work/rootfs/root`), `alpine-rootfs.img(.gz)`.

## Power (2026-12-06)

- Frontlight: `b6light cold|warm N` (0..255), `b6light off`, `b6light status` (`/dev/lm3630a` ioctls, docs/hardware.md).
  Since 2026-12-07 the light comes back after a reboot or shutdown as it was (owner: it stayed off after
  every boot): every change is kept in `/var/lib/b6light/last`, service `b6light` runs `b6light restore`
  at boot; `b6-suspend` switches it off and on with `-t` (not kept).
- Battery percentage: MediaTek's `fuelgauged` (32-bit bionic, vendor partition) runs in the chroot `/opt/android`
  built by `rootfs/android-chroot.sh` from `work/super` (Android linker, 11 libraries, 3.6 MB). Service `fuelgauged`
  (supervise-daemon, bind mounts of /dev, /proc, /sys). Gauge history in `/opt/android/mnt/vendor/nvcfg/fg`:
  a directory on the rootfs, **not** the nvcfg partition (never written). Verified: `capacity` -1 → 81.
  The image now holds vendor binaries in `/opt/android` too: do not share it (as with `eink_key`).
- Deep sleep: `echo 4 > /sys/class/graphics/fb0/blank` (FB_BLANK_POWERDOWN; 1 does nothing) suspends the display
  path and releases `cmdq_wake_lock`; then `echo mem > /sys/power/state` suspends (SPM deep) and resumes, unblank
  with 0. While charging over USB the charger driver's RTC alarm wakes the device every ~10 s (as under Android).
  On battery a short power-key press wakes it (26 MHz clock off 99 % of the sleep); panel works after resume.
  Test scripts: `work/device/2026-12-06_alpine1/suspend-test*.sh`, logs `suspend1.dmesg`, `suspend2.*`.
- Sleep on a key press, split into mechanism and policy (so the policy can move to elogind later,
  once KOReader, a launcher and other apps need to take part in sleep):
  - `b6-suspend` (mechanism): `pre` (frontlight saved and off first, since 2026-12-18: the sleep screen's
    flashes are not lit; then `einkctl sleep`: the focused einkd app draws its sleep screen, einkd
    waits for the panel and then holds updates; `fb0/blank` 4), `post` (display on,
    `einkctl resume`, frontlight restored: on mainline after the wake update, `WAKE_LIGHT`,
    `docs/power-mainline.md` "Sleep and wake speed"), `now` = pre + suspend loop + post. Loop: `wakeup_count` handshake, `echo mem`; a
    wake whose `last_resume_reason` matches none of `WAKE_ON` (charger alarm, RTC) sleeps again, unless
    USB is connected to a computer (`usb-host`: charger type SDP/CDP, not a DCP wall charger; on any charger no sleep while it charges, since 2026-12-21: `docs/battery-gauge.md` "Awake while charging"; since
    2026-12-07) and `USB_STAY_AWAKE=yes` (checked before every attempt); attempts aborted by wakeup events are retried for `ABORT_TIMEOUT` s (default 60; after unplugging USB the charger drivers block suspend for 10–20+ s), the active wakeup sources are logged.
    `pre`/`post` match elogind's system-sleep hook arguments.
  - `b6-power-key` (policy, temporary): run by `b6keys -s` on a short press (< 1 s). Cancels a sleep in
    progress; ignores the press that woke the device (marked by `b6-suspend`, no time window since 2026-12-20:
    `docs/power-mainline.md` "Power key presses in a row"); a press during the wake-up is ignored until the screen is on (2026-12-21), right after it it sleeps again; USB to a computer + `USB_STAY_AWAKE=yes` →
    stay awake and toggle the screen (`pre`/`post`; `b6-suspend watch` suspends once USB is unplugged while
    the screen is off; unplugging with the screen on keeps the device awake); else `b6-suspend now`. Holding power 3 s still reboots into fastboot.
  - `/etc/b6-power.conf`: `WAKE_ON="mtk-pmic-keys hall"` (hall IRQ name unverified), `USB_STAY_AWAKE=yes`,
    `WIFI_SLEEP=off` (WiFi off during sleep, see "WiFi"), `AUTO_SLEEP=10` (einkd idle timer → `b6-suspend
    auto`; Settings → Sleep and power, `docs/settings-app.md` step 5).
  - `b6-battlog`: battery history `/var/lib/b6/battery.log` (service every 5 min, plus `asleep`/`awake` from
    `b6-suspend now`).

## Mainline root (p42, 2026-12-08)

`PROFILE=mainline rootfs/build.sh` → `work/alpine-mainline.img` (label `b6main`, `/etc/b6-mainline` marker,
fstab on p42, hostname `b6-mainline`, no `eink_key`, no Android chroot; CONNSYS firmware from `work/super/vendor/firmware`
in `/lib/firmware` for `b6-consys`, `docs/wifi-mainline.md`). Own SSH host key: `HostKeyAlias=b6-mainline` in `work/ssh/known_hosts`. Written to p42 (`super`) with
`gunzip -c | dd`; `b6-resize` grows it at first boot. The mainline init (`mainline/init-test.c`) switches to it
when the marker exists (else the test shell). Services: einkd, einkterm, status bar, launcher, overlay, b6net,
b6-time, dropbear; not b6slot (slot A stays a trial boot), b6keys, b6light, fuelgauged, WiFi, b6-usb (the init
makes the gadget: ttyGS0 shell, ttyGS1 b6net). Host: `sudo tools/b6net.py --serial
/dev/serial/by-id/usb-b6-linux_B6_mainline_test_b6-mainline-if02`.

## Open

- No fsck of the root before mounting (no e2fsck in the initramfs).
