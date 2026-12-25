# Porting options

| # | Approach | Display | Suspend / battery | WiFi | Effort | Verdict |
|---|---|---|---|---|---|---|
| 1 | Chroot Linux userland inside Android | Android | Android | Android | evening | works, but not "Linux on the device" |
| 2 | **Stock kernel + own rootfs** (pmOS downstream style) | stock built-in driver, needs ioctl RE | stock vendor PM | needs MTK WMT userspace daemons (libhybris / container) | medium–high | **current plan** |
| 3 | Halium (Droidian / Ubuntu Touch) | Android HAL via libhybris; e-ink update logic may live in Bigme framework → may not refresh correctly | stock | via HAL | high | fallback if #2 stalls on WiFi |
| 4 | Mainline kernel | needs new DRM e-ink driver + waveform engine | MT6765 mainline lacks suspend, fuel gauge, connsys | missing | years | not practical now |

## Approach 2 — plan

1. Extract vendor/odm/system_ext from `super.bin` (`tools/collect_vendor.sh`).
2. Identify the e-ink userspace API: grep for `/dev/` paths and ioctl usage in
   the files listed in `eink_files.txt`; disassemble the user (hwcomposer / service).
3. Build a minimal initramfs (busybox, USB gadget networking via configfs /
   `CONFIG_USB_CONFIGFS`) and repack `boot_b` with stock kernel + DTB.
   Boot it from the **inactive slot** so slot A stays a working Android.
4. From the shell: copy `eink_key`, trigger a test update via the ioctl interface.
5. Then: rootfs (Alpine/pmOS), framebuffer/compositor glue, touch, frontlight, WiFi.

Stock kernel features relevant for a Linux userland (certain, from `analysis/kernel-4.19.191.config`):

| Available | Missing | Consequence |
|---|---|---|
| `USB_CONFIGFS`, `USB_CONFIGFS_RNDIS`, `USB_CONFIGFS_F_FS` | `USB_CONFIGFS_NCM` | USB networking via RNDIS |
| `BLK_DEV_INITRD`, `EXT4_FS`, `FB`, `ION` | `DEVTMPFS`, `VT` | `/dev` via mdev/mdevd on tmpfs; no VT console |
| `CGROUPS`, `NAMESPACES`, `PID_NS`, `SECCOMP` | `FHANDLE`, `USER_NS`, `AUTOFS4_FS` | **systemd not usable** → OpenRC/busybox init (Alpine / postmarketOS openrc) |
| `ANDROID_BINDER_IPC`, `SUSPEND`, `PM_WAKELOCKS` | | libhybris / Android container possible; suspend via `/sys/power/state` |

Changing these would require rebuilding the kernel, i.e. the GPL source.

## Mainline status (December 2026)

- Community MT6765 forks: adomerle (archived) → evilMyQueen, TheKnightSky,
  EvilSoCute, fenolftalein-mamir; `haretic/android-kernel-mt6765-rabbitr1`
  (Linux 7.1, rabbit R1, untested on device); `gitlab.com/Helio-P22/linux-mainline` (not assessed).
- postmarketOS MT6765 table: display via SimpleFB only, no GPU, I²C partly
  broken, regulators partial, fuel gauge missing, suspend/CCI/SVS/CPU idle missing,
  connsys (WiFi/BT) missing.
- Fragmented, nothing upstream.

## GPL

The e-ink driver is linked into the kernel image, so it is part of the GPL-2.0
work and source can be requested from Bigme. Not covered: waveform data,
`eink_key`, vendor userspace / Android framework. Enforcement is up to kernel
copyright holders. Request it, but do not depend on it. (Not legal advice.)

## Side effect for the Android battery project

The e-ink panel is fed through MediaTek's DSI/CMDQ display path and frames are
computed on the CPU. `cmdq_wake_lock` may therefore be required for refreshes,
and CPU frequency spikes may come from the eink worker threads rather than the
governor. Verify before suppressing these in the Magisk module. (Hypothesis.)

## Newer kernel vs. stock 4.19 (assessment 2026-12-06)

Porting the binary driver is impossible (built-in, tied to 4.19 internals and to
MediaTek's fbdev "videox" stack, which has no mainline equivalent). A newer
kernel means **re-implementing** the Bigme parts:

| Part | Work on mainline | Effort |
|---|---|---|
| LM3630A frontlight, ICN6211 bridge, FT5x46 touch | existing drivers + DT | small |
| TPS65185 / SYV776A EPD PMIC | small new regulator driver | small |
| Pen digitizer (`xrz_ws8100`, SPI) | protocol reverse engineering | medium |
| Waveform `.awf` + "decryption" | reverse from kernel/LK disassembly | medium |
| Software TCON (CPU waveform engine → DSI frames at 85 Hz, region tracking, temperature) as DRM driver | no upstream precedent for a CPU-driven EPD TCON | large (months) |
| MT6765 SoC gaps: DSI on mainline, suspend, regulators, fuel gauge, connsys WiFi | shared with all MT6765 mainline work | large |

Middle option: GPL source of the 4.19 tree would allow rebuilding the *same* kernel
with `DEVTMPFS`/`FHANDLE`/`VT`, which removes the userland limits without any port.
Note: 4.19 LTS reached end of life in December 2024 — no upstream security fixes.

## Mainline: realistic odds (estimate 2026-12-06, guesses)

Constraint: all code is written without the hardware; every iteration needs a test
on the device and logs back. No UART access known yet (makes early kernel bring-up blind).

| Milestone | Estimated chance | Main risk |
|---|---|---|
| Mainline kernel boots to a USB shell (existing MT6765 fork + B6 DTS) | ~60 % | no early console without UART; LK/DTB handoff quirks |
| Touch, frontlight, EPD PMIC, charging status | ~50 % | regulator/I²C gaps in the SoC fork |
| E-ink image on the panel (DSI → ICN6211 → software TCON, basic GC16/DU) | ~35–45 % (was 25–35 %, see update below) | mainline MT6765 DSI; `.awf` waveform format; panel damage risk |
| Daily-usable (suspend with real standby, WiFi, battery gauge) | <15 % near-term | SoC-level work shared with the whole MT6765 community |

Prerequisite that would raise all numbers: a UART console (test pads on the board).

### Update 2026-12-06: what the stock-driver work changed

From the first panel updates from our own Linux (`docs/eink-driver.md`):
- The stock data path is now known (strong evidence): Y8 image → CPU computes the waveform frames
  (29 for mode 0x04, 75 for 0x01; 3 threads, `calc_wavedata_5bit_8data`) → plain display frames every
  ~12 ms over DSI → ICN6211 → panel. A classic software TCON, like the reMarkable 2; the open re-implementation
  "waved" for that device shows it can be done without a vendor driver (from memory, not checked).
- TPS65185 handling is visible: power-up sequence with power-good check, power-down = reg 1 ← 0x6f.
  VCOM is stored in the PMIC's non-volatile memory, so a mainline driver need not program it.
- The running stock driver is a **reference**: same image, mode and temperature can be compared frame by
  frame with a re-implementation, with debug logs — this lowers the panel-damage risk.
- Unchanged: `.awf` waveform format and "decryption" not understood; MT6765 SoC gaps (DSI, suspend, WiFi,
  fuel gauge) unchanged.
- Practical consequence: path 1 (stock kernel + own userland) now works for the display as well, so mainline
  is a later, optional project rather than a prerequisite.

## Replacing Android and the bootloader (assessment 2026-12-06)

| Level | What | Feasibility | Risk |
|---|---|---|---|
| 1 | **Android userland gone**, MediaTek boot chain (preloader → ATF/TEE → LK) kept. Linux rootfs on eMMC (`userdata` or in place of `super`); slot A keeps Android as fallback until Linux is good enough | realistic; our initramfs already runs without Android. Open on the stock kernel: suspend, WiFi/BT (MediaTek firmware + helper daemons), battery, touch — mostly configuration (strong evidence for display/touch/frontlight, guess for WiFi) | low; full backup + mtkclient restore path |
| 2 | **U-Boot as user-facing bootloader, chainloaded by LK**: LK loads U-Boot from `boot_x` as if it were a kernel; U-Boot boots mainline kernels from ext4 (extlinux, boot menu). Same idea as lk2nd on Qualcomm | feasible; needs MT6765 support in U-Boot (eMMC, clocks, USB) — not upstream as far as known (guess), derivable from MT8183-class code | low: no write to `lk`/`preloader`; failed slot falls back to the other one. LK quirks remain (orange pause, dm-verity state) |
| 3 | **Replace LK** with U-Boot | preloader stays in any case: it does DRAM init, a closed MediaTek blob, no open DRAM init for MT6765 (strong evidence). ATF/TEE stay (mainline needs PSCI). U-Boot in `lk` possible in principle (SBC off) | high; protected partition (`docs/safety.md`), LK also hands the e-ink waveform to the stock kernel and handles charging. Only `lk_b`, only with a tested BROM/mtkclient rescue |

Recommendation: level 1 now (Linux rootfs on the stock kernel, Android as fallback for a while);
level 2 if the mainline port happens; level 3 only if LK permanently gets in the way.

## Root filesystem: proposal (2026-12-06, decision open)

Today everything runs from the initramfs in `boot_b` (RAM). A persistent root filesystem needs a place on the
eMMC and a distribution. The initramfs would then mount it and `switch_root` into it; einkd/einkterm/einkkbd
move into the rootfs.

### Where

eMMC 58.2 GiB; `super` 12 GiB (slot A uses ~4.4 GiB), `userdata` 45.4 GiB (GPT, `dumps/2026-12-06/full/gpt.bin`).

| Option | Android afterwards | Risk / effort |
|---|---|---|
| **1. Split `userdata` in the GPT** (e.g. 15 GiB Android + 30 GiB `linux`) | usable after one factory reset (Android formats its smaller `userdata`; current Android data is lost once) | GPT edit; recovery = write back the saved `gpt.bin` via mtkclient. Android finds `userdata` by name (strong evidence), size from the GPT |
| 2. Whole `userdata` for Linux | **must not be booted any more**: Android cannot mount/decrypt `/data` and offers a factory reset, which would wipe the Linux rootfs (strong evidence) | simplest; slot A becomes useless as a fallback |
| 3. New logical partition in `super` (~7 GiB free) | unchanged, keeps its data | writing `super` is on the never-write list (`docs/safety.md`); needs dm-linear in our initramfs; an Android OTA may rewrite `super` |
| — Image file inside Android's `/data` | — | not possible: `/data/media` is file-based encrypted (Android 14) and the device is not rooted (strong evidence) |

### Which distribution

| Distribution | Init | On the stock 4.19 kernel |
|---|---|---|
| **postmarketOS / Alpine** (musl, apk) | OpenRC, mdev/eudev | made for downstream Android kernels; small; works without devtmpfs (as our init does) (strong evidence) |
| Debian (glibc, apt) | sysvinit-core possible | runs (glibc supports 4.19); large package set; systemd-free setup needs care |
| Arch Linux ARM (glibc, pacman) | systemd | **systemd does not start**: kernel lacks `DEVTMPFS` and `FHANDLE` (certain, kernel config); needs a rebuilt kernel (GPL source) or mainline. Status of the Arch Linux ARM project: to be checked |

### Decision (owner, 2026-12-06)

Split `userdata` (Android stays usable after its one-time reset; a factory reset there no longer touches Linux),
`super` kept, distribution **Alpine edge**. Split done (`docs/partitions.md`).

### Recommendation

Option 1 (split `userdata`) + postmarketOS/Alpine now; Arch once a kernel with devtmpfs/FHANDLE exists.
Open questions for the owner: keep Android usable as a fallback (→ 1) or not (→ 2)? Is the current Android data
worth backing up first (`adb pull /sdcard` works without root)? Distribution?

## Assessment after V1 (2026-12-08): mainline, distribution, Android removal

The owner (2026-12-08): how far does mainline get with what we actually use; a distribution they know (Debian,
Arch) with KOReader and more UI tooling; remove Android and simplify the boot ("on -> U-Boot -> Linux").

### What V1 uses from the stock kernel and from Android, and the mainline state

| Function in use | Stock interface today | Mainline | Confidence |
|---|---|---|---|
| E-ink output, modes Fast/A2/HD/Regal, GC16, anti-flicker, clean | built-in driver: `/dev/mtk_disp_mgr`, ION, debugfs; CPU waveform engine; Regal needs Bigme's `eink_key` | MT6765 DSI reported working with the mt8183 driver (pmOS wiki); ICN6211 bridge upstream; **TPS65185 driver missing; waveform engine missing; `.awf` format and its "decryption" not understood**; Regal is Bigme-licensed and would be lost | DSI: moderate; rest strong |
| Touch + 5 soft keys | `fts_ts_b6` (vendor FT5x46 driver; soft keys come from the touch controller) | `edt-ft5x06` family; the soft-key reports need a check/patch | guess |
| Power key, RTC | MT6357 PMIC keys / RTC | MT6357 support in mainline mfd/keys (RTC: to check) | strong (keys), guess (RTC) |
| Frontlight (2 channels) | `/dev/lm3630a` ioctls | `lm3630a_bl` (two backlight devices) | strong |
| Battery % | `fuelgauged` (Android GM3.0 blob, chroot) | no MT6357 gauge; only a voltage-based estimate | strong |
| Charging, USB status | mt6370 / RT9465 drivers | MT6370 charger upstream; RT9465 unknown | moderate |
| WiFi | connsys modules + `wmt_loader`/`wmt_launcher` (Android blobs) | **none for MT6765 connsys** | strong |
| Suspend (real standby) | SPM deep idle, 26 MHz off | **broken** on MT6765 mainline (CCI, SVS, idle states) | moderate (pmOS wiki) |
| USB gadget (serial, network, MTP) | musb + configfs/FunctionFS | musb glue for MT6765: unknown | guess |
| eMMC, timers, I2C, GPIO | stock | partly working in the community forks | moderate |

Result: a mainline kernel can plausibly reach a USB shell, touch, keys and frontlight. The three things that
make it an e-reader are each a large open project: the e-ink engine (+ `.awf`), suspend, and WiFi; the battery
percentage becomes an estimate. The earlier odds stand (daily-usable < 15 % near-term, guess); nothing in V1
reduced the SoC-level gaps. Mainline is a research track, not a replacement for the stock kernel.

### Distribution on the stock kernel

The blocker is the kernel config, not the distribution (certain, `analysis/kernel-4.19.191.config`): no
`DEVTMPFS`, no `FHANDLE` -> **systemd and modern udev do not run**.

| Option | Works on the stock kernel? | KOReader | Notes |
|---|---|---|---|
| Alpine (now) | yes | our package | musl; small |
| **Debian with sysvinit-core** (or runit), `/dev` by busybox mdev/mdevd as now | yes (glibc supports 4.19) | official KOReader `.deb` (arm64) + our port overlay | apt, large package set; no udev/systemd |
| Arch Linux ARM | no: systemd is mandatory | AUR | needs a rebuilt kernel (see below) |
| PocketBook-style vendor Linux | — | — | PocketBook's firmware is its own embedded Linux (no package manager), nothing to adopt |

**What unblocks Debian/Arch with systemd: the GPL source of the 4.19 kernel.** Rebuilding the *same* kernel with
`DEVTMPFS`, `FHANDLE`, `VT`, `USER_NS` keeps every driver we use and removes the userland limits. Request it
from Bigme (the e-ink driver is built in, so it is part of the GPL work); not in our hands.

### Removing Android, simplifying the boot

- Android is no longer in the runtime path: the Android blobs we still use (fuelgauged, connsys daemons, firmware,
  connsys modules) are copied into our rootfs (`/opt/android`, `rootfs/android-chroot.sh`) (certain).
- Today's boot: power -> BROM -> preloader -> LK -> stock kernel + our initramfs (`boot_b`) -> Alpine.
  Android only shows up as slot A, LK's AVB "orange" pause and the slot metadata.
- **"On -> U-Boot -> Linux" is not possible**: the preloader (DRAM init, closed MediaTek blob) and ATF stay
  (strong evidence). U-Boot could only replace or follow LK; no MT6765 support in upstream U-Boot was found
  (guess). Chainloading U-Boot from LK adds a stage; it only pays off for mainline kernels. Replacing LK loses
  fastboot (our flashing and rescue path) and touches the protected `lk` partition.
- What removal gives realistically, with low risk:
  1. Retire slot A (Android): free `super` (12 GiB) and Android's `userdata` (15 GiB) for Linux; the power
     menu's "Reboot to Android" goes. Requires lifting "never write super" in `docs/safety.md` (the owner'
     decision) and the full dump + mtkclient restore path (exists).
  2. Use the freed slot A as the **test slot** for kernel experiments (rebuilt 4.19 or mainline), with slot B
     (V1) as the fallback: LK falls back to the other slot when one fails.
  3. Optionally boot without the initramfs (its jobs move into the rootfs init); saves little.
  The LK stage, its orange-state pause and fastboot remain.

Sources: postmarketOS wiki "MediaTek Helio P35 (MT6765)", u-boot `doc/README.mediatek` (via web search 2026-12-08).

### Decisions (owner, 2026-12-08)

1. Request the GPL source (draft: `docs/gpl-request.md`, the owner sends it).
2. Stay on Alpine until a real switch path exists (rebuilt kernel or mainline).
3. Retire slot A (Android); writing `super` allowed. Recovery paths are untouched: fastboot lives in LK
   (`lk_a`/`lk_b`), BROM/mtkclient in the SoC ROM; `super` only holds Android's system images (certain).
4. Slot A becomes the test slot for mainline research; slot B (V1) stays the working system.

### Plan: retiring slot A (each device-changing step approved when it runs)

1. Guard rules: `.claude/settings.json` moves `super`, `boot_a`, `dtbo_a`, `vbmeta_a`/`_system_a`/`_vendor_a`
   from deny to ask; CLAUDE.md and `docs/safety.md` change "never flash slot A" to "slot A = test slot".
   `preloader`, `lk*`, `seccfg`, `nv*`, `proinfo`, `otp`, `protect*` stay denied.
2. Power menu: "Reboot to Android" becomes **"Slot A"** (`b6-power slot-a`), the owner 2026-12-08: kept so the
   test slot can be started from the UI; later the test system gets its own switch back to slot B. **Done**
   (needs a rootfs rebuild or deploy to reach the device).
   Guard rules (step 1), formatting `super`/`userdata` (steps 3, 4; labels `b6test`, `b6scratch`): **done 2026-12-08**. `userdata` (step 4): the owner 2026-12-08: extra test space for now.
3. `super` (p42, 12 GiB): ext4, label `b6test`: root filesystem for mainline test kernels.
4. Android's `userdata` (p47, 15 GiB): ext4 for Linux (use to decide: data/books, or more test space).
5. Test slot procedure: test images to `boot_a` (AVB footer as for `boot_b`), slot A active; first prove that
   LK falls back to slot B after a failing boot (tries count, `b6slot`), with a deliberately failing image.
   Until then the way back is: right-most soft key at power-on → fastboot → `fastboot set_active b`.
   Risk: a hanging test kernel ends in watchdog resets, which re-arm LK's dm-verity state (boot loop of
   2026-12-06; fix in `docs/boot-flow.md`).

### Without the GPL source: reverse engineering (2026-12-08)

Starting position (certain unless marked):
- The stock `Image` has full kallsyms (61761 symbols, 174 with "eink"), read from our running Linux; the
  e-ink ioctl ABI is known because einkd uses it (`docs/eink-driver.md`).
- `CONFIG_MODULES=y`, `MODVERSIONS=y`, `# CONFIG_MODULE_SIG is not set` → **our own kernel modules can load**
  into the stock kernel (vendor connsys modules already do), built against 4.19.191 with this config. The
  symbol CRCs are not in kallsyms; they must come from the image's `__kcrctab` section or the vendor `.ko`
  files' `__versions` (strong evidence for the approach, untested).

| Path | Gives | Cannot give | Effort | Confidence |
|---|---|---|---|---|
| A. Own modules for the stock kernel | new drivers/fixes (e.g. backlight-class wrapper, gauge in kernel) | `DEVTMPFS`, `FHANDLE`, `USER_NS`, `VT` are core code, not modules → systemd stays blocked | small–medium | strong evidence |
| B. Rebuild 4.19 from another vendor's public MT6765 GPL tree + our DT; Bigme-only drivers rewritten from disassembly | own config (systemd → Debian/Arch), every fix possible | — | large: the e-ink driver is the bulk; LM3630A and FocalTech touch are small (public drivers, known ABI) | moderate; a matching public MT6765 4.19 tree: guess, to check |
| C. Mainline | long-term | suspend, WiFi, gauge (see above) | very large | — |

The e-ink reverse engineering (waveform format and "decryption", update/TCON path, TPS65185 sequence) is the
same work for B and C, so it is not lost if the source arrives later or the target changes. Order:
1. **Done 2026-12-08** (`tools/awf_dump.py`, format in `docs/eink-driver.md`): `decrypt_waveform` (kernel and LK) → a host tool that decodes our `waveform` partition copy; self-contained
   and checkable (sane tables, mode count matches the driver's modes). Output never committed.
2. The update path (`eink_pre_process`, frame generation, DSI commit) decompiled into a written spec. **Largely done 2026-12-08**
   (`docs/eink-driver.md` "Output path to the panel"): the display engine is a plain DSI scanout of CPU-built
   frames (432×1089 RGB888 @ 85 Hz, 4 px per clock in byte 1, control lines in byte 2), so the "software TCON"
   needs no special hardware. TPS65185 sequence: read 2026-12-08 (Rockchip EBC driver, public GPL reference).
   Temperature source, idle frame, DC handling and index packing: read 2026-12-08. Next: a side-by-side trace on
   the stock kernel (own read-only module: modules load unsigned) before any own code powers the panel.
   This raises the odds for "e-ink image on mainline" (earlier 35–45 %) to roughly 55–65 % (guess); the
   SoC-level gaps (suspend, WiFi, gauge) are unchanged.
   **Trace module run on the device 2026-12-08: the spec matches the stock driver** (frame encoding, control
   lines, waveform use, TPS65185 sequence; `docs/eink-driver.md` "Observed on the device").
3. **Reference generator done 2026-12-08** (`tools/eink_frames.py`): index map + waveform table → DSI frames,
   byte-exact against all four captured updates and, independently, against a known-image capture (grey ramps
   A→B, all 512 old/new level pairs; `docs/eink-driver.md` "Frame model"); temperature range rule settled.
   Then code that drives the panel, checked against the stock driver's observed behaviour (TPS65185
   register sequence, timing) before the first real run (panel safety, `docs/safety.md`).
Legal: reverse engineering for interoperability is permitted for the owner of a copy under the EU Software
Directive, Art. 6 (strong evidence, not legal advice); waveform data and `eink_key` stay unpublished anyway.

**Path C chosen (owner, 2026-12-08):** recent kernel.org kernel; work and results in `docs/mainline.md`
(M1 reached the same day).

### Trace module `kmod/b6trace` (2026-12-08; loaded twice, unloaded cleanly, no oops)

Read-only kprobe module for the stock kernel. It changes no driver state, only records:

| Probe | Records |
|---|---|
| `papyrus_hw_setreg`, kretprobe `papyrus_hw_getreg`, `papyrus_hw_power_req` (TPS65185 copies, found from `tps65185_module_power_on` minus a fixed offset, code words checked) | TPS65185 register traffic |
| `set_eink_power_state`, `pinctrl_select_state` | power state, pin states (name) |
| `write_rdma` / `write_rdma_idle_frame` | frame number + copy of the frame buffer (`frame % 10`, idle = 11) |

Output: debugfs `b6trace/events` (text), `b6trace/frames` (32-byte header `B6FR` + buffer), `b6trace/ctl`
(`arm N` = capture the next N frames, `disarm`, `clear`). Parameter `max_frames` (default 64, ~90 MB vmalloc).

Build: `kmod/build.sh` (prerequisites in its header). Findings while building (certain unless marked):
- vermagic `4.19.191 SMP preempt mod_unload modversions aarch64`. CRCs: `tools/ksymvers.py` reads the image's
  PREL32 `__ksymtab` (12533 exports) and the `__kcrctab` directly behind it. All 547 CRCs the vendor modules
  import match.
- **Vanilla 4.19.191 headers do not fit**: `struct module` is 0x340 bytes there, 0x3c0 in all vendor modules
  (init reloc 0x170, exit 0x368). The Android common tree (tag `ASB-2021-06-05_4.19-stable`, 4.19.193,
  SUBLEVEL set to 191) plus `kmod/android-4.19-b6-module-layout.patch` (0x50 bytes of vendor fields before
  `exit`, no KABI reserves 3/4) gives the exact layout. The padding position is inferred from the two
  relocation offsets (strong evidence; only name/init/exit are set by a module, so fields in between are never
  written by us). `tools/ko_layout.py` checks it on every build.
- Offsets of `struct kprobe`/`kretprobe`/`kretprobe_instance` used by the module agree with the stock
  `register_kretprobe` / `pre_handler_kretprobe` disassembly. `struct file_operations` agrees with the vendor
  `gps_drv.ko` relocations. `pinctrl_state.name` at +16 agrees with `pinctrl_lookup_state` (all certain).

Analysis: `tools/b6trace_check.py frames --events events [--pgm dir]` checks each frame against the spec:
- byte 2 against the control template computed from the DT timing (`init_eink_ctrl_data_std`);
- byte 0 must be zero;
- drive values only inside the data window, no value 3;
- idle frames all zero.

Procedure (each load approved by the owner): copy the `.ko` to the device, `insmod b6trace.ko`, `echo arm 40 >
ctl`, trigger one GC16 and one DU update, copy `events`/`frames` to `work/device/`, `rmmod`. Risk: a bug in
a probe handler can oops the kernel. A watchdog reset re-arms the dm-verity loop. Recovery: right-most soft
key at power-on or `01 00 00 00` to `para`+0x1000 (`docs/boot-flow.md`).
