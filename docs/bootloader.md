# Bootloader (LK) and boot loop

Source: `lk_a.bin` strings and image headers, `boot_a.bin` tail.

## Facts

| Finding | Confidence |
|---|---|
| `lk_a` contains images `lk`, `cert1`, `cert2`, `lk_main_dtb`, `cert1`, `cert2` → LK is signed for MediaTek secure boot | certain (that certs exist); whether the preloader enforces them = unknown |
| Product string `k65v1_64_bsp` (MediaTek reference board name) | certain |
| AVB states implemented: green, yellow, orange, red. Yellow = locked with a **user-provided key** ("Your device has loaded a different operating system", "Cannot get custom public key") | strong evidence |
| Fastboot commands: `getvar`, `download:`, `flash:`, `erase:`, `continue`, `reboot-*`, `flashing lock/unlock/get_unlock_ability`, `oem key`, `oem lks`, `oem p2u`, **`oem dump_pllk_log`**, `oem off-mode-charge`, `oem get_socid`, `oem scp_status`, `oem printk-ratelimit` | certain (strings) |
| `fastboot boot` (RAM boot) | likely: "boot" string present in table region; **to be tested** |
| `boot_a` has an AVB hash footer (`AVBf` at the end, vbmeta after image data). Repacked images have none → only bootable while unlocked (orange state) | certain |

## Boot loop after unlocking

Symptom: device loops unless Vol-Down is held (earlier also: hangs on cold boot unless USB is connected).

Earlier diagnosis (Android project): preloader waiting in a BROM/USB handshake.
The preloader lives in the eMMC boot partition and is signed; not patchable.

### Diagnosis steps
1. Reproduce one failed loop, then boot with Vol-Down, `adb reboot bootloader`,
   and run `fastboot oem dump_pllk_log > pllk.log` (preloader + LK log).
2. Alternatively read `expdb` with mtkclient right after a failed loop (MTK stores boot logs there).
3. `mtkclient gettargetconfig` → shows whether SBC (secure boot), SLA, DAA are enabled.

### Fix options
| Option | Works if | Cost |
|---|---|---|
| Patch LK (skip the check that loops) | the loop is in LK **and** SBC is disabled | low; LK can always be restored via BROM/mtkclient |
| Relock with own AVB key (`oem key`, yellow state) | the loop only happens in the unlocked path | every boot image must then be signed with that key (`avbtool`); risk of brick if done wrong — restore via mtkclient |
| Live with it | — | Vol-Down / USB at every cold boot |

Do not try any of these before the log from step 1 shows where the loop happens.
