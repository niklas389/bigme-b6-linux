# Installer for other readers (plan, 2026-12-27)

Goal: the owner of another Bigme B6 replaces Android by this system with one guided program, and can go back to their
own Android. Status: **work package I1 built and run on the owner's reader 2026-12-27 (kernel #240: VCOM from the partition accepted, wrong values refused, waveform and speed bin accepted; `work/device/2026-12-27_night/`). I2 built the same day (`installer/b6_install.py`), tested with a simulated reader and the dump of 2026-12-06, not yet with a real one. The rest is a plan.** Decisions needed from the owner are at the end.

Principles:
1. No verified backup, no installation. There is no switch to skip it.
2. The installer never writes the boot loader or identity partitions (`docs/safety.md` rule 4) and never locks the boot loader.
3. Anything it does not recognise (panel, partition table, firmware, chip version) stops it before the first write.
4. Data of a reader stays on that reader and on its owner's computer. We ship no Bigme or MediaTek files.
5. Interrupted at any point (cable, battery, computer), it can be started again.

## What has to change in the system first

Our packages were made and tested on one reader. Found while planning:

| Finding | Consequence on another reader | Confidence |
|---|---|---|
| **`b6-epd-pmic.c` writes a fixed VCOM (0x1c/0x01 = -2840 mV), this reader's value.** VCOM belongs to the single panel; every reader has its own in the partition `vcom` (512-byte MediaTek header, then text) | wrong panel voltage at every update: poor contrast, possibly lasting damage | certain (code); damage = strong evidence |
| Slot B can be empty: in the dump of March 2026, before the first update, `lk_b`, `tee_b`, `boot_b` and the other `*_b` firmware were all zeros | making slot B active starts a slot without a boot loader | certain (content); result = strong evidence |
| `b6-cpufreq` uses the voltage table of this reader's CPU speed bin; the stock kernel has four | wrong voltages for the CPU | certain (four tables; the stock rule disassembled: eFuse word 30 = 0x24 always and alone selects ours); that other B6 have another bin = unknown |
| Panel timing, bridge table and power sequence belong to the panel ED060KC6C1 | another panel type must not be driven | certain; whether B6 with other panels exist = unknown |
| `b6-pm` starts the power firmware variant for LPDDR4X-3200 memory; stock chooses it by the memory type | another memory chip would get the wrong variant: crashes or no deep sleep possible | certain (code); that other B6 have other memory = unknown |
| WiFi firmware, waveform and the type 2 dither map come from the reader's own partitions; today partly through dumps on the development computer | no WiFi without them | certain |
| Both boot loaders program the VCOM memory of the panel supply at every boot (rated for 100 writes); only this reader's is patched | the same as with Android; the driver writes the value itself and does not rely on that memory | certain |

**The published packages up to v1.2.0 have the VCOM built in and must not be used on another reader.**

Built (I1; on the present reader the result has to be identical to before):
- VCOM: no value in the code any more. The init of the boot image reads the partition `vcom` and hands the text to the PMIC
  driver (sysfs `vcom`), which compares it with what the boot loader left in the chip's registers at start. Missing,
  implausible (outside -500 to -4500 mV) or different: the rails stay off and the engine refuses every modeset. The init does it and not
  `b6-panel-data`, because a new kernel can start an older root (the rescue system), which would then have no display.
- CPU: frequency control and voltage tracking start only for speed bin 0x24. Otherwise the CPU keeps the boot loader's clocks.
- Panel: the engine accepts only waveforms made for ED060KC6C1 (name in the file).

Memory type: the report (I2) reads it from the preloader's log in `expdb` (`found:1,i:18` and that entry's type; low
byte 6 = LPDDR4X: strong evidence, it fits the variant the stock kernel chooses). Another type is refused until `b6-pm` chooses the variant from it.

## The program so far (I2)

`installer/b6_install.py check | backup DIR | verify DIR | report DIR [-o FILE]`; checks in `installer/b6compat.py`. It only reads.
- `backup`: `mtk rf` for `boot1`/`boot2`, `mtk rs` for both copies of the partition table (`mtk rl` stores the first copy
  twice, without its last sector), `mtk rl --skip` for the rest. `mtkclient` ends with status 0 after failed reads too, so only
  sizes, contents and the second reading (everything up to 128 MiB, i.e. all but `super`) count. Run again = go on with
  what is missing; a directory of another reader is refused (`boot1`, partition table).
- `verify`: sizes, formats, table copies, SHA-256 of every file.
- `report`: the values of `REPORT_KEYS` only. The panel voltage itself is not in it, only "valid" (readable, plausible, and
  the same as in the boot loader's log).
- December 2026 the full reading took 10 minutes (certain: file times); the second one adds about 1.4 GB.
- Test: `tools/tests/test_b6_install.py` (`B6_DUMP=DIR` adds a real dump).

Open: a run on a real reader; whether connecting the cable to a switched-off reader is enough to reach the preloader (guess: yes);
an Android update that was not finished (the first dump holds `-cow` partitions; `vendor` was readable all the same).

## How it works

Two parts:
- **Program on the computer** (`b6-install`, Python, no extra modules; Linux only, the owner's decision 2026-12-27). Uses `mtkclient` for the backup and as the emergency way, and
  `fastboot` for unlocking and the first start. Both are installed by the user from their sources; `mtkclient` brings
  MediaTek files that we do not redistribute.
- **Installer image**: our kernel with a small system that runs entirely in memory. It is started from a boot slot, shows its state
  on the panel, and does all writing on the reader: checks, data collection, partition table, unpacking. The same
  image does the way back.

Android is not needed for it (no root, no app).

### Steps the user sees

| # | Step | Changes the reader? |
|---|---|---|
| 1 | **Check**: tools, cable, battery ≥ 60 %, free disk space (about 30 GB) | no |
| 2 | **Backup** with `mtkclient`: partition table, `boot1`/`boot2`, all partitions except `userdata` (12.9 GB; books and notes must be copied by the user) | no |
| 3 | **Backup check**: every size against the partition table, checksums, second reading of the small partitions, headers of the important ones | no |
| 4 | **Compatibility**: layout, both slots filled, known boot loader build, panel name, VCOM plausible, WiFi firmware present. Not supported: the end, with a report without identifiers that can be sent to us | no |
| 5 | **Unlock** (`fastboot flashing unlock`, confirmed on the reader). Android erases its user data here | yes |
| 6 | **Start the installer image** from the inactive slot | that slot's `boot` only |
| 7 | **Trial**: picture on the panel, touch, buttons, WiFi scan, light. The user confirms what they see. Android is still complete: "no" ends here, `boot` is put back from the backup | no |
| 7b | **Backup proof** (always for beta testers, else offered): `super` and both `boot` are written back from the backup over the identical content and Android is started once. Shows on this very reader that the backup and the way back work, before anything is lost | same content |
| 8 | **Last question**, then the installation | yes, Android is gone |
| 9 | First start, language, WiFi, book folder | |

### Step 8 on the reader

Final layout as on the present reader (`docs/partitions.md`): `super` shrunk to 4 GiB (rescue system), five small partitions moved
down behind it, `userdata` as a 64 MiB stub, the rest `linux`. Addresses are calculated from the reader's own table, never fixed.

1. Collect the reader's own data into memory: waveform, VCOM, WiFi firmware (from its `vendor`), dither map (from its `boot`).
2. Pre-arm `para` against the dm-verity loop (`docs/boot-flow.md`).
3. Copy the moved partitions, compare them, then backup table and main table, each read back.
4. Rescue system with the factory image, then the main system. Both checked against signed checksums before unpacking.
5. Own data into both systems.
6. The kernel into the slot that does **not** hold the installer; trial start with fallback. The slot with the installer is
   overwritten last, after the first good start.

If it is interrupted in 3-5, the installer image is still in its slot, starts again and repeats the work.

### Way back to Android

`b6-install restore BACKUP`: starts the installer image (from the running system or fastboot), puts back table, `super`, the
moved partitions, both `boot`, `dtbo` and `vbmeta`, then `para`; Android's recovery formats `userdata`. Partitions the installer
never wrote are compared, not written. The boot loader stays unlocked. A backup is accepted only for the reader it came from.

Emergency (nothing starts): the same files with `mtkclient` through the chip's built-in loader.

**Open: a complete return to Android was never done.** Proven so far: `mtkclient` wrote and read back one partition. Not in the
backup: `userdata` (Android makes it anew) and RPMB (4 MiB of protected memory; nothing of ours writes it, so it is still there).

## Known risks

| Risk | What reduces it |
|---|---|
| Endless restarts after a hang (dm-verity state, invisible warning) | `para` pre-armed; the instructions show the right-most key at power-on |
| Slot B empty or damaged | step 4; such readers first need Bigme's current update, which fills slot B |
| Newer Bigme firmware changes boot loader or layout | list of known builds (2026-01-14, 2026-05-13); unknown = stop |
| Damaged backup (`mtkclient` 2.1.4 wrote short files when reading several partitions in one call) | one partition per call, size check, step 3 |
| Backup lost later | the program asks for a second copy and says why |
| Warranty, Bigme support, shop apps | said plainly before step 5 |

## Work packages

| # | Content | Test | Reader needed |
|---|---|---|---|
| I1 | VCOM, CPU bin and panel check from the reader itself | same registers and picture as today; wrong files refused with rails off | yes, short |
| I2 | Program: check, backup, backup check, compatibility report (reads only) | backup equal to the known dump where nothing changed | yes, read-only |
| I3 | Data collection on the reader (`vendor` and `boot` read directly) | byte-equal to the files in use today | no (from the dump) |
| I4 | Installer image and engine: install, resume, restore | on a disk image file with the original table; power cut simulated after every step | no |
| I5 | CI builds and signs installer image and both systems without private files | as the packages today | no |
| I6 | Rehearsal on this reader **without Android**: real backup, installer image from the other slot, trial step, then the installer sets up both systems again | the new system equals today's | yes; the last part erases it, books backed up before |
| I7 | One volunteer with a second B6, guided, with step 7b; then a public beta | Android starts from the written-back backup, then their report | their reader |

What I6 cannot show, because this reader no longer has Android: the change from the original table on real hardware (each part
was done here one by one in December 2026), unlocking through the program, and Android starting after a restore. For the
first and the last, I4 works on a copy of this reader's complete dump of 2026-12-06 (original table, both slots filled): installation, then restore, then
every partition must be byte-equal to the dump. The rest is first seen in I7, which is why 7b comes before anything is erased there.

I2 is useful early: other owners can send the report without changing anything, which shows whether panel, CPU bin, memory type and layout differ
between readers. It contains versions, sizes, panel name and speed bin, but no serial number, address or key.

## Decisions for the owner

| # | Question | Recommendation |
|---|---|---|
| 1 | This reader back to Android as a test? | Not needed with I4, I6 and step 7b; the volunteer then has to know that they are the first |
| 2 | Which computers? | **Decided 2026-12-27: Linux only.** No Windows version |
| 3 | Readers with an empty slot B | Refuse, ask for Bigme's update first. Copying the boot loader over would break the rule never to write it |
| 4 | Boot loader patch against VCOM programming | Not for others: a write to the boot loader for no visible gain |
| 5 | Order | I1 at once, independent of the installer, then I2 |
