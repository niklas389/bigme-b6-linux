# Root filesystem (Alpine on partition `linux`)

Decision 2026-12-06 (`docs/porting-options.md`): Alpine **edge**, ext4, on p50 `linux` (31 GiB,
`docs/partitions.md`), built offline on the host. Status: build scripts written, image not yet built
or written to the device.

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
