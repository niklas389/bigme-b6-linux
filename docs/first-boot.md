# First Linux boot (stock kernel + own initramfs)

Status: image builds (verified 2026-12-06 with the May 2026 `boot_a`; kernel config unchanged vs Dec 2025).
**`fastboot boot` does not work on this LK** (see `docs/bootloader.md`): tested twice 2026-12-06, LK panics before the kernel starts.
Next option: flash to `boot_b` (slot B). 2026-12-06: test image (padded to 32 MiB, no stale AVB footer) written to `boot_b` via `mtk w`, read-back identical; `boot_a` verified untouched.
Slot-B test 2026-12-06 18:23 (`fastboot --set-active=b`, `fastboot reboot`): **no USB gadget, no frontlight blink.**
expdb (`work/device/2026-12-06_expdb3_changed.strings`): LK selected `_b` (prio a/b 14/15, B tries 6→5), `lk_b` ran display
init (icn6211 bridge), then the record ends; afterwards B has **priority 0 (unbootable)** and LK is back on `_a` → automatic
fallback works (strong evidence). Whether our kernel started at all is not visible in expdb (no `b6-init` line found) — unknown.
Restore: `mtk w boot_b dumps/2026-12-06/full/boot_b.bin`; slot back to A: `fastboot --set-active=a` or `mtk w para dumps/2026-12-06/full/para.bin`.

## Ping image (sign of life without USB gadget or display)

`INIT=init-ping initramfs/build.sh dumps/2026-12-06/full/boot_a.bin` → `work/b6-linux-ping.img`.
`/init` mounts proc/sys, logs `b6-init-ping`, pulses `lcd-backlight` once, waits 5 s and calls
`/bin/reboot-bootloader` (`initramfs/reboot-bootloader.S`: `reboot(…, RESTART2, "bootloader")`, the syscall
behind `adb reboot bootloader`). Success = host sees LK fastboot `0e8d:201c` about 10–20 s after the reboot
into slot B. The full image has the same fallback: no configured USB gadget after 90 s → reboot to fastboot.

Why: the first slot-B test gave no sign, but the frontlight test is unreliable — the frontlight is an LM3630A
(warm/cold channels, own kernel driver, I²C 0x36); whether `lcd-backlight` reaches it is unknown.

Procedure (slot B; each device command needs approval):
1. Vol-Down boot to Android → `adb reboot bootloader`
2. `fastboot flash boot_b work/b6-linux-ping.img` → `fastboot --set-active=b` → `fastboot reboot`
3. Watch for `0e8d:201c`. If it appears: `fastboot --set-active=a`.
   If not: slot B fails over to A after its retries (seen on 2026-12-06); then read `expdb` with mtkclient.

## Build

```sh
initramfs/build.sh /path/to/boot_a.bin          # -> work/b6-linux-test.img
```

Stock kernel and DTB, Bigme cmdline unchanged, ramdisk replaced by
`initramfs/init` + Debian's static arm64 busybox (SHA256-checked against the Debian index).

## Test (RAM boot, nothing is flashed)

```sh
adb reboot bootloader            # or Vol-Down boot path into fastboot
fastboot boot work/b6-linux-test.img
```

Expected:
1. Frontlight blinks 3× → our `init` runs.
2. Host sees a USB composite device `1d6b:0104` "bigme-b6-linux":
   - serial: `picocom /dev/ttyACM0` (or `screen /dev/ttyACM0`) → shell
   - network: `usb0`/`enp…` interface, DHCP gives 172.16.42.2, `telnet 172.16.42.1`
3. Frontlight blinks again → USB gadget configured.
4. The panel keeps showing the last image (bistable) — we do not drive it yet.

Afterwards: `fastboot reboot` or long-press power → back to Android (slot A untouched).

## If it fails

| Observation | Meaning / next step |
|---|---|
| `fastboot boot` rejected | RAM boot disabled in LK → flash to inactive slot `boot_b` and `fastboot --set-active=b` (see safety.md) |
| No blink, reboots after a while | init did not start or kernel panicked: boot Android again; read `/sys/fs/pstore/console-ramoops*` (needs root) or boot our image again and read `/tmp/pstore-prev` |
| Blinks, no USB device | UDC name / gadget issue: check `dmesg` via pstore on next boot |
| Reboots after a few minutes | MTK hang detect / watchdog expecting Android userspace (`CONFIG_MTK_HANG_DETECT=y`) |

## Kernel quirks handled in `init`

- No `DEVTMPFS`: `/dev` is a tmpfs populated by `mdev`.
- `CONFIG_STATIC_USERMODEHELPER_PATH=/system_ext/bin/aee_core_forwarder`: the kernel
  hotplug helper cannot be used, so `mdev -d` (netlink daemon) is used instead.
- `PSTORE_RAM` + `PSTORE_CONSOLE`: previous boot's console log is copied to `/tmp/pstore-prev`.

## First commands once a shell is up

```sh
dmesg > /tmp/dmesg.txt; ls /dev /sys/class/graphics /sys/kernel/debug/eink_debug
cat /proc/fb; fbset 2>/dev/null; ls -l /sys/class/leds /sys/class/udc
```
