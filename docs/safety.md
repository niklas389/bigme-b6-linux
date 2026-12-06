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
3. **Experiment on the inactive slot only** (`boot_b`), keep slot A as working
   Android. Switch with `fastboot --set-active=b` / back to `a`.
4. **Never write** `preloader`, `lk`, `seccfg`, `nvram`, `nvdata`, `proinfo`, `otp`,
   `protect*`, `md1img`, `tee`, `gz`, `scp`, `sspm`, `spmfw` during porting.
5. Boot loop = LK's persistent dm-verity state (`docs/boot-flow.md`), fixed 2026-12-06. **Any watchdog
   reset re-arms it** (e.g. a test kernel that hangs). Recovery: `01 00 00 00` → `para`+0x1000 via mtkclient
   (LK then clears the state itself), or hold the right-most soft key at power-on.
6. **EPD PMIC voltages are dangerous for the panel**: never drive TPS65185 or the
   source drivers with guessed timing/voltages; keep VCOM at the stored −2840 mV.
   A panel left powered with DC bias can be permanently damaged.
   Driver debugfs (`/sys/kernel/debug/eink_debug/`): never write `vcom`, `wf_ota`, `waveform`, `dc_balance`,
   `frame_data`; image settings (contrast, anti_flicker, …) only after reading the handler (`docs/eink-driver.md`).
7. Privacy: never commit dumps, `hwparam.json`, NV partitions, `eink_key` or the waveform.
