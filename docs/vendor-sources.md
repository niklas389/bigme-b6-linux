# Vendor sources (MediaTek connectivity drivers)

The host side of the stock WiFi/BT stack is GPL source: it shows which commands the stock driver sends, when, with
which fields and from which configuration. The firmware (CONNSYS ROM, RAM patches) is not open; its behaviour is
only observable (V1 traces, `docs/wifi-mainline.md`). Sources stay in `work/src/` (gitignored); only derived facts
go into the docs.

## Fetch

`tools/vendor_src.sh` clones Motorola's repositories (bare) into `work/src/moto/` and checks out the pinned
commits as worktrees `work/src/moto/{gen4m,common,bt-mt66xx}-b6`.

| Stock module (B6 `vendor/lib/modules`) | Repository (github.com/MotorolaMobilityLLC/…) | Pinned commit | Match |
|---|---|---|---|
| `wlan_drv_gen4m.ko` | `vendor-mediatek-kernel_modules-connectivity-wlan-core-gen4m` | `f72d1f101aae` | 130/143 line markers |
| `wmt_drv.ko`, `wmt_chrdev_wifi.ko` | `…-connectivity-common` (WMT, CONNSYS, BTIF glue) | `8c858eae50cb` | max string score (2179/5196), 131 commits tie |
| `bt_drv_connac1x.ko` | `…-connectivity-bt-mt66xx` | `2a851b310d43` | max string score (92/282), 1289 commits tie |

All three pins are the tips of branch `android-14-release-uhas34.29`: Motorola g23, Android 14 build UHAS34.29-3,
published for a source request (kernel-mtk issue 136, commit "add for CR136"). Same MT6765/4.19 platform as the B6.

How matched (`tools/src_fingerprint.py MODULE GIT_DIR`, ~15 s for 34k commits):
- The stock gen4m module embeds 143 `path/file.c:LINE` strings (`__FILE__`/`__LINE__` of allocation macros) from
  MediaTek's build tree `MT6765_QT_Android14/mt6877_android14_qt/...`. A commit scores a point per marker whose
  line (or one of the 3 before it: multi-line statements) holds an allocation call. Next best commit: 81. The 13
  misses: 11 in `mgmt/rlm_domain.c` (regulatory/TX power tables, Motorola customises them), 1 each in
  `mgmt/ais_fsm.c` and `os/linux/gl_p2p_cfg80211.c`. Strong evidence that the B6 driver is this version with a
  different regulatory table.
- WMT/BT modules have no line markers; log strings are stable across versions, so the string score only selects a
  plateau. The pins follow the gen4m match (same release) and reach the maximum score: consistent, not exact.

## Other sources (reviewed 2026-12-09)

| Source | Content | Use |
|---|---|---|
| `work/src/mtk-gpl/connectivity` (import of Samsung SM-A055F, MT6765/MT6768) | gen4m, WMT, BT, FM, GPS snapshot, no history | superseded by the pins above (fewer line matches) |
| Motorola `kernel-mtk` | kernel 3.18-6.12, ~30 branches 4.19 with `k65v1_64_bsp_defconfig` (MT6765) | stock-kernel reference (drivers built into the kernel: BTIF, CONN power, clkbuf) |
| Motorola `motorola-kernel-modules`, `…-wlan-adaptor`, `…-gps`, `…-fmradio` | further modules | not fetched |
| redmi-mt6765-dev `android_kernel_xiaomi_mt6765` | 4.9.190, "G25" = MT6762G; BTIF driver, no gen4m/WMT | little |
| redmi-mt6765-dev (organisation) | firmware dumps and device trees of other phones | none for the B6 |
| AOSP `include/dt-bindings/power/mt6765-power.h` (android14-6.1) | identical to mainline 7.3.8 | none |

A port to another MT6765 device (rebuilt modules from Motorola's sources) reports `co_clock_flag=1` from a donor
`WMT_SOC.cfg` stalling the STP handshake; the B6's `WMT_SOC.cfg` has `co_clock_flag=0`, and b6-consys replays the
V1-captured WMT configuration (stock value).

## Where to look (gen4m, pinned version)

| Topic | Code |
|---|---|
| Feature defaults (`LdpcTx`, `StbcRx`, …) | `common/wlan_lib.c` `wlanInitFeatureOption` (`wlanCfgGetUint32`; overrides from `wifi.cfg`, absent on the B6) |
| Firmware PHY capabilities AND the defaults | `nic/nic_cmd_event.c` `nicCfgChipCapPhyCap` (LDPC, STBC, VHT, NSS, 5 GHz) |
| Own HT/VHT capability IEs | `mgmt/rlm.c` `rlmFillHtCapIE`, `rlmFillVhtCapIE` |
| Peer caps into the station record | `mgmt/rlm.c` `rlmRecIeInfoForClient` (VHT op mode, LDPC/STBC masking) |
| Station record / BSS info commands | `mgmt/cnm_mem.c` `cnmStaSendUpdateCmd`, `nic/nic.c` `nicUpdateBss` |
| Channel privilege | `mgmt/cnm.c` `cnmChMngrRequestPrivilege` / `AbortPrivilege` |
| Config files | `os/linux/gl_init.c` (`wifi.cfg`, `wifi_sigma.cfg`), `mgmt/rlm_domain.c` (`txpowerctrl.cfg`) |
