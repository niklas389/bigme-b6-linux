# Debian root for the mainline kernel (plan, 2026-12-12)

## Decisions (Niklas, 2026-12-12)

| Item | Decision |
|---|---|
| Init | systemd (mainline 7.3 has everything it needs; the 4.19 stock kernel was the only reason against it) |
| Release | Debian 13 "trixie" (stable), backports where needed |
| Location now | beside the Alpine mainline root on p42 (`b6test`, 12 GiB ext4) until Debian matches it |
| Location later | kernel A/B slots + one large data partition shared by both (repartition; separate plan) |
| V1 | unchanged: stock kernel + Alpine root on p50 with the Android chroot (fallback) |
| Apps | rewritten (Qt 6 via an einkd platform plugin, `docs/user-environment.md`); the current LVGL apps are not ported |

## Layout on p42

- Alpine stays at the top of p42 (as now).
- Debian in `/debian/` on p42 (its own `/`).
- The mainline init (`mainline/init-test.c`, `mainroot()`) reads `/b6root` on p42: `debian` = bind `/newroot/debian`
  as the new root; missing or anything else = Alpine as now. Switching back = edit one file from the other root,
  from V1 (p42 mounted) or over the serial shell.
- Debian `/etc/fstab`: p42 is mounted at `/mnt/p42` (to reach Alpine's files); its own root is the bind mount.

## Watchdog handover

The init starts a pinger child (`b6wdping`, ping 10 s, timeout 31 s, nowayout) that keeps `/dev/watchdog` open
across the root switch. Under systemd: systemd's own hardware watchdog (`RuntimeWatchdogSec=20s`,
`RebootWatchdogSec=60s` in `system.conf.d`) replaces it; the init stops its pinger only after systemd has opened the
device: no gap without a pinger (nowayout: a close does not stop the watchdog, so the handover is "pinger pings until
exit, systemd pings from its start"). Check at D1: `/dev/watchdog` opened by PID 1, pinger gone, a frozen PID 1
(`kill -STOP 1` is not possible: use a hung test unit / sysrq) still resets the device.

## Build (host)

- Tool root: `tools/debian_toolroot.py build` unpacks an amd64 trixie system with mmdebstrap, apt, dpkg and
  arch-test into `work/debian/toolroot` from verified Debian packages (InRelease by gpgv, Packages.xz and every .deb
  by SHA256; own dependency closure; `ar` + `tar`, no maintainer scripts). `debian_toolroot.py run DIR CMD` runs a
  command in it: user namespace with the subuid range (`unshare --map-auto --map-root-user`), own mount/pid
  namespaces, `work/` bound in. The host needs no apt, dpkg or AUR package (2026-12-12: the AUR mmdebstrap failed,
  its upstream source host answered HTTP 500; Niklas removed apt/dpkg afterwards).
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
| firmware (`/lib/firmware`: CONNSYS ROM patches, N9) | copied from the Alpine root (not in git) |

## Steps

- **D1**: minimal Debian boots on mainline: systemd PID 1, serial shell on ttyGS0, SSH over b6net, watchdog
  handover, `b6-pm` (deep sleep default), journal persistent. Alpine reachable by switching `/b6root` back.
- **D2**: hardware services at parity: WiFi, USB gadget + MTP, battery, frontlight, power key, sleep/wake settings,
  cover; boot time and idle/sleep current compared with Alpine (same kernel).
- **D3**: einkd + KOReader on Debian; then the Qt 6 app work starts on this root.
- **D4**: Debian becomes the default mainline root; Alpine mainline root kept until D5.
- **D5**: partition plan: kernel A/B slots + shared data partition (needs its own safety review: GPT changes).

## Open

- Size: trixie minbase + systemd + WiFi + SSH ≈ 400–600 MB, Qt 6 + fonts ≈ +1 GB (guess); p42 has room.
- Boot time with systemd on this eMMC (HS200): measure at D1.
- Endurance finding (2026-12-12): USB does not re-enumerate after an SPM wake with a host connected (kernel item,
  independent of the root).
