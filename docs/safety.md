# Safety rules

1. **Keep the full partition dump offline and backed up twice.** It is the only
   restore path; Bigme does not publish firmware images.
   `boot1`/`boot2` (preloader) were added 2026-12-06. Still missing: `userdata`
   (only user data; Android re-creates it) and RPMB. Restore-path write test 2026-12-06:
   `mtk w boot_b` with its own fresh dump from preloader mode, read-back byte-identical (SHA-256 `c2bd017a…`).
   The written data equalled the old content, so this proves the write command and read-back, not that
   changed data lands — the first real write (test image → `boot_b`) will show that.
2. **Do not relock the bootloader** while any non-stock image is flashed, and not
   before the complete stock firmware (including both LK slots) is restored.
   Relocking with modified partitions can hard-brick (AVB failure in LK).
3. **Slot B is the working Linux (V1); slot A is the test slot** (since 2026-12-08, the owner: Android retired,
   full backups exist, BROM/mtkclient is the emergency path, no IMEI/modem on the device). `boot_a`,
   `dtbo_a`, `vbmeta_a` and `super` may be written, each write approved. A failed test boot: right-most
   soft key at power-on → fastboot → `fastboot set_active b`. Before relying on LK's automatic fallback to
   slot B, prove it with a deliberately failing image.
4. **Never write** `preloader`, `lk` (`lk_a`/`lk_b`: fastboot lives there), `seccfg`, `nvram`, `nvdata`, `proinfo`, `otp`,
   `protect*`, `md1img`, `tee`, `gz`, `scp`, `sspm`, `spmfw` during porting.
   **LK is patched since 2026-12-08** (both slots, VCOM EEPROM fix, `docs/m4-display-safety.md` F10):
   `lk_a` sha256 `b344d374…`, `lk_b` `f4a6c81a…`; originals in `dumps/2026-12-06/full/lk_{a,b}.bin`
   (`tools/lk_vcom_patch.py check|unpatch`). The eMMC write-protects the **active** slot's LK (write protection
   violation, `ro` = 1): an LK can only be written while the other slot is active.
5. Boot loop = LK's persistent dm-verity state (`docs/boot-flow.md`), fixed 2026-12-06. **Any watchdog
   reset re-arms it** (e.g. a test kernel that hangs). Recovery: `01 00 00 00` → `para`+0x1000 via mtkclient
   (LK then clears the state itself), or hold the right-most soft key at power-on.
6. **EPD PMIC voltages are dangerous for the panel**: never drive TPS65185 or the
   source drivers with guessed timing/voltages; keep VCOM at the stored −2840 mV (this reader's value; every panel
   has its own). The kernel takes it from the reader's `vcom` partition and only if the boot loader set the same; never
   build a value in again. Packages up to v1.2.0 still have it built in: not for other readers (`docs/installer.md`).
   A panel left powered with DC bias can be permanently damaged.
   Driver debugfs (`/sys/kernel/debug/eink_debug/`): never write `vcom`, `wf_ota`, `waveform`, `dc_balance`,
   `frame_data`; image settings (contrast, anti_flicker, …) only after reading the handler (`docs/eink-driver.md`).
7. Privacy: never commit dumps, `hwparam.json`, NV partitions, `eink_key` or the waveform.
