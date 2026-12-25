# GPL source request to Bigme (draft, 2026-12-08)

Status: **draft, not sent**. The owner fills in the bracketed fields and sends it from their own account
(Bigme support / the contact address in the device's legal notices). Keep a copy of the sent mail and
the date here (no personal data in git).

Why (docs/porting-options.md "Assessment after V1"):
- Rebuild the same 4.19 kernel with `DEVTMPFS`, `FHANDLE`, `VT`, `USER_NS` → systemd distributions
  (Debian, Arch) on the reader, every driver we use kept.
- Mainline research: the e-ink driver source documents the waveform format and its "decryption", the
  software TCON timing and the TPS65185 sequence (today: reverse engineering); the connsys WiFi driver
  source (GPL modules) is the only reference for WiFi on this SoC.
- Not covered by the GPL and therefore asked as a courtesy only: LK (bootloader), waveform data,
  `fuelgauged` / Android userspace.

---

**Subject:** Request for GPL source code – Bigme B6 (Linux kernel 4.19.191 and kernel modules)

Hello Bigme team,

I own a Bigme B6 e-reader [serial number / purchase date, optional]. Its firmware
[version from Settings → About] contains the Linux kernel, which is licensed under the GNU General
Public License version 2, and kernel modules licensed under the GPL or dual BSD/GPL.

Under sections 3 and 6 of the GPL v2, I am asking for the complete corresponding source code of these
parts of the firmware installed on my device:

1. The Linux kernel image in the `boot` partition. The kernel reports:
   `Linux version 4.19.191 (nobody@android-build) … #9 SMP PREEMPT Wed May 13 21:48:28 CST 2026`.
   This includes all drivers built into it, in particular the e-ink display driver (`mediatek,eink`,
   `/dev/mtk_disp_mgr` e-ink extensions, waveform handling), the LM3630A frontlight driver, the
   FT5x46 touch driver (`fts_ts_b6`), the `xrz` drivers (pen digitizer, pen charger, hall sensor),
   and the device tree sources for the B6 (base DTB and DTBO).
2. The kernel configuration (defconfig) used for this build.
3. The kernel modules in `/vendor/lib/modules`: `wmt_drv`, `wmt_chrdev_wifi`, `wlan_drv_gen4m`,
   `bt_drv_connac1x`, `connfem`, `gps_drv`, `fmradio_drv_mt6631`, `mt6357-accdet`, `met`,
   `trace_mmstat` (GPL or "Dual BSD/GPL" according to their module information).
4. The scripts used to control compilation and installation of the kernel and these modules (build
   scripts, toolchain version), as the GPL requires.

A download link (for example a Git repository or an archive) is ideal. If you also publish the
bootloader (LK) source or documentation of the waveform file format, I would be grateful, though I
understand these are not covered by the GPL.

I use the device with my own Linux system and want to rebuild the kernel with a few additional
configuration options; I do not plan to redistribute your firmware.

Thank you,
[Name]
