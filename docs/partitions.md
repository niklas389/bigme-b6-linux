# Partition dump

Full eMMC dump taken 2026-03-06 with mtkclient; `boot1`/`boot2` added 2026-12-06. Not dumped: `userdata`, RPMB (4 MiB). Local only, never committed.
eMMC: USER 0xe8f000000 bytes, BOOT1/BOOT2 4 MiB each, RPMB 4 MiB, no GP partitions (mtkclient DA, certain).
**Sensitive** = device-unique identifiers, calibration or keys: never upload or commit.

## ⚠ The March dump is outdated (found 2026-12-06)

Source: single-partition `mtk r` reads on 2026-12-06 (`dumps/2026-12-06/`), compared with the March dump.

| Slot | March 2026 dump | Device on 2026-12-06 | Confidence |
|---|---|---|---|
| A | kernel `#6 … Wed Dec 10 17:49:38 CST 2025` | kernel `#9 … Wed May 13 21:48:28 CST 2026`; `lk_a` also changed | certain |
| B | all zeros (empty) | kernel `#1 … Wed Jan 14 09:20:57 CST 2026`; `lk_b`, `tee_b`, `vbmeta*_b`, … populated | certain |

Most likely history: OTA (Jan build) → slot B, then OTA (May build) → slot A. Active slot is probably **A**
(newest build; an A/B OTA writes the inactive slot and switches to it) — strong evidence, confirm with
`getprop ro.boot.slot_suffix` or `fastboot getvar current-slot`.
Consequences:
- The March dump (and the NAS copy made from it) **is not a restore image for the current state**.
  `super`, `boot_a`, `lk_a/b` and all `*_b` partitions differ. Writing `boot_b.bin` from March would have erased slot B.
- `analysis/` (kernel config, DTS, e-ink strings) is from the Dec 2025 build; the running kernel is newer. Re-check before relying on it.
- **New full dump 2026-12-06** (`dumps/2026-12-06/full/`, `mtk rl --skip userdata` + `boot1`/`boot2`, SHA-256 list
  `dumps/2026-12-06/full.sha256`): every file matches its GPT size; `boot_a`/`boot_b` match the separate single reads.
  GPT unchanged since March. Unchanged partitions: `flashinfo gpt* init_boot_* logo metadata nvram otp proinfo sec1 vcom vendor_boot_* waveform`.
  Changed: all `*_a`/`*_b` firmware, `super`, `seccfg`, plus runtime data (`expdb frp md_udc nvcfg nvdata para boot_para protect1/2`).
- **`seccfg` lock state changed:** March `lock_state 3, critical_lock 1` (= UNLOCKED); 2026-12-06 `lock_state 1, critical_lock 0`
  (= DEFAULT, i.e. locked). Value meanings from mtkclient's seccfg v4 definitions (strong evidence, not verified on this device).
  Cause unknown — relock, OTA, or LK rewriting seccfg. Must be resolved before any `fastboot boot`/flash plan.
- mtkclient keeps a `.state` file in the working directory and tries to reuse the DA from it; after a device reset this
  crashes (`unpack requires a buffer of 12 bytes`). Move `.state` away before a new session.
- mtkclient 2.1.4 multi-partition `mtk r a,b,c f1,f2,f3` returned truncated files (often exactly 1 MiB). Use one partition per call, or `rl`, and check sizes against the GPT.

| Partition | Size | Content / finding | Sensitive |
|---|---|---|---|
| `boot1` (eMMC hw part) | 4 MiB | Preloader, `EMMC_BOOT`/`FILE_INFO` header, ~240 KiB used. Dumped 2026-12-06 (`mtk rf --parttype boot1`) | no (never write) |
| `boot2` (eMMC hw part) | 4 MiB | Second preloader, **differs from boot1**: ~3 KiB smaller, lacks 9 DRAM part-number entries in the EMI table (older build, strong evidence). Which one the SoC boots from depends on EXT_CSD BOOT_PARTITION_ENABLE (unknown; boot1 is the usual default) | no (never write) |
| `gpt`, `gpt_backup` | 16.5 KiB | Partition tables | no |
| `boot_a/b` | 32 MiB | Boot image header v2, kernel 4.19.191, recovery-style ramdisk, DTB. See below | no |
| `init_boot_a/b` | 8 MiB | **All zeros (unused)** | no |
| `vendor_boot_a/b` | 64 MiB | **All zeros (unused)** — header v2 does not use it | no |
| `dtbo_a/b` | 8 MiB | dt_table with 1 overlay (board config) → `analysis/dtbo_a.dts` | no |
| `lk_a/b` | 1 MiB | Little Kernel bootloader. Contains its own e-ink driver (boot logo), TPS65185/SYV766A init, waveform decryption, unlock warning text | no |
| `logo` | 11 MiB | Boot logo images | no |
| `waveform` | 8 MiB | MTK header + `520_VSH146_HR7801_ED060KC6C1_VD1405-FOG_TC.awf` (2025-12-06), temp breakpoints 0–50 °C. Decrypted at runtime | proprietary |
| `vcom` | 8 MiB | MTK header + ASCII `-2840` (VCOM mV); trailing `cert1` header | panel calibration |
| `super` | 12 GiB | Dynamic partitions (system, vendor, product, …). Use `tools/collect_vendor.sh` | no (but large) |
| `vbmeta*` | | AVB metadata | no |
| `md1img_a/b`, `md_udc` | 100 MiB | Modem firmware (no SIM on this device) | no |
| `scp`, `sspm`, `spmfw`, `gz`, `tee` | | Co-processor / power / TrustZone firmware. Needed unchanged for any port | no |
| `seccfg` | 8 MiB | Bootloader lock state | **yes** |
| `nvram`, `nvdata`, `nvcfg` | | Calibration, MAC addresses | **yes** |
| `proinfo`, `otp`, `frp`, `protect1/2`, `sec1`, `expdb`, `metadata`, `para`, `boot_para`, `flashinfo` | | Device identity, keys, logs, misc | **yes** (treat all as private) |
| `hwparam.json` | | `hwcode 0x766` + MEID / SoC ID / CID | **yes** (IDs) |

## boot_a details

- `bootopt=64S3,32N2,64N2 buildvariant=user`
- `Linux version 4.19.191 … clang 11.0.1 … #6 SMP PREEMPT Wed Dec 10 17:49:38 CST 2025`
- IKCONFIG embedded → `analysis/kernel-4.19.191.config` (5588 lines)
- `CONFIG_MODULES=y`, module signing **off**, only 11 `=m` options
- Ramdisk: recovery/first-stage (`first_stage_ramdisk/fstab.mt6765`), no `.ko`
- DTB: dt_table with one entry, `model = "MT6765"` → `analysis/boot_a-dtb.dts`

Reproduce: `tools/bootimg_extract.py boot_a.bin -o work/boot`.

## One root (2026-12-13)

`userdata` shrunk to a 64 MiB stub, `linux` (p50) grown backwards over the freed space: LBA 26984448–122005439
(46397 MiB, main Debian root); p42 `super` = rescue root. **Since 2026-12-26:** `super` 4 GiB, p43–p47 moved down behind
it, `linux` = LBA 10207232–122005439 (53.3 GiB). Details, backups and GPT copies: `docs/debian.md`
"One root" (`work/gpt/2026-12-13/`).

## userdata split (2026-12-06)

GPT changed with `tools/gpt_split.py` (written from our Linux with `dd`: backup GPT first, then primary, each read
back identical; old copies in `work/gpt/primary.dev.bin` / `backup.dev.bin`, sha256 `333e8d0a…` / `76651a11…`):

| # | Name | First LBA | Last LBA | Size |
|---|---|---|---|---|
| p47 | userdata | 26853376 | 58310655 | 15 GiB (was 45.4 GiB, start unchanged) |
| p50 | **linux** (type Linux filesystem, entry 49) | 58310656 | 122005439 | 31101 MiB |
| p48 | otp | 122005440 | 122093503 | unchanged |
| p49 | flashinfo | 122093504 | 122126271 | unchanged |

LK boots both slots with the new table; Android sees `/dev/block/by-name/linux` and runs after one factory reset.
The mtkclient file `gpt_backup.bin` is a copy of the **primary** GPT, not the backup at the end of the disk.
Restore: write the old images back (`dd` from our Linux, or `mtk wo 0 0x4400 …` / at LBA 122126303 from BROM).

## Slot A retired (2026-12-08)

The owner 2026-12-08: Android retired, slot A = test slot (`docs/porting-options.md`). Formatted from our Linux
(log `work/device/2026-12-08_retire_a/`): before, `super` showed the LP metadata magic `gDla` at 4 KiB and
`userdata` only encrypted data (certain).

| Partition | Now | Use |
|---|---|---|
| p42 `super` (12 GiB) | ext4, label `b6test` | root filesystems for test kernels (mainline research) |
| p47 `userdata` (15 GiB) | ext4, label `b6scratch` | extra test space |

`boot_a` still holds the stock Android boot image; without `super` it cannot boot Android any more. Restore:
`super` from `dumps/2026-12-06/full/`; `userdata` has no dump (Android would re-create it after a factory reset).

## super layout before 2026-12-08 (certain, `lpextract.py --list` on the real dump)

LP metadata v10.2, 3 metadata slots, groups `main_a` / `main_b`. Active slot: **a**.

| Partition | Size |
|---|---|
| system_a | 2696.8 MiB |
| product_a | 838.2 MiB |
| system_ext_a | 662.8 MiB |
| vendor_a | 339.1 MiB |
| system_b | 58.8 MiB (likely AOSP `system_other`: preopt/odex files, guess) |
| product_b, system_ext_b, vendor_b | empty |

No separate `odm` or `*_dlkm` partitions; odm content (if any) lives inside vendor.
