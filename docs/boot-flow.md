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
| LK shows an invisible dm-verity warning, polls a key for 5 s (busy-wait `mdelay` → the `pc` inside LK's delay code), then calls `mt_power_off`; the next preloader logs `BOOT_REASON: 4` (WDT) | LK logs `[10539] mt_power_off new`, disassembly — see "Root cause" below | strong evidence |
| The kernel is never reached on looping boots (no fastboot/adb, no kernel log of those boots) | USB log, expdb | strong evidence |
| Holding the right-most soft key at power-on avoids the power-off → Android boots | The owner, repeated | certain (that it works); it is the key LK polls on the invisible warning screen (strong evidence) |
| Same loop with bootloader locked or unlocked | The owner relocked, loop persisted | strong evidence |
| Same loop when slot B is active (LK `lk_b`, January build) — and with the soft key held, slot B still looped until LK fell back to A | 2026-12-06 slot-B tests | strong evidence |

## Root cause of the loop (found 2026-12-06)

Source: per-boot LK logs from the expdb log store (`tools/logstore_extract.py`) + disassembly of `lk_a`
(May 2026 build; addresses below). Confidence: strong evidence (code + logs agree); **fix confirmed on the
device 2026-12-06**: after `para`+0x1000 = 1, Android boots without key, `veritymode` eio → enforcing.

1. LK keeps a **dm-verity corruption state** in `seccfg` (32-bit field at offset 0x10, which mtkclient
   labels `critical_lock_state`). LK reads it via `seccfg_get_dm_verity_state` (`0x4805d6cc`).
2. `read_flag` (`0x48019760`): if the last reset was a **watchdog reset** (boot reason 4) or the kernel set
   bit 0 of `0x1001a088` (dm-verity error reboot), LK stores state = 1 in seccfg (`0x4805d72c`).
3. Warning function (`0x48054260`): if state == 1, LK prints "dm-verity corruption / Your device is corrupt …
   Press power button to continue. Or, device will power off in 5s", polls a key 50 × 100 ms, then calls
   `mt_power_off` (`0x48008240`). On e-ink the screen is invisible → nobody presses → power-off at ~10.5 s
   of LK (`[10539] mt_power_off new` in every looping boot log) → with USB connected the device comes back
   → next boot reason is again WDT → state set again → **self-sustaining loop**.
4. Holding the right-most soft key during boot counts as "continue" → Android boots (mechanism: it is the
   key polled in step 3; exact key code not verified).
5. Fits all observations: started after rooting (system modified → dm-verity error), independent of
   lock state and slot (seccfg is global), Android reports `ro.boot.veritymode=eio`. seccfg field
   history: March = 1, today before unlock = 0 (cleared by the OTA, then re-set by watchdog resets).

**Official way out, used by LK itself:** if `check_ota_result()` (`0x4801afbc`) reads a non-zero 32-bit
value from partition `misc` at offset 0x1000 ("first boot after OTA"), LK calls `clear_dm_verity_status`
(`0x480197ec` → `seccfg_set_dm_verity_state(0)`, clears the register bit, refreshes the AVB digest) and
then resets `misc`+0x1000 to 0 (`0x4801b02c`). On this device `misc` = **`para`** (standard misc layout,
A/B metadata at 0x800). `check_ota_result` has exactly one caller (the warning function).
Current value at `para`+0x1000: 0.

Caveat: any later watchdog reset sets the state again (e.g. a kernel that hangs). The same `para` write
clears it again.

## Why our test images gave no result

Both slot-B tests failed in LK before our kernel could start: LK panics with
`ASSERT … g_boot_info.hdr_loaded` because our image has **no AVB footer** ("Footer magic is incorrect" →
header never loaded). Fix: add an AVB hash footer (`avbtool add_hash_footer`, like stock images).
Earlier summary: LK then used up slot B's
retries and fell back to slot A. `fastboot boot` (RAM boot) is broken in this LK build. So nothing
is known yet about whether our kernel/initramfs works — the loop has to be understood first.
