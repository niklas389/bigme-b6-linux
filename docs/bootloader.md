# Bootloader (LK) and boot loop

Source: `lk_a.bin` strings and image headers, `boot_a.bin` tail.

## Facts

| Finding | Confidence |
|---|---|
| `lk_a` contains images `lk`, `cert1`, `cert2`, `lk_main_dtb`, `cert1`, `cert2` → LK is signed for MediaTek secure boot | certain (that certs exist); whether the preloader enforces them = unknown |
| Product string `k65v1_64_bsp` (MediaTek reference board name) | certain |
| AVB states implemented: green, yellow, orange, red. Yellow = locked with a **user-provided key** ("Your device has loaded a different operating system", "Cannot get custom public key") | strong evidence |
| Fastboot commands: `getvar`, `download:`, `flash:`, `erase:`, `continue`, `reboot-*`, `flashing lock/unlock/get_unlock_ability`, `oem key`, `oem lks`, `oem p2u`, **`oem dump_pllk_log`**, `oem off-mode-charge`, `oem get_socid`, `oem scp_status`, `oem printk-ratelimit` | certain (strings) |
| `fastboot boot` (RAM boot) | **broken in this LK build** (2026-05-09): LK accepts download + `boot`, then `boot image is NULL` → `panic (caller 0x48021753): boot image decapsulate fail!` → reset. The fastboot `boot` handler (`0x48021724`) copies the v2 header (1660 bytes) and calls the decap routine `0x4803f6b4`, which looks up named load buffers `"boot"`/`"vendor_boot"` (`0x48040490`) that only the normal boot path registers. Fails for any image, stock included (strong evidence; stock not tested). Source: expdb read right after test 2, `work/device/2026-12-06_expdb2_changed.strings` |
| `boot_a` has an AVB hash footer (`AVBf` at the end, vbmeta after image data). Repacked images have none → only bootable while unlocked (orange state) | certain |

## Device check 2026-12-06 (Android + fastboot, read-only)

Source: `tools/device_check.sh` (adb and fastboot), `adb shell getprop`, `fastboot oem dump_pllk_log`
(logs in `work/device/`, local only). Android had been factory-reset by the owner just before (SystemUI crash loop).

| Finding | Confidence |
|---|---|
| Build `Bigme_V1.020260513` (2026-05-13), kernel `#9 … May 13 2026`; model string `HiBreak`, product `k65v1_64_bsp` | certain |
| Active slot **A**, `slot-successful:a yes`, `slot-successful:b no`, `slot-retry-count a/b = 1/0`, neither unbootable | certain |
| Locked: `unlocked: no`, `secure: yes`, `verifiedbootstate green`, `vbmeta.device_state locked` | certain |
| `ro.boot.veritymode = eio` → dm-verity had detected corruption earlier and the device now runs in EIO mode; fits the SystemUI crashes. Cause unknown | strong evidence (meaning) |
| `ro.boot.bootreason = PowerKey` for the Vol-Down boot | certain |
| `adb reboot bootloader` reaches LK fastboot as USB `0e8d:201c` | certain |
| `version-bootloader: k65v1_64_bsp-6a8a9742fa7-20260509192048` (LK built 2026-05-09) | certain |
| GPT names the eMMC boot areas `preloader_a` / `preloader_b` (256 KiB each as seen by LK) | certain |
| `fastboot oem dump_pllk_log` works but truncates every output chunk (characters lost mid-line) and returns the **current** boot's log, not the failed one → not useful for the loop | certain |
| `max-download-size 0x8000000` (128 MiB) | certain |
| A/B slot metadata = AOSP `bootloader_control` (`BCAB`) in **`para` at 0x800**: suffix `_a`, slot A `0x9f` (prio 15, tries 1, successful), slot B `0x0e` (prio 14, tries 0, not successful) — matches `fastboot getvar`. Fallback to slot A without fastboot: `mtk w para dumps/2026-12-06/full/para.bin` | certain (layout); fallback untested |
| **LK enforces tries/successful (corrected 2026-12-06):** every boot of a slot not marked successful decrements `tries_remaining`; at 0 LK marks it unbootable and boots the other slot. `fastboot --set-active=b` sets B to tries 7 (read back 6 after one boot). Seen: after a plain `reboot` of our Linux with B at tries 0, LK booted A (`fastboot getvar slot-unbootable:b` = yes). Earlier "B always boots" was wrong: all those boots followed a `set-active`/flash. Fix: `b6slot mark` in init (successful = 1, tries = 1, like AOSP libboot_control) | certain (counter, fallback); strong evidence (set-active value) |
| `fastboot getvar current-slot` right after `--set-active=b` still showed `a` and `slot-unbootable:b: yes`, yet the following `fastboot reboot` booted B: getvar values are not refreshed until reboot | certain (observed once) |
| `androidboot.bootreason=lk_crash` on both the fallback boot (A) and the next normal boot (B); the LK log in `expdb` shows no assert/panic. Probably LK's name for the preceding watchdog reset from a kernel `reboot` | guess |
| After the `userdata` split a fallback to A ends in recovery "Can't load Android system" until Android's (smaller) `userdata` is formatted. Factory reset there formats only p47 `userdata`, not p50 `linux` (done 2026-12-06, Android boots with 14 GiB `/data`) | certain |
| `fastboot flashing get_unlock_ability` = 16777216 (allowed); **`fastboot flashing unlock` done 2026-12-06** after on-device key confirmation → `unlocked: yes` | certain |

## Buttons (confirmed by the owner 2026-12-06)

- "Vol-Down" in these docs = the **right-most key of the soft-button bar below the screen**. Holding it during
  power-on avoids the loop and boots Android.
- Recovery from a stuck state (e.g. mtkclient DA still running): hold Power until the device resets, then hold that key.

## Boot loop after unlocking

Symptom: device loops unless Vol-Down is held (earlier also: hangs on cold boot unless USB is connected).

### Observed on 2026-12-06 (host side, USB connected, no buttons)

Source: host kernel log, 120 enumerations over ~30 min (`work/device/2026-12-06_coldboot-loop_host-usb.log`, local only).

| Finding | Confidence |
|---|---|
| Only `0e8d:2000` "MT65xx Preloader" ever enumerates; no LK fastboot (`0e8d:201c`/`18d1:*`), no adb/MTP | certain |
| Fixed cycle of ~30.3 s: preloader up 2.8 s → off 5.5 s → preloader up 2.8 s → off 19.1 s → repeat | certain |
| Each preloader window ends after ~2.8 s → normal preloader USB-handshake timeout, then it continues booting | strong evidence |
| Two resets per cycle: the 5.5 s gap is too short for a kernel boot (reset in LK or very early); the 19 s gap may reach LK/kernel before a reset | guess — needs the pllk/expdb log |
| Host: `cdc_acm` binds interface 1.0 as `/dev/ttyACMn`, interface 1.1 fails (-22, harmless). On this host the ESP32 debug unit takes `ttyACM0` | certain |

Earlier diagnosis (Android project): preloader waiting in a BROM/USB handshake.
The observation above contradicts a *hang* in the handshake: the preloader times out and the device resets later.
The preloader lives in the eMMC boot partition and is signed; not patchable.

### expdb log analysis (2026-12-06, first pass)

Source: `expdb` from the full dump of 2026-12-06, taken after ~30 min of looping (strings in
`work/device/2026-12-06_expdb.strings`, local only). `expdb` is a ring buffer with ~28 boot records;
lines from different boots interleave, so mapping a line to "the current loop" is not certain.

| Finding | Confidence |
|---|---|
| Bootloader was **relocked** by the owner after unrooting; loop persists while locked → unlocked state is not the cause | certain (owner) / strong evidence |
| Reset cause recorded by ATF: **hardware watchdog** (`RGU-ATF … HW_WDT`, "wait for system reset") at 22.1 s; next preloader: `BOOT_REASON: 4`, `RAM_CONSOLE detect abnormal boot wdt_status:0x6`, PMIC `[pmic_check_rst] AP Watchdog` | certain (for that record) |
| At the watchdog the CPU was in **32-bit SVC mode, pc 0x4804ce82, lr 0x4804cfbb** → inside LK (loaded at `0x48000000`, `[BLDR] jump to 0x48000000`) → LK image offset ≈ 0x4ce82 | strong evidence |
| Last ATF line before the hang: `unknown 32b LK SMC(0x82000400)` at 7.0 s | certain (that it is logged); causal link = guess |
| One LK record: AVB verify of boot OK (`avb_ret = 0`, `lock_state = 0x1`, 5.9 s verify time), then `[LK] check_ota_result = 0`, `[LK] ota-fail`, log ends | certain (record); whether it is a looping boot = unknown |
| A/B metadata: `slot_info priority = 15, 14`, `retry = 1, 0` → slot A preferred | strong evidence |
| Preloader build time `Nov 29 2023` | certain |

**pc/lr mapping** (`lk_a` from the 2026-12-06 dump; LK code at file offset 0x200, load address 0x48000000 —
verified: 395 absolute pointers hit string starts at that base vs ≤94 for other candidates; Thumb-2 code):

| Address | Function | Confidence |
|---|---|---|
| `0x4804ce78` (pc `…ce82`) | glitch-free read of the 13 MHz system timer at `0x10017008` (reads 3×, returns the consistent value) | strong evidence |
| `0x4804cfb0` (lr `…cfbb`) | `timeout_expired(start, ticks)` | strong evidence |
| `0x4804cfd0` / `0x4804d024` | busy-wait `udelay(us)` (×13 ticks) / `mdelay(ms)` (wrapper `0x4804d040`) | strong evidence |

So when the watchdog fired, LK was spinning in a busy-wait delay — i.e. inside some polling/retry loop that
ran for ~15 s. pc/lr only identify the delay primitive, not the loop that calls it (the outer return address
is on the stack, which is not logged; `mrdump … signature mismatched` → no RAM dump). The caller has to come
from the LK log of a looping boot.

Next: get the LK log of a looping boot — `fastboot oem dump_pllk_log` after a Vol-Down boot (LK keeps the
previous boot's pl/lk log in DRAM), or isolate the newest record in `expdb`. Then map the last LK message to
code. Earlier plan text: map pc/lr to an LK function (needs an ARM32/Thumb disassembler, e.g. `arm-none-eabi-binutils`, on
`dumps/2026-12-06/full/lk_a.bin`, load address 0x48000000 after the 0x200-byte MTK header — to verify),
and isolate the newest boot record in `expdb`.

### Diagnosis steps
1. Reproduce one failed loop, then boot with Vol-Down, `adb reboot bootloader`,
   and run `fastboot oem dump_pllk_log > pllk.log` (preloader + LK log).
2. Alternatively read `expdb` with mtkclient right after a failed loop (MTK stores boot logs there).
3. ~~`mtkclient gettargetconfig`~~ done, see below.

### mtkclient target config

Source: mtkclient `.state` file written during the partition dump (dumps were taken with mtkclient, confirmed by the owner).

| Field | Value | Confidence |
|---|---|---|
| hwcode | 0x766 (MT6765) | certain |
| flash | eMMC, 62 528 684 032 bytes, mode XFLASH (DA), `patched: true` | certain |
| SBC / SLA / DAA | false / false / false | certain (as reported by mtkclient's BROM query) |
| EPP, cert, memread/memwrite, cmdC8 | all false | certain |

Consequence: SBC disabled → the BROM does not verify the preloader signature, and the
preloader very likely does not verify LK (strong evidence; not tested). That makes the
"patch LK" fix option viable and keeps BROM access open for restore.

### Fix options
| Option | Works if | Cost |
|---|---|---|
| Patch LK (skip the check that loops) | the loop is in LK **and** SBC is disabled | low; LK can always be restored via BROM/mtkclient |
| Relock with own AVB key (`oem key`, yellow state) | the loop only happens in the unlocked path | every boot image must then be signed with that key (`avbtool`); risk of brick if done wrong — restore via mtkclient |
| Live with it | — | Vol-Down / USB at every cold boot |

Do not try any of these before the log from step 1 shows where the loop happens.

## Boot logo (2026-12-13)

`logo` = MediaTek logo container (`tools/b6_logo.py`: 512-byte header, 60 zlib images; image 0 = LK's boot logo,
38 = kernel logo, identical, 1072 × 1448 × 32 bit; round trip byte-exact on the dump; certain). New picture: Bigme
wordmark from the stock image (slogan and "Loading" dropped) and the Debian Open Use Logo (black) at the bottom
(`work/logo/`, local only). LK draws one still image: no animation there (strong evidence). A progress bar filled by
einkd was tried and dropped the same day: the launcher's first frame (1.6 s after einkd) came before the first panel
update (the KMS start), so the bar never showed, and redrawing the logo left ghosting under the home screen
(Default's non-flashing update). einkd's start INIT to white clears the logo as before.
Writing `logo` from Linux does nothing: `dd` (also `oflag=direct`) reports success, a direct read-back shows the
old data, no kernel error. Cause (certain, LK log): right before the kernel LK sets eMMC power-on write protection,
`[Part_WP]WP(sec1->logo)` (also `preloader`, `md1img_b->tee_b`, `seccfg`), until the next power-on. Written
2026-12-13 through LK fastboot (`fastboot flash logo work/logo/logo.bin`, read back from Linux: equal). Original =
`dumps/2026-12-06/full/logo.bin`.

## Fastboot from mainline (2026-12-13)

- (Until #163, see "Fixed 2026-12-18" below.) `reboot bootloader` on mainline restarts into Linux. Added the stock reboot-mode node (TOPRGU `NONRST_REG2`
  +0x24, bits 3:0, bootloader = 3; #153, bound as `10007000.toprgu:reboot-mode`): still Linux. After the boot the
  register reads 0x40002000 (mode bits 0); whether the preloader cleared it or ignored it is open. Mainline
  restarts through PSCI SYSTEM_RESET (priority 129 before mtk_wdt 128); the stock 4.19 kernel does the same
  (`arm_pm_restart = psci_sys_reset`). Strong evidence that the write happens, cause open.
- The right-most soft key at power-on does not enter fastboot (owner, 2026-12-13).
- **Works:** the preloader's tool handshake (strings in `boot1`: `FASTBOOT`, reply `TOOBTSAF`; certain).
  `tools/b6_fastboot.py` waits for the preloader port 0e8d:2000 (about 1 s per boot), sends `FASTBOOT`, LK starts
  in fastboot (0e8d:201c). After a mainline reboot it must answer twice: LK's crash-dump pass reboots once more
  and the first request is lost. Host: udev `TAG+="uaccess"` for tty and usb devices of vendor 0e8d (the owner's
  `/etc/udev/rules.d/70-bigme-b6.rules`).

### Fixed 2026-12-18 (kernel #163): `reboot bootloader` reaches fastboot

- Cause (certain: before/after on the device): LK keeps a RAM console ("mboot params", signature `DBGC`) in
  SRAM, `/chosen/ram_console` (start 0x10ea00, size 0x540, type 1 = SRAM, inside `/chosen/non_secure_sram`). Before
  it starts a kernel LK sets the kernel part's `exp_type` (log: "rc_wdt_status = 2, rc_exp_type = 1"); the stock
  kernel's `mboot_params_init()` clears the kernel part (`memset_io(buffer + off_linux, 0, size - off_linux)`).
  Mainline never did: at every restart LK found "abnormal boot exp_type", ran its crash-dump pass and reset once
  more. That second reset is also what lost the reboot mode in `NONRST_REG2` and the first tool-handshake
  request.
- `mainline/drivers/b6-bootreason.c` (patch 0030, `CONFIG_B6_BOOTREASON`): at boot, only on `bigme,b6`, checks
  the two `/chosen` properties and the stock header layout (off_pl/off_lk/sizes at +4…+24, `sz_buffer` +40,
  `off_linux` +44; a foreign header is left alone, the signature is never written), then clears the kernel part
  as stock does. Log: "b6-bootreason: RAM console 0x10ea00+0x540: kernel part at 0x140 cleared (wdt_status 0x2,
  fiq_step 0x0, exp_type 0xaeedead1)".
- Measured: `systemctl reboot --reboot-argument=bootloader` → 0e8d:201c (LK fastboot) after 10 s;
  `fastboot reboot` → Linux shell after 14 s. A plain reboot reaches the shell 16 s after the command (was about
  120 s: the crash-dump pass plus einkd missing its SIGTERM, `docs/user-environment.md`). `tools/b6_fastboot.py`
  stays as the way in when Linux does not run. Test `tools/tests/test_b6_bootreason.py`.

## LK after a mainline reboot (2026-12-13)

Mainline reboots through the watchdog without the stock RAM-console reboot reason: LK reports "RAM_CONSOLE detect
abnormal boot exp_type:0x1", writes a crash dump (kedump) to `expdb` and reboots once more. For a slot that is not
marked successful this extra pass costs one try (A: tries 3 → 2 over two LK runs for one boot; B with 1 try never
reached the kernel). Trials from mainline therefore use 3 tries (`b6-kernel`). Both LK builds boot mainline:
`lk_a` (2026-05-13) and `lk_b` (2026-01-14). Logs `work/device/2026-12-13_slotb/`. Strong evidence.

## LK patch: no VCOM EEPROM programming (2026-12-08)

Both `lk_a` and `lk_b` carry a 2-byte patch (`tools/lk_vcom_patch.py`): LK 0x4802b534 `ldrb.w r2,[r9,#8]` →
`b.n 0x4802b598`, which skips the TPS65185 PROG write (VCOM2 | 0x40) and the PRGC poll in the VCOM set function
(0x4802b474). The register writes before it stay. The function is identical in both builds. The preloader loads
the modified LK (SBC off; LK certificates not enforced: certain since this test). Restore: write the original
dump while the other slot is active (the eMMC write-protects the active slot's LK).
