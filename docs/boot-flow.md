# Boot flow of the B6 (MT6765) — what runs when

Plain-language map of the boot chain, built from the 2026-12-06 logs (`expdb`, host USB log,
fastboot). Confidence per line in brackets.

```
Power on
  │
  ▼
BROM (mask ROM inside the SoC, cannot change)                         [certain]
  │  USB 0e8d:0003 for ~4 s only if a key is held at power-on
  │  (seen when the right-most soft key is held) — mtkclient's entry point
  ▼
Preloader (eMMC boot1 / "preloader_a", signed but SBC is off)          [certain]
  │  USB 0e8d:2000 "MT65xx Preloader" for ~2.8 s (waits for a flash tool)
  │  inits DRAM + PMIC, reads A/B metadata from `para` (0x800),
  │  loads LK of the active slot (lk_a / lk_b) to 0x48000000
  ▼
ATF / TEE / GZ (secure-world firmware, tee_x / gz_x)                   [certain]
  ▼
LK = Little Kernel bootloader (lk_a / lk_b), 32-bit                    [certain]
  │  - display init: DSI → ICN6211 bridge → e-ink controller, boot logo
  │  - battery/charger checks, keys, boot mode (normal/recovery/fastboot)
  │  - AVB check of boot_x (locked: must pass; unlocked: "orange" warning)
  │  - fastboot mode: USB 0e8d:201c "Android"
  │  - normal boot: loads boot_x (kernel + DTB + ramdisk), applies dtbo_x,
  │    jumps to the kernel
  ▼
Linux 4.19 kernel (boot_x) → /init from the ramdisk                    [certain]
  │  stock: Android first-stage init → Android (USB 0e8d:201c "HiBreak" / 201d)
  │  ours:  initramfs/init (busybox)
```

## Where the cold-boot loop happens

| Step | Evidence | Confidence |
|---|---|---|
| BROM, preloader run normally (preloader shows up, times out after 2.8 s, continues) | host USB log | certain |
| **LK hangs** in a busy-wait loop; after ~15 s the **hardware watchdog** resets the SoC; next preloader logs `BOOT_REASON: 4` (WDT) | ATF log `HW_WDT`, `pc 0x4804ce82` inside LK | strong evidence |
| The kernel is never reached on looping boots (no fastboot/adb, no kernel log of those boots) | USB log, expdb | strong evidence |
| Holding the right-most soft key at power-on avoids the hang → Android boots | Niklas, repeated | certain (that it works); why = unknown |
| Same loop with bootloader locked or unlocked | Niklas relocked, loop persisted | strong evidence |
| Same loop when slot B is active (LK `lk_b`, January build) — and with the soft key held, slot B still looped until LK fell back to A | 2026-12-06 slot-B tests | strong evidence |

## Why our test images gave no result

Both slot-B tests ran into the LK loop *before* our kernel could start. LK then used up slot B's
retries and fell back to slot A. `fastboot boot` (RAM boot) is broken in this LK build. So nothing
is known yet about whether our kernel/initramfs works — the loop has to be understood first.
