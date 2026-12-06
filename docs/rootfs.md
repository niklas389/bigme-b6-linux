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
| default | **b6-usb** (configfs gadget ACM + RNDIS), **einkd**, **einkterm** (`-H 1024`, runs `/usr/local/sbin/b6-console`), **einkkbd**, **b6slot** (`after *`: mark the slot successful) |
| inittab | `::respawn:/usr/local/sbin/b6-serial` — root shell on ttyGS0 (tty size set inside) |

Shells on the panel and on USB serial are root shells without login (as in the RAM system).

## Build (`rootfs/build.sh`)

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

## Open

- USB networking (RNDIS) after the switch; then `apk` on the device and dropbear.
- No fsck of the root before mounting (no e2fsck in the initramfs).
