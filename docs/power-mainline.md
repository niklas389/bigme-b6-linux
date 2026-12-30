# Mainline power: base consumption, idle, cpufreq, suspend

Plan (the owner 2026-12-10): 1. base consumption (mainline ~43 mA above V1 with WiFi off: 105 vs 62 mA),
2. suspend, 3. power-key menu.

## Findings 2026-12-10 (kernel #97)

- No cpuidle states and no cpufreq on mainline: `cpuidle` driver "none", no `cpufreq` directories; the kernel
  has `ARM_PSCI_CPUIDLE`, `ARM_MEDIATEK_CPUFREQ`, `REGULATOR_MT6357`, but our DTS has no idle states and no OPPs.
- CPU hotplug test (battery, WiFi off, frontlight off, `work/device/power-cpu-ml97.txt`): with cores 1–7 off
  (PSCI CPU_OFF, cluster 1 fully off) **100 mA** vs 105 mA with all 8 online (W4b measurement). The idle CPU
  cores account for ~5 mA only: the 43 mA gap is system-wide (strong evidence), not core leakage.
- After CPU_OFF, PSCI CPU_ON fails with -22 (INVALID_PARAMETERS) for every core; the same call works at boot.
  Cores stay off until reboot. Suspected cause: the stock ATF needs MediaTek's SPM/MCDI init (SiP SMC calls
  of the stock kernel) to power cores back on (guess). Consequence: PSCI core-off/cluster-off idle states
  (stock `mcdi-cpu` 0x10001, `mcdi-cluster` 0x1010001, also mainline MT8183's values) are not safe to enable
  before that is understood; prepared DT change (idle states + SoC system timer `mediatek,mt6765-timer` at
  0x10017000, SPI 194, 13 MHz, as tick broadcast) kept out of the tree.
- Where V1 saves the difference (stock DT idle states, guess for the share): SODI/SODI3/dpidle (26 MHz clock
  off, DRAM self-refresh when the system is idle) and Vcore/DRAM DVFS (DVFSRC). All need the SPM.

## Findings 2026-12-10 (kernels #98, #99)

- SPM init by SMC (`mainline/drivers/b6-pm.c`, debugfs `b6pm/spm`, step P1): `SPM_FIRMWARE_STATUS` reads 1
  (LK/ATF loaded the firmware); `SPM_ARGS(SPMFW_IDX, 1)` (V1's index, LPDDR4X 3200) returns 0. Afterwards
  CPU_OFF completes ("CPU6 killed") but CPU_ON is still accepted without the core coming online. The SPMFW
  index alone is not the missing init (certain); the MCDI/SSPM handshake is the next suspect (guess). Deferred:
  not needed for the measured gap (below).
- Clocks, supplies, PLLs: the command line keeps LK's state (`clk_ignore_unused pd_ignore_unused
  regulator_ignore_unused`, `mainline/build.sh`). Regulators equal V1 except VPROC 800 mV (V1 619 mV) and
  VCORE 800 mV (V1 700 mV) (cpufreq/DVFS missing). Clock comparison with V1 (`clk_summary`): mainline has no
  clock on that V1 has off except `ifr_btif`; mm clocks 273 vs 228 MHz. APMIXEDSYS snapshot (`b6peek`, now
  allows topckgen, infracfg_ao, apmixedsys): MFGPLL 460 MHz and MMPLL 457 MHz run without users. Switching both
  off (`b6pm/clkoff`, step P2): 103 → 102 mA, within noise (`work/device/power-pll-ml99.txt`). Not a lever.
- **Display scanout is the main lever** (#99, battery, WiFi and frontlight off,
  `work/device/power-scanout-ml99.txt`): with the CRTC on, RDMA0 → DSI → ICN6211 scan out a frame every
  12.13 ms even when nothing changes (~82 RDMA IRQs/s): **103 mA**; CRTC off (einkd sleep): **73 mA**, 0 RDMA
  IRQs; on again: 103 mA (certain). V1 at idle: 0 RDMA0, DSI0, mutex, CMDQ interrupts over 10 s
  (`work/device/power-dispirq-v1.txt`): **stock stops scanout between updates** (certain) and restarts it for
  each update. Remaining gap after that: ~11 mA (73 vs 62 mA; candidates: VPROC/VCORE voltage, SODI).
- Consequence: the e-ink CRTC must pause scanout after the idle frame once the rails are off, and resume it
  (RDMA + DSI video mode, verified vblanks) before the next power on. A CRTC off is not a substitute: the
  enabling commit is a full GC16 refresh.

## Scanout pause (kernels #100–#103, 2026-12-10)

Patch 0015 + `mtk_eink.c` (design: the owner 2026-12-10, "stop RDMA + DSI video, ~1 s linger"):
- `mtk_crtc_eink_pause()` stops the scanout of the enabled e-ink CRTC: DSI leaves video mode after the frame in
  flight (`mtk_dsi_ddp_pause`), then RDMA stops. Refused while a commit waits for its vblank event, while the CRTC is
  being disabled, or without the engine's consent (`may_pause`: no update running or pending, idle frame shown,
  rails off). Every commit (`atomic_flush`, under the CRTC's scan lock, before the event is armed) and the CRTC
  disable restart it; the engine schedules the pause 1 s after each update or commit (`PAUSE_MS`).
- Rails only with running scanout: after a restart, `eink_job_power_on` waits for 2 vblanks (`RESUME_VBL`, at most
  200 ms, else the update fails with the rails off); a paused CRTC refuses the power on (-EIO).
- debugfs `b6eink/state` line 2: `scanout running|paused`, counters; `b6eink/pause`: `depth N` (1–3), `deep_rails 0|1`.
- Trial #101 (depth 1): 30 refreshes, 12 of them resumed from a pause: all `ok`, 0 underruns, frame interval
  12.13 ms, no DSI/flip errors (`work/device/power-pause-ml101.txt`).
- Power (#102, `work/device/power-depth-ml102.txt`, battery, WiFi and frontlight off; each phase includes ~2 s of
  scanout from status-bar commits): depth 1 (video off) 96–100 mA, depth 2 (+ clock lane LP) 94 mA, depth 3
  (+ ULPS, PHY and DSI clocks off) 93 mA, CRTC off 76 mA; running (#99) 103 mA. The DSI side is worth ~3–7 mA;
  ~17 mA is in what only a CRTC off switches off: ICN6211 (enable pin) and/or the mm power domain and clocks
  (mm_sel 273 MHz, SMI, larb0) (certain for the split DSI vs rest; the rest not separated).
- V1 at idle (2026-12-10): GPIO26 (ICN6211 enable) out high, mm clocks enabled in the clock framework, yet 62 mA.
  Stock therefore keeps the bridge on between updates (certain for that snapshot); the difference is likely
  MediaTek's DCM (hardware dynamic clock gating, `dcm_v1/mt6765`), which mainline does not set up (guess).
- Depth 2/3 are measurement-only: whether the ICN6211 follows a deeper DSI pause is unverified, so a pause deeper
  than 1 locks the rails (updates refused) until `deep_rails 1`; default depth 1.
- Bug fixed in #103 (not yet on the device): the CRTC disable could not restart a paused DSI because DRM disables
  the bridges first (1 s vblank timeout, "failed to switch cmd mode"; rails stayed off). Resume is now allowed
  after the bridge disable while the DSI is powered.

## DCM (2026-12-10, kernel #103)

- Stock MT6765 DCM driver (Motorola `dcm_v1/mt6765`): `ENABLE_DCM_IN_LK` with `INIT_DCM_TYPE_BY_K = 0`, so
  `dcm_set_default` writes nothing (it only logs "current state:1"), and `dcm_smc_msg_send` is compiled out (`#if 0`).
  DCM is LK's job on this SoC (certain from the source; V1 boot log `work/device/2026-12-06_linux1/dmesg.txt` shows the
  logging path). LK runs before mainline too, so mainline inherits the same DCM state.
- Register comparison (mainline #98/#103 via `b6peek` vs V1 boot dump / stock "on" values, extracted from
  `mtk_dcm_autogen.c`): infracfg_ao DCM registers identical to V1 (`0x40ff0603`, `0xb47f83e3`, `0x19a007c0`,
  `0x00000000`); EMI CONB `0x00ff2048` on both (EMI DCM on); multimedia HW DCM enabled (`MMSYS_HW_DCM_1ST/2ND_DIS0`
  = 0). MCUCFG on mainline (`work/device/power-mcucfg-ml103.txt`): adb400, bus sync, bus clock, L2, MP0/MP1 sync,
  misc, GIC sync, MCSI, RGU DCM on; MP0/MP1 ARM PLL divider DCM, bus fabric (`0x3fff1fff` vs `0x3fff1faf`) and stall
  DCM (`0x063f8f8f` vs `0x063f8c8c`) not in the "on" state, as LK left them; the stock kernel does not change them
  either (V1 MCUCFG not readable: no `/dev/mem`).
- Conclusion: DCM does not explain the gap (strong evidence). What V1 has instead while the display is idle is
  SODI (screen-on deep idle: SPM gates the mm/26 MHz clocks and puts DRAM into self-refresh when all cores idle),
  which needs cpuidle + SPM (see "Next").

## SPM firmware, MCDI, CPU hotplug (2026-12-10, kernels #104–#107)

- **MCDI mailbox** (b6-pm P3): the SSPM's MCDI firmware runs on mainline (LK starts it; mailbox 3 at 0x10480000,
  `ACTION_STAT` = 2). `b6pm/mcdi` "ready" writes `AVAIL_CPU_MASK` and `AP_READY` as the stock governor does; hotplug
  keeps the mask current (#104). It does not make the firmware track the cores (slot 8 stays 0): on V1 the slot
  changes because cores really enter MCDI off states (`kmod/b6mcdi` snapshot, `work/device/power-mcdi-snap-v1.txt`;
  V1 `/proc/mcdi`: cpu_off and cluster_off counts in the thousands after minutes, SODI entries in `idle_state`).
- **SPM firmware** (b6-pm P4): not running on mainline (PCM registers 0x10006020/24 and event vectors 0x10006040–74
  zero; V1: `IM_PTR` 0x72a35d6c inside LK's `mblock-21-SPM-reserved`, `IM_LEN` 0xb8c). The Motorola source has the
  helper (`mtk_spmfw_init`) but nothing calls it; the stock Image shows who starts it: the dvfsrc driver (no source)
  via SiP 0xC2000506 VCOREFS_CONTROL: `mtk_dvfsrc_probe` sends 3 (fw type = SPMFW index), 0 INIT (args 0 0: the DT
  has no `dvfsrc,mode`/`dvfsrc_vmode`, checked on V1's live DT), writes a register table into DVFSRC 0x10012000
  (from the `mediatek,mt6765-dvfsrc` match data, 5 configs by fw type, 0/1/3/4 identical), then
  `mtk_dvfsrc_up_probe` sends 2 (opp type), 3, 1 ("vcore_dvfs kick"). Return convention: a0 status, a1 value.
  `b6pm/dvfsrc` "start" replays this (after `spm` "spmfw 1"); #106: SPM PCM registers and DVFSRC registers equal
  to V1, `firmware_status` 2, ATF logs "dvfsrc: release vcore high opp for free run" (certain: register comparison).
- **CPU hotplug** (b6-pm P5): CPU_ON after CPU_OFF failed on mainline with SPM firmware and MCDI ready too. The ATF
  log (LK `mblock-8-atf-log-reserved` at 0xbff30000, no-map: read with `b6peek` `atf_log`; on V1
  `/proc/atf_log/atf_raw_buf`) shows why: on V1 a surviving core sends SiP 0xC2000212 POWER_DOWN_CORE after the
  CPU_OFF ("mt_core_ops: cpu=7, state=0", "spmc: power off core 1.3"); PSCI CPU_OFF alone only parks the core.
  Mainline never sent it, so CPU_ON's "spmc: power on core 1.3 successfully" hit a powered core that never reset
  (no "psci: core 1:3 ON"). Stock: `cpuhp_cpu_dead` → `cpu_hotplug_cb_notifier(CPU_DEAD)`: POWER_DOWN_CORE (cpu),
  then POWER_DOWN_CLUSTER 0xC2000210 (cpu / 4) when the cluster has no online CPU. b6-pm does the same in a
  `CPUHP_BP_PREPARE_DYN` teardown, always active. #107: CPU7 off/on 3×, cluster 1 (CPUs 4–7) off and on: all
  cores boot again (certain).
- Other findings: the ATF hands over to GenieZone ("bl31_prepare_kernel_entry: return to GZ!"), Linux runs at EL1
  on both kernels; V1's ATF log is dominated by warm-boot lines of cores leaving MCDI idle (~1 every 4 ms).

## Core-off idle state (2026-12-10, kernels #108, #109)

- DT: stock "mcdi-cpu" PSCI state (0x10001, `local-timer-stop`, 600/600/1200 µs) for all CPUs, SYST timer
  0x10017000 (`mediatek,mt6765-timer`, 13 MHz) as broadcast device. Cluster off (0x1010001) and SODI/dpidle are
  left out: stock enters cluster off only after a last-core handshake with the MCDI firmware.
- #108 (state enabled at boot): hang at 0.45 s, no panic (`work/device/ramoops-ml108.txt`). Stock's MCDI governor
  enters MCDI states only after the firmware setup (guess for the cause: the untested alternative is that the
  broadcast timer is not ready that early).
- Patch 0022: DT property `b6,default-off` → `CPUIDLE_FLAG_OFF`: the state starts disabled; enable per CPU with
  `echo 0 > /sys/devices/system/cpu/cpuN/cpuidle/state1/disable` after `b6pm/spm` "spmfw 1", `dvfsrc` "start",
  `mcdi` "ready".
- #109: works on all 8 CPUs (10 s window: 9.3–10.0 s core-off per CPU, `mtk-clkevt` broadcast device, hotplug
  still fine, MCDI slot 8 now tracks cores: 0x73); `work/device/power-idle-ml109.txt` (certain).
- Power (#109, battery, WiFi off, frontlight off, scanout pause depth 1, 90 s each): core-off on 67 mA, off 75 mA,
  on again 65 mA (8–10 mA saved; certain). With the b6-pm setup and scanout pause together mainline is now at
  65–67 mA vs V1 62 mA (was 103 mA before the pause, 96–100 mA after it).
- Overnight discharge (#109, 2026-12-10 04:48–10:58, `work/device/drain-ml109.log`): no hang in 6.2 h with
  core-off idle (cores ~99 % of the time off). Coulomb counter 942 mAh in 6.15 h = 153 mA average (100 % → 56 %);
  WiFi stayed connected on 5 GHz VHT80 (earlier measured +82 mA): 67 + 82 ≈ 150 mA, explained. The per-minute
  samples read ~205 mA because each sample is taken while the logger wakes the CPU: use the charge counter for
  averages. Not reached: the low end (cutoff 3.40 V), so the gauge validation near empty is still open.

## Boot service (2026-12-10, #109 + mainline root)

`b6-pm` (OpenRC, boot runlevel, mainline profile only; `rootfs/overlay/usr/local/sbin/b6-pm`): `up` = spm
"spmfw 1", dvfsrc "start", mcdi "ready", then the core-off state on every CPU (only when all three succeeded;
`/etc/b6-pm.conf` IDLE=no keeps it off); `idle on|off`, `status`. #109: setup at 18.8 s after boot, idle state
active on all CPUs (`work/device/b6pm-service-ml109.txt`). Installed on p42 by hand (from V1), in the image
with the next `PROFILE=mainline rootfs/build.sh`. Test `tools/tests/test_b6_pm_service.py`.

## Cluster-off idle state (2026-12-10, kernels #110–#112)

- Stock (`mcdi/mtk_mcdi_governor.c`): idle cores request cluster level (`MTK_MCDI_CLUSTER_MODE`, PSCI 0x1010001),
  the ATF coordinates; the last core of a cluster writes `CLUSTER_x_CAN_POWER_OFF` (mailbox slot 0/1). The
  "last core protection" (PAUSE_ACTION/ACK) is only for SODI/dpidle. Around CPU hotplug stock pauses MCDI
  (`mcdi_cpuhp_notify_enter/leave`: governor WFI only, all cores woken).
- Mainline: DT state "cluster-sleep" (0x1010001, default off), b6-pm P6 CPU PM notifier for slot 0/1. The firmware
  cluster counters (slots 10/11) only move with the PSCI cluster state: the power-off is the ATF's coordination,
  the slot is a hint (strong evidence: thousands of notifications with core-off only, counters 0).
- #110/#111: cluster off works (10 s: 335/308 cluster power-offs) but bringing a core up hung once its cluster
  was off by idle (CPU6 after CPU4/5). Fix #112: `cpuidle_pause()` from BP_PREPARE until AP_ONLINE (as stock's
  MCDI pause; skipped during suspend/resume, `cpuhp_tasks_frozen`). #112: cluster 1 off/on, CPU7 3x, no hang.
- Power (#112, battery, WiFi + light off, 90 s each): core-off only 67 / 66 mA, core + cluster off **62 mA** =
  V1 (strong evidence, ±2 mA). `b6-pm up` enables it by default (`CLUSTER=no` keeps it off).

## SODI on V1: no gain (2026-12-10)

- Stock SODI/SODI3/dpidle are entered only by the last core via the MCDI governor (`any_core_deepidle_sodi_check`),
  after the SPM resource and clock-gate checks (`/proc/mtk_lpm/cpuidle/{idle_state,soidle_state,spm_resource_req}`).
- USB connected: never entered, blocked by the SPM resource request of the USB driver (`usb_6765_dpidle_request`,
  user bit 2 SSUSB) (certain: `work/device/power-sodi-v1.txt`).
- Battery: SODI ~170-210 entries/s; SODI3 and dpidle blocked by clock gates (`BY_CLK`)
  (`work/device/power-sodi-v1-battery.txt`).
- Power on battery, WiFi + light off, 90 s each (`work/device/power-sodi-v1-ab.txt`): SODI on 61 mA, off 60 mA, on
  62 mA. **SODI saves nothing measurable** at this base (strong evidence, ±2 mA): with the display idle the
  remaining consumption is not in what SODI switches (CPU/cluster are already off between wake-ups).
- Decision: SODI is not ported. The SPM building blocks it would share with suspend (GIC/CIRQ handling, wake
  sources, `SPM_SUSPEND_ARGS`) are done for suspend instead.

## Suspend: s2idle (2026-12-10, kernels #112–#115)

- Stock suspends with `SPM_SUSPEND_ARGS` (pcm flags 0x80098, from the Image), the SSPM IPI `SPM_SUSPEND`, GIC
  masked except the SPM interrupt plus CIRQ, then PSCI CPU_SUSPEND 0x1010005 (`mtk_enter_idle_state(7)`); not PSCI
  SYSTEM_SUSPEND, although the ATF offers it (mainline shows `deep`). Ported as "deep" in #130 (section
  "SPM suspend"); the default stays **s2idle** (cmdline `mem_sleep_default=s2idle`).
- Mainline's `irq-mtk-cirq` (`mediatek,mt8173-cirq` register layout v1) matches the stock MT6765 CIRQ
  (`mt-plat/mtk_cirq.h`; stock DT `sys_cirq@10204000`, 209 lines from SPI 72): usable for a later SPM suspend.
- Bring-up with `pm_test` (`CONFIG_PM_DEBUG`, `pm_print_times`): freezer/devices pass; `platform` hung in
  `wiphy_resume` (mt76) when WiFi was on (#114, last callback before the watchdog). With WiFi off all stages pass.
  b6-consys refuses suspend (`-EBUSY`, PM notifier) while CONNSYS is powered; `b6-suspend` stops b6-wifi first
  (`WIFI_SLEEP=off`, as on V1) and starts it after the wake.
- Fixed: mt6357-fg polled the charger over I²C while devices were suspended ("Transfer while suspended"): its work
  is on `system_freezable_wq` now. cluster-sleep exit latency 650 µs (stock 600 = cpu-sleep): the s2idle
  deepest-state search needs a strictly larger latency.
- Wake: power key (`mtk-pmic-keys`, DT `wakeup-source`) and RTC alarm (both via the PMIC interrupt, EINT 144).
  Mainline has no Android `wakeup_reasons`: `b6-suspend` takes the reason from the interrupts whose count rose
  (`/proc/interrupts`), so RTC/charger wakes sleep again and the power key wakes.
- #115, battery, power key → sleep (sleep screen, light off, WiFi off) → 343 s → power key → screen, light and WiFi
  back (2 s) (certain: `work/device/power-suspend-ml115.txt`). Sleep current: a 14-min sleep showed no change in
  `charge_now` (derived from the SOC, clamped at 100 % and recomputed every 30 s: useless for this); #116 adds
  `charge_counter` (raw coulomb counter, µAh, read live; reset at boot), which `b6-suspend` logs before and after.
- **s2idle sleep current #116: ~33 mA** (15:26:59–15:37:31, 632 s, coulomb counter −3453 → −9186 µAh = 5.73 mAh;
  strong evidence, one run; `work/device/power-suspend-ml116.txt`). Awake idle 62 mA.
- V1 reference: 3.3 h asleep at 83 % without a 1 % drop (battery history, 2026-12-07): below ~6.5 mA. The gap
  (~27 mA) is what the SPM suspend switches off (26 MHz clock, DRAM self-refresh, infra, Vcore low; stock flags
  0x80098) and the devices left on in s2idle.
- Mainline root: `b6keys` (boot) and `b6-battlog` (default) enabled; `SYSTEM_SLEEP=no` dropped; auto sleep as on
  V1 (AUTO_SLEEP=10, the owner 2026-12-10; not while USB is connected to a computer).

## SPM suspend (2026-12-12)

**Stock sequence, traced on V1** (`kmod/b6spmtrace`, read-only kprobes; `work/device/spmtrace-v1.txt`,
`spmtrace-v1-dmesg.txt`; certain for the traced values, one run). `spm_go_to_sleep` (mtk_spm_suspend.c), CPU0 alone:
1. SiP `SPM_GET_PWR_CTRL_ARGS(SPM_PWR_CTRL_SUSPEND 17, PW_WAKE_SRC 12)`: a query; the ATF holds the wake mask
   (V1 log: `wakesrc = 0xe87ddef`, `sec = 5401`, cpu/infra power-down 1/1).
2. SiP `SPM_ARGS(PCM_WDT 8, 1, 30)`: PCM watchdog = PCM timer + 30 s, resets through TOPRGU (REQ_MODE 0x30 =
   0x003f0032 is permanent, set before Linux).
3. Watchdog stopped for the sleep: TOPRGU MODE 0xfd → 0xfc (baseline vs. snapshot in the window); 0x24
   0x40002000 → 0x40006000 (flag, purpose unknown).
4. GIC: all SPIs masked except the SPM interrupt (SPI 181), CIRQ cloned from the GIC and enabled.
5. SSPM IPI `SPM_SUSPEND`: mailbox 1 (0x10460000), slots 2–9, IRQ bit 1 (pin 6 − mailbox start 5), polled:
   `cmd 0, sched_clock ns lo/hi, system counter lo/hi, spm_opt 0, 0, 0`; ack in slot 2 (V1 read back 0).
6. SiP `SPM_SUSPEND_ARGS(0x80098, 0, sec × 32768, resource usage)`, then `mtk_enter_idle_state(7)` →
   `arm_cpuidle_suspend(7)` → PSCI CPU_SUSPEND with the DT state `suspend` = **0x01010005**.
7. Wake: SPM wake status (`__spm_get_wakeup_status`: r12 = SPM_SW_RSV_0 0x608, timer_out 0x420, req_sta 0x17c,
   event_reg 0x424 ...), IPI `SPM_RESUME` (cmd 1, same layout), GIC/CIRQ back, watchdog on, `SPM_ARGS(PCM_WDT, 0, 0)`.
   V1: `wake up by R12_EINT_EVENT_B`, 7.2 s asleep (an Android alarm came before the 20-s RTC alarm).

Not traceable with kprobes on 4.19: the SMCs themselves. arm64 kprobes single-step in hardware there, and the PSCI
SMC runs inside `cpu_suspend` with debug exceptions masked. The SMC arguments above come from the source and the
log. The resource-usage argument (SCP user) is assumed 0 (guess: no SCP user on the B6).

**Mainline (b6-pm step P7, kernel #130):** `deep` in `/sys/power/mem_sleep` = this sequence (opt-in; s2idle stays
the default through the cmdline). Differences from stock:
- Wake lines kept unmasked: EINT (SPI 171) and SPM (SPI 181) plus the GIC lines of wakeup interrupts. Mainline's
  PMIC (RTC, power key) arrives through an EINT pin. mtk-eint programs its own wake mask, but its chained GIC line
  never gets a wake flag.
- No CIRQ yet (EINT and SPM are level interrupts).
- The watchdog is stopped like stock (mainline's mtk_wdt stops it only when user space holds it open; the kernel
  feeds it after patch 0014). Trials use `wdt keep` with sleeps < 31 s: a hang then resets into V1.
- MCDI cluster-off notices are suppressed between `.begin` and `.end`.
- `begin` refuses without the started SPM firmware (`dvfsrc start`). No sleep if the SSPM does not ack.
- debugfs `b6pm/suspend`: settings (`timer SEC`, `wdt keep|stop`, `gic stock|off`), counters, IPI acks, the ATF's
  wake mask, SPM wake status with R12 names.

**Trial #130 (2026-12-12, `work/device/spm-suspend-ml130-1*.txt`, `atf-log-ml130.bin`):** with `wdt keep`, timer
15 s and RTC +10 s:
- The SSPM acked SPM_SUSPEND and SPM_RESUME (0).
- The ATF returned the stock wake mask 0xe87ddef.
- `cpu_suspend` returned −95 at once. This is not a PSCI error: arm64 `cpu_suspend()` turns a finisher result of 0
  into `-EOPNOTSUPP`. PSCI CPU_SUSPEND returned SUCCESS without a power-down, i.e. WFI fell through (certain from
  the kernel source; cause open).
- SPM state afterwards: r12 0, debug_flag 0x20010000 (V1 after a real sleep: 0x11000), SPM ISR 0.
- No hang, WiFi came back through b6-consys. The ATF log shows nothing for the call.
- V1 ATF log of a stock sleep (`atf-log-v1-suspend.bin`) also has no entry line, only `[ATF GIC] before
  clear_sec_pol_ctl_en` at the wake.
- Watchdog MODE read 0x7c: not enabled at that moment.

**#131** (`spm-suspend-ml131-1.txt`): `pending before 213`, same after.
- INTID 213 = SPI 181, the SPM interrupt, is pending and enabled before CPU_SUSPEND (certain).
- Cause: the stock DT declares it level-low, and the polarity inversion is set per line in sysirq. Mainline has no
  driver for it, so the GIC sees the idle line as asserted (strong evidence). The SPM's ISR register is 0.
- Fix (#132): SPI 181 stays masked during the sleep. The SPM powers the CPU back on itself (guess for the wake path
  until the trial).
- Watchdog: the B6 init holds `/dev/watchdog` open, so mainline's `mtk_wdt_suspend` stops it before `enter`
  (MODE 0x7c). `wdt keep` now switches it on for the sleep; the saved MODE is written back afterwards.

**#133: first SPM sleep on mainline** (2026-12-12, `spm-suspend-ml132-1*.txt`; certain, one run):
- 14 s asleep (RTC +10 s), `timer_out` 9.2 s, `wake by EINT_EVENT_B`. `event_reg` 0x90100000 = V1, `debug_flag`
  0x110ff (V1 0x11000).
- `cpu_suspend` returned 0, both IPIs acked, all CPUs back. WiFi and SSH came back after the b6-wifi restart.
- Not yet measured: the sleep current.

Regression: the frontlight (lm3630a on I2C2) timed out after the wake, also after rebinding the controller.
- Bus lines high, enable pin high: the controller itself no longer finished transfers.
- Cause (certain, vendor source `drivers/i2c/busses/i2c-mtk.c`, sparse checkout added): I2C2 shares its controller
  with the camera CCU and runs in multi-channel DMA mode. That is a secure register (`V2_OFFSET_MULTI_DMA` 0xf8c)
  which the stock `mt_i2c_resume_noirq` re-enables after every resume: SiP `I2C_SEC_WRITE` (0xC20002A0) with
  (bus 2, 0xf8c, 2), clocks on.
- b6-pm does the same after the wake (#134).
- Stock vendor hook `mt_i2c_pll_suspend/resume` (Bigme "hxm add", disassembled from the Image):
  - the I²C clock mux switch UNIVPLL → MAINPLL is inactive on the B6 ("no need switch top pll");
  - in super standby it sets pins 81–84 (SDA1, SDA0, SCL0, SCL1) to GPIO output low and restores their modes after
    the wake: a leakage measure.

#134 (certain, one run): frontlight works after the wake, `i2c2_restore 0x0`, no lm3630a timeouts.

Long-power-press recovery (2026-12-12, #134, the owner): SPM sleep without timer and with the watchdog stopped
(`timer 0`, `wdt stop`). Holding the power key woke the system first (einkd refreshed and showed the power menu), then
the PMIC long-press reset (stock `long-press-mode 1`) rebooted after ~20 s of holding; LK booted V1, boot reason
`PowerKey`. Long sleeps with the watchdog off are therefore recoverable without a battery pull.

Pin parking (#135, ported from the stock hook): pins 81–84 to GPIO output low after the GIC mask, modes/DIR/DOUT
restored after the I2C2 restore (`b6pm_pins_park/restore`; GPIO 0x10005000 MODE 0x3a0, DIR 0x20, DOUT 0x120 as
mainline pinctrl-mt6765; debugfs `pins park|keep`, default park). I2C1 carries the TPS65185; its rails are off in
suspend. Verified: pins identical in I²C mode after the wake, ICN6211 (I2C1) init table read back equal, charger
(I2C0) reports normally.

Cover wake (#136): the cover switch (gpio-keys, GPIO5) wakes the SPM sleep on opening: woke after 4 s of a 25-s
backup alarm, `pm_wakeup_irq` 20 = "cover", SPM `r12` EINT.

### Sleep current (2026-12-12, #136, USB unplugged, WiFi off, coulomb counter `charge_counter`)

| state | duration | charge | average |
|---|---|---|---|
| awake idle (display idle, WiFi off) | 60 s | 894 µAh | ~54 mA |
| **SPM suspend (deep, pins parked, watchdog off)** | 900 s (RTC + PCM timer, `timer_out` 899 s) | 1699 µAh | **6.8 mA** |
| s2idle (einkd auto sleep afterwards) | 56.6 min | 31170 µAh | 33.0 mA |

Strong evidence (one run each): SPM suspend on mainline ≈ V1 (< ~6.5 mA, V1 estimate), 1/5 of s2idle. Not measured
separately: the share of pin parking. The 15-min sleep woke by RTC as planned.

Found on the way: plugging USB in did not end the s2idle sleep (b6-power.conf promises it; the MT6371 charger IRQ is
not a wake source on mainline, guess). `WAKE_ON` gains "cover" (mainline IRQ name).

### Default and wake settings (2026-12-12, #137)

`deep` is the default since #137 (owner): `b6-pm up` writes it to `/sys/power/mem_sleep` after the SPM firmware start
(`SLEEP=deep|s2idle` in `/etc/b6-pm.conf`; the kernel refuses `deep` before the SPM firmware runs, so not on the
command line). The PCM timer (90 min) and the watchdog stay at the driver defaults (timer 5400 s, `wdt stop`, as
stock); a PCM timer wake raises no Linux interrupt, so `b6-suspend` sends the device back to sleep.

Wake settings in `/etc/b6-power.conf` (`b6-suspend`, Settings -> Sleep and power):
- `USB_WAKE=yes`: plugging in USB power (computer or wall charger) ends a sleep. Kernel: `wakeup-source` on the MT6371
  (EINT 11, armed by the I2C core). `b6-suspend` records USB online before each sleep; after a wake by an
  `mt6370-*` interrupt it waits up to `USB_WAKE_WAIT` s (5) for the charger to report online. Unplug and charger
  events send it back to sleep. `USB_STAY_AWAKE` (computer) keeps it awake afterwards.
- `COVER_WAKE=yes`: opening the cover ends a sleep (reason "cover").
- `no` disables the kernel wake source (`power/wakeup` of the I2C client `mt6370` / `cover-switch`), so the device
  does not wake at all.

Verified on #137 (owner, through the power key and `b6-suspend`): deep sleep, USB plug-in woke and kept the reader
awake (reason `mt6370-irqs`, 1 suspend); cover open woke it (reason `20 cover`, 1 suspend). After the cover wake the
book cover thumbnail on the home screen was drawn incompletely; the driver's full-screen GC16 refresh ran normally
(launcher redraw, not pursued: the apps get rewritten). Not tested on the device: the `no` settings (self-test
only).

### Endurance run (2026-12-12, #137, `work/device/endure-ml137.txt`)

50 × (`echo mem` with RTC +20 s, 15 s awake), WiFi left to the kernel (b6-consys rfkill off/on around the sleep),
USB connected to the laptop, no `b6-suspend`:
- SPM: 50/50 entered and woke (RTC via EINT), CPUs 0–7 back every time, counter +1 per cycle (certain).
- WiFi: never reconnected after the first sleep through the kernel path (`iw` "Not connected"; still down 10 min
  after the run). `b6-suspend` (WIFI_SLEEP=off: service stop/start) is not affected (all tests today). **Fixed
  2026-12-13**: WiFi did reconnect, but with a random MAC (new DHCP address); b6-consys keeps the MAC
  (`docs/wifi-mainline.md` "WiFi power through rfkill").
- USB: with a host connected through the sleep, the musb controller no longer answers after the first SPM wake
  (host: descriptor read -110, then address -62; a replug does not help; until reboot). Sleep unplugged + plug-in
  works (cable detection). **Fixed 2026-12-13**, two causes:
  1. The SPM sleep clears the MediaTek glue's interrupt mask `USB_L1INTM` (0xa4; read back 0 at resume,
     certain); the glue had no PM ops, so musb raised no interrupt after the wake. Patch 0029 adds glue
     suspend/resume: pull-up (SOFTCONN) off before the sleep, after it PHY exit/init/power-on/mode, toggle enables,
     DMA and L1 interrupt masks again (the core then restores its own context). T-PHY DTM1 (0x11cc086c) is 0x3f2f
     before and after the sleep: the PHY force bits are not lost (`b6peek u2phy`).
  2. After that, 1 in ~4 wakes still lost the whole gadget (`not attached`, host: enumeration starts, then
     nothing). Trace (`work/device/2026-12-13_sleep/usbtrace2-fail.txt`): enumeration ran, then the UDC was unbound
     by user space. umtprd's blocking endpoint read returns EINTR when the freezer stops it; umtprd took every read
     error as fatal, stopped its ep0 loop and re-initialised FunctionFS, and closing ep0 unbinds the configfs gadget
     (serial ports too). Whether ep0 saw the stop before the bus reset's DISABLE/ENABLE cleared it was a race.
     `rootfs/umtp/endpoint-shutdown.patch`: EINTR retries, ESHUTDOWN/ECONNRESET end only the I/O thread.
  Verified on the debug kernel: 10/10 SPM sleeps with the laptop connected, re-enumerated each time, MTP listing
  afterwards (before the umtprd fix: 3 of 6 lost). The stock kernel probably never sleeps with a host connected
  (wakeup source "USB suspend lock", string only, guess); ours does and re-enumerates.
- 2 kernel lines per cycle matched error|fail|timeout|warn (text not kept: dmesg -c, no kernel syslog). Next run:
  keep the kernel log.

### Standby drain: CONN domain left on after a wake (2026-12-18, fixed in #156)

Finding (certain: journal + debugfs sleeps, `work/device/2026-12-18_poweroff/`): long sleeps averaged ~20 mA
instead of 6.8 mA, the battery ran empty in standby (15 % → empty in 16.5 h).

| Sleep (journal, `charge_counter` at start and end) | Length | Used | Average |
|---|---|---|---|
| 2026-12-13 22:38 | 10.1 h | 190 mAh | 18.8 mA |
| 2026-12-14 08:43 | 2.1 h | 17 mAh | 8.3 mA |
| 2026-12-14 10:48 | 2.2 h | 21 mAh | 9.8 mA |
| 2026-12-14 12:58 | 26.2 h | 542 mAh | 20.7 mA |
| 2026-12-15 15:09 | 2.6 h | 47 mAh | 18.0 mA |
| 2026-12-15 17:45 | 16.6 h | 351 mAh | 21.1 mA |
| 2026-12-16 10:24 | 13.5 h | 276 mAh | 20.5 mA |

Cause: the device wakes every 90 min (PCM timer) and `b6-suspend` sleeps again. In every system resume genpd
powers the CONN domain on (`genpd_finish_resume`), with the CONNSYS supplies (VCN18/28/33) off, and cannot switch
it off again: the scpsys power-off fails without the supplies (`pm_genpd/conn/idle_states` "Rejected" counts up),
so the domain stays "on" with b6-consys runtime-suspended. In the next sleep the chip holds its clock request:

| Before the sleep | r13 | req_sta | debug_flag |
|---|---|---|---|
| CONN domain off (first sleep after `b6-wifi` stop) | 0x6040000 | 0x42000000 | 0x110ff |
| CONN domain left on by a resume | 0x6046000 (CONN_STATE, CONN_SRCCLKENA) | 0x42000400 | 0x110fc (26 MHz not asleep) |
| after debugfs `b6consys/power` 1, 0 | 0x6040000 | 0x42000000 | 0x110ff |

So only the first 90 minutes of a sleep were at the low current. Fix (#156): b6-consys's PM notifier
(PM_POST_SUSPEND, before user space runs) does the normal power-on to the chip ID and off again while CONNSYS is
unused; three sleeps in a row then stay at r13 0x6040000 / 0x110ff with the domain off. Open: the long-sleep
current with the fix (the journal now has the battery at every timed wake: `b6-suspend` "sleeping again, battery
…"); earlier single-period figures: 6.8 mA (#136), 12.7 mA on Debian (short run).

Also fixed: the battery-empty power-off, started by b6-system at a timed wake, was frozen by the next sleep for
two more periods (16:44 → 19:44). `b6-suspend` no longer sleeps again when the battery is empty (discharging and
≤ 2 % or < 3.45 V), and `b6-power` sets the sleep loop's cancel flag.

Seen during the tests, open: WiFi on 5 GHz channel 60 at −72…−75 dBm lost 70–90 % of pings (143 TX retries for 61
packets at a fixed VHT MCS 9 rate): rate selection on a weak link.

### Sleep and wake speed (2026-12-18, #160 → #163, `work/device/2026-12-18_sleepspeed/`)

Measured with a timer wake and the launcher in front (`pm_print_times`, function_graph with a 4 ms threshold in
a tracing build; times from "Enabling non-boot CPUs" on the kernel clock). All findings certain (trace).

| Step of the wake | #160 | #163 |
|---|---|---|
| Kernel resume until tasks run | 0.55 s | 0.29 s |
| … of that `edt_ft5x06_ts_resume` (300 ms reset settle time) | 314 ms | 8 ms |
| Script work before `einkctl resume` (battery, interrupt counts, logger, battery log) | ~0.15 s | ~0.03 s |
| ICN6211 enable (stock 100 ms wait, 24 writes, 24 read-backs at 100 kHz) | 0.18 s | 0.17 s |
| ICN6211 ready → rails on (copy, index, 29 frames generated, power on) | 0.55 s | 0.24 s |
| … of that the FNV hash of the generated frames | 0.29 s | 0 |
| GC16 scan (29 frames) | 0.37 s | 0.37 s |
| **Wake interrupt → screen complete (first GC16)** | **1.75 s + script** | **1.16 s** |
| → the apps' own redraws done (4-pass Default job) | 2.25 s | 1.87 s |

Real flow on the production kernel #164 (`b6-suspend now`, KOReader in front, timer wake counted as wanted,
USB connected): wake interrupt → screen complete **0.99 s** (kernel resume 0.07 s without the tracer, script
0.17 s, bridge enable 0.19 s, generation and power on 0.2 s, GC16 0.37 s). Sleep: start → sleep screen complete
1.05 s, of which KOReader needs 0.67 s to draw it; KOReader's "extra redraws" add three more GC16s (display off
2.2 s after the start; without that setting about 1.7 s); WiFi off and the bookkeeping follow with the
screen already dark, suspend entry 1.1 s after display off. No `b6/dither2.bin` load error at the suspend.

Changes: patch 0031 (touch: the reset is released in the resume callback, register restore and irq enable
300 ms later from a work item; a suspend inside that time cancels it); the frame hash is off unless debugfs
`b6eink/hash` = 1 (it also cost 80 ms of every 8-frame DU update: every update in normal use is faster by 10 ms
per frame); `b6-suspend`: `post` runs directly after the wake decision, the journal line and the battery log
after it; one `b6light -t set C W` instead of two fades; `b6light` does not rewrite an unchanged level file
(the write waited 160–190 ms for the eMMC's runtime resume); einkd's sleep settle 2 s → 0.6 s (the kernel
finishes the queue before the display goes off, `docs/eink-engine.md`). Sleep side: `pre` (sleep screen) runs
before the "suspending" journal line and `wake_setup`.

Frontlight order (2026-12-18, the owner: the sleep screen's flashes were lit, bright in the dark): `b6-suspend pre`
saves the light setting and switches the light off first (fade ≤ 0.2 s), then runs `einkctl sleep`; measured with
KOReader in front: light off 0.35 s after the start, first sleep GC16 complete 0.97 s later. `post`: with
`WAKE_LIGHT=after` (default, `/etc/b6-power.conf`) the light comes back when the wake update is on the panel:
einkd answers `einkctl resume` with "redraw" when an app drew the sleep screen (it repaints, an update follows;
with the launcher in front nothing is drawn and the light is back at once), then `b6-suspend` polls the driver's
`b6eink/state` until a newer update is finished (at most 1.5 s). Measured: update complete 0.92 s after `post`
started, light on 0.37 s later (state poll + fade), `post` 1.28 s in all. `WAKE_LIGHT=with`: the light at once,
as before. A light that was off before the sleep is not touched.

Shutdown: einkd did not exit on SIGTERM when the signal arrived outside `poll` (it recomposes as its clients
go): every reboot and power-off waited systemd's 90 s. Fixed with `ppoll` and a signal mask; einkd stops in
0.2 s, a reboot reaches the shell in 16 s (with the RAM-console fix, `docs/bootloader.md`).

Left as it is: the ICN6211's 100 ms wait (stock timing), its I2C bus at 100 kHz (shared with the TPS65185),
rails on only with all frames generated. Possible next step (not done): generate the first update while the
bridge enable waits (about 0.15 s); the commit copy (32–39 ms per full screen, uncached reads of the dumb
buffer). WiFi is back about 2.5 s after the wake, associated after 5 s (unchanged).

### Power key presses in a row (2026-12-20, #190, `work/device/2026-12-20_powerkey/`)

The owner: on → off → on was not instant, the key did not react for some time after a press. Cause (strong
evidence: script logic, and the journal of the presses shows none accepted inside the window): `b6-power-key`
ignored every press for 3 s (whole seconds of uptime: up to 4 s) after each `post`, meant for the press that
woke the reader, but applied after the USB screen toggle too. Three more ways a press was lost: a press while
`b6-suspend now` was waking up (screen, WiFi) only set the cancel file, which nobody read any more; a press
while WiFi stopped (1 s) was seen only at the next loop start, i.e. after the reader had slept; in the USB
path a press during `pre` started a second `pre`. The speed of the single steps was not the cause (table
above; measured again below).

New rules (`b6-suspend`, `b6-power-key`; phase files in `/run`, self-test `test_b6suspend.py`):

| Press arrives | Result |
|---|---|
| while the reader sleeps or enters the suspend (`b6-suspend.asleep`) | it is the wake press: awake, nothing else (`b6-suspend.pressed`) |
| ≤ 1.5 s after a power-key wake whose press was not handled yet (`b6-suspend.wakepress`, 1/100 s) | swallowed once |
| while the sleep screen is drawn or WiFi stops | cancel: checked again right before the kernel is asked to sleep |
| while the reader wakes up and the screen is not on yet (`b6-suspend.waking`) | ignored (2026-12-21, below) |
| after the screen is on, while the script finishes (`b6-suspend.woke`: WiFi, logs) | sleeps again when it is done; a second press takes that back |
| USB (computer), a screen toggle still running | waits for it (`b6-screen.lock`), then toggles |
| any other time | acts at once: no time window |

Also: the light's fade (0.35 s) no longer delays the sleep screen: it runs beside einkd's sleep handshake and is
awaited before `pre` returns (2026-12-21; for one day the light went out without a fade, the owner: keep the fade).
Measured with KOReader in front (`work/device/2026-12-21_fade/`): light at 0 0.36 s after the key, EPD rails on at
0.78 s, sleep screen complete at 1.15 s (as without the fade): the flash is not lit;
the WiFi stop (1.1 s) runs in the background while the sleep screen is drawn and is awaited before the first
suspend.

Measured on the reader (#190, USB connected, KOReader in front, key script started by hand; kernel clock):

| Step | Time after the press |
|---|---|
| Off: first sleep GC16 starts / complete | 0.5 s / 1.1 s |
| Off: KOReader's three further GC16s complete, display off | 2.2 s |
| On: redraw reaches the kernel | 0.25 s |
| On: bridge enabled / rails on / GC16 complete | 0.40 s / 0.62 s / 0.98 s |
| Real sleep (`now`, timer wake): start → suspend entry | 2.37 s (0.21 s after display off; was 1.1 s) |
| Real sleep: suspend exit → redraw in the kernel → GC16 complete | 0.38 s → 1.13 s |
| Six presses in a row, three of them 0.4 s apart and one 0.2 s after a screen-on | all acted, in order (pass) |

Not checked then: the real key around a real sleep; the owner's try on 2026-12-21 found a fault ("Reader asleep
again right after a wake" below). Left: the screen-off time is KOReader's four full flashes (next change:
one GC16); with the launcher in front nothing is drawn at screen off or on (no sleep screen of its own), only the
light changes; `b6keys` acts on the release of a short press (a hold is the power menu).

### Reader asleep again right after a wake (2026-12-21, #193, `work/device/2026-12-21_wake-again/`)

The owner, real key off USB: some wakes ended with the reader going back to sleep as soon as the light was on; and
the wake is slower with KOReader in front.

**Asleep again.** Journal of two cases: `b6-power-key` logged "press while waking up: sleep again" 80 ms and
108 ms after the kernel's `PM: suspend exit`, too early for a second press by hand: it was the wake press itself,
not swallowed. Cause (strong evidence: fits both timelines and the script logic; not reproduced, it needs a hand
on the key): a press while the kernel was already entering the suspend (tasks freezing, devices suspending,
about 0.3 s) did not stop it, because the key interrupts counted as wake events only once armed for the sleep.
The reader slept anyway; that press left `b6-suspend.pressed` (or its script was frozen and ran after the wake),
and at the next wake this mark removed the stamp for the real wake press, which then counted as "press during
the wake-up: sleep again". The second case followed from the first: the reader went to sleep unexpectedly,
the owner pressed during that entry. Changes:

- Kernel patch 0032 (`mtk-pmic-keys`, test `tools/tests/test_pmic_keys_wakeup_patch.py`): a wakeup key reports
  a wakeup event on every edge (active while held, at most 5 s, and 300 ms after the release; wakeup source
  `mt6357-keys`). A suspend on its way is aborted at the press, and `wakeup_count` blocks until user space had
  time to see it.
- `b6-suspend`: after an aborted suspend it waits up to 1 s (50 ms steps) for the key script's mark and wakes
  at once (before: retried after 1 s).
- Rule change: a press while the reader wakes up and the screen is not on yet is ignored (was: sleep again). A
  press then is the wake press or impatience, not a request to sleep; "sleep again" is kept for the short time
  after the screen is on while the script still finishes.

**Wake time with KOReader** (real sleep, timer wake, 19 °C, kernel clock from `PM: suspend exit`): output
enabled +0.04 s, bridge ready +0.18 s, KOReader's repaint in the kernel about +0.48 s, rails on +0.70 s, GC16
complete +1.19 s (39 frames at 19 °C; 29 frames = 0.34 s at 25 °C and above), HD pass complete +1.77 s. Since #192
the light waited for the whole chain (GC16 + HD pass, 0.4–0.6 s more than before #192). Now `WAKE_LIGHT=after`
waits for the first finished update only (`b6eink/last` names another seq): the HD pass does not flash. The
state's `seq` cannot be used for this: a chained update is numbered while the first still runs (a first try with
it switched the light on 0.1 s before the GC16 was complete). Left: 0.3 s between "bridge ready" and the
repaint are KOReader's (closing its screensaver, repainting the page); einkd could show the image from before
the sleep itself and let the app's repaint follow (not built). With the launcher in front no update is needed:
light back about 0.4 s after the kernel.

Checked on #193: wakeup source present, a real sleep with a timer wake (KOReader in front) passes, light on
0.05 s after the GC16. Not checked: the real key (press during the sleep entry, wake press, second press).

### Night sleep 2026-12-19 (#171, `work/device/2026-12-19_nightsleep/`): scattered readings = the gauge's sleep mode

One sleep of 9.1 h, USB unplugged, WiFi off, 100 % → 96 % (101 mAh, 11.2 mA on average). Per period, from the
coulomb counter in `b6-suspend`'s journal lines:

| Period | Entered | Length | Used | Average |
|---|---|---|---|---|
| 03:24 → 04:54 | by the power key | 90 min | 7.16 mAh | **4.8 mA** |
| 04:54 → 06:24 | 0.17 s after the timed wake | 90 min | 21.36 mAh | 14.2 mA |
| 06:24 → 07:54 | 0.16 s after the timed wake | 90 min | 21.89 mAh | 14.6 mA |
| 07:54 → 09:24 | 0.16 s after the timed wake | 90 min | 19.84 mAh | 13.2 mA |
| 09:24 → 10:54 | 0.16 s after the timed wake | 90 min | 19.38 mAh | 12.9 mA |
| 10:54 → 11:13 | 1.2 s after the timed wake (first attempt aborted, retry after 1 s) | 18 min | 2.10 mAh | 6.9 mA |
| 11:13 → 12:29 | by the power key | 76 min | 10.68 mAh | 8.5 mA |

First reading: sleeps entered right after a timed wake cost 8–9 mA more. **Refuted** by a measurement of the
delay (`sleepcur.sh`, 12:45–13:57, each run a 15 s sleep, the delay, then 600 s measured; panel 21 °C):

| Delay after the timed wake | Average |
|---|---|
| 5 s | 14.21 mA |
| 0.15 s | 13.26 mA |
| 0.4 s | 14.15 mA |
| 1 s | 13.47 mA |
| 0.15 s, both clusters at the lowest frequency | 13.54 mA |
| 0.15 s | 13.80 mA |
| 5 s | **8.78 mA** |

The first and the last run are the same procedure (certain: journal, no aborted attempt in either), so the delay
is not the cause. The "two levels" these tables suggest do not exist either:

- **47 equal 5-minute sleeps** (`sleeplog.sh`, 14:12–18:08, USB unplugged, WiFi off, sleep screen, a state
  snapshot before each): 0.9–15.8 mA, mean 8.8 mA, spread evenly over the range, nearly independent from one
  sleep to the next. SPM state equal in all (r13 0x6040000, debug_flag 0x110ff). Pin configuration, power
  domains and charger registers identical in all 47 snapshots; GPIO levels and regulators differ only in items
  that do not go with the current (gpio-0 once, the cpufreq voltages); no PMIC register goes with it (certain
  for the awake state before each sleep).
- **USB connected, charger "Full"** (`usbsleep.sh`, 6 × 300 s): 0.1, 9.0, 5.6, −2.4, −0.5, 0.3 mA. A negative
  value = the counter saw charge going into the battery while the charger was idle.
- Voltage as a second measure (OCV slope 11.7 mV per 1 % near 4.25 V): the night's 04:54 → 10:54 drop of 28 mV
  is about 52 mAh (8.6 mA) where the counter showed 82.5 mAh (13.8 mA).

**Cause (certain for the scatter, A/B below): the MT6357 gauge's own sleep mode.** `FG_SON_SLP_EN` (FGADC_CON0
bit 8) is set after power-on; with it the gauge changes to a slow mode while the current is below
`FG_SON_SLP_CUR_TH` (31 LSB = 9.7 mA, exactly the B6's sleep current). MediaTek's MT6765 driver clears the bit in
`fgauge_initial` (4.19 `mt6357_gauge.c`); our driver did not. Since #172 `mt6357-fg` clears it at probe
(`docs/battery-gauge.md`).

A/B on #172 (`fgab.sh`, 19:14–21:24, 27 × 300 s, blocks of 6, device attribute `son_slp`; panel 28 → 23 °C):

| Gauge sleep mode | Sleeps | Mean | Standard deviation | Range |
|---|---|---|---|---|
| off (`son_slp` 0, as stock, default since #172) | 15 | **9.73 mA** | 0.29 mA | 9.25–10.30 mA |
| on (`son_slp` 1, power-on value) | 12 | 12.80 mA | 1.63 mA | 7.64–14.06 mA |

Consequences:

- Every sleep current measured before #172 was taken in the gauge's sleep mode and is unreliable, including
  the 6.8 mA of 2026-12-12 (one 15-minute sleep) and the per-period figures above. The battery percentage was
  affected the same way (the counter over-read at night).
- **Standby current of the B6 on mainline: 9.7 mA** (strong evidence: continuous measurement, ±0.3 mA from
  sleep to sleep; absolute error of the counter's offset not checked against a reference). 2162 mAh / 9.7 mA =
  9 days; 1 % per 2.2 h. The V1 reference ("below ~6.5 mA", from one 3.3 h sleep without a 1 % step) is too
  coarse to say whether stock is lower.
- A steady counter makes A/B tests of single consumers possible: 6 sleeps of 5 minutes resolve about 0.15 mA.

Checked and not the cause (certain, register reads):

- MT6357 low-power settings (`*_OP_EN`/`*_OP_CFG`, 31 rails): equal to MediaTek's kernel list
  `PMIC_LP_INIT_SETTING` for MT6765 (suspend + deep idle users: SRCLKEN0/SRCLKEN2 low-power for VMODEM, VS1,
  VXO22, VAUX18, VIO28, VIO18, VDRAM, VUSB33, VSRAM_OTHERS; VAUD28 SRCLKEN0; VFE28/VRF18/VRF12 off with
  SRCLKEN1). The preloader/LK sets them; mainline changes none.
- Modem power domain: off (`PWR_STATUS` bit 0 clear, `MD1_PWR_CON` 0x112).

### Standby consumers found (2026-12-19/20, #173 → #174)

Method: equal 5-minute sleeps in blocks, one configuration per block, in turn (`abrun.sh`, `abrun2.sh` in
`work/device/2026-12-19_nightsleep/`), current of each sleep from the coulomb counter with the gauge sleep mode
off, USB unplugged, WiFi off, sleep screen.

Test switches in `b6pm/suspend` (#173):

| Switch | Effect during the sleep |
|---|---|
| `pins keep` (existing) | I2C0/I2C1 pins 81–84 stay in I²C mode instead of GPIO output low |
| `low 72` | GPIO72 low: supply of the touch controller and the ICN6211 off |
| `low 20` | GPIO20 low: LM3630A frontlight enable |

`low` accepts only these two pins and only drives an output that is high; never the EPD PMIC's pins. The read of
`b6pm/suspend` shows GPIO DIR/DOUT/DIN as they were during the last sleep.

**Night run on #173** (2026-12-19 22:00 – 2026-12-20 09:00, 132 sleeps, blocks of 6, `abrun-173.log`; certain for
the differences: the block means of each configuration stay within ±0.15 mA over the night, panel 23–27 °C):

| Configuration | Sleeps | Mean | sd | vs normal |
|---|---|---|---|---|
| normal sleep | 36 | 9.76 mA | 0.21 | |
| `pins keep` | 36 | 9.17 mA | 0.22 | −0.60 mA |
| `low 72` (touch + ICN6211 supply off) | 30 | 6.95 mA | 0.18 | **−2.81 mA** |
| `low 20` (frontlight chip shut down) | 30 | 9.40 mA | 0.18 | −0.37 mA |

Causes and what stock does (stock Image disassembly, `work/re/kdis.py`):

- **GPIO72 supply, 2.8 mA.** Our DT had the switch `regulator-always-on`; the touch driver's suspend (mode
  power-off) writes hibernate, then asserts the reset and "disables" the supply without effect: the controller
  sits powered in reset for the whole sleep (asserting the reset also ends the hibernate). Stock keeps GPIO72 high
  in suspend too (strong evidence: `lcm_suspend` only selects `icn_en_pins_ol`, GPIO26; `vcc_en_pins_ol` is looked
  up in the probe and used nowhere in `lcm_suspend`/`lcm_resume`/`lcm_init`), so its touch driver must leave the
  controller in a low-power state; we switch the supply off instead (measured).
- **LM3630A, 0.37 mA.** With the enable pin high and both strings off the chip is not shut down (the mainline
  driver never sets its sleep bit either).
- **I2C pin parking, 0.6 mA** with the GPIO72 supply on: the four lines are driven low against their pull-ups.
  Stock parks them (hook `mt_i2c_pll_suspend`); whether the cost remains with the supply off is part of the #174
  run.
- **TPS65185.** Stock `papyrus_pm_sleep` (called from `tps65185_all_suspend`) selects `tps65185_vcom_pins_ol` and
  `tps65185_wakeup_pins_ol`: WAKEUP low = the chip's SLEEP state for the whole suspend; `papyrus_pm_resume`
  selects `wakeup_pins_oh` and `vcom_pins_oh` (certain: pin-state pointers at offsets 152–192 of the driver data,
  names from `tps65185_get_config`). Ours left the chip in STANDBY (WAKEUP high, V3P3 switch on).

**Changes in #174:**

- DT: the GPIO72 regulator is no longer `always-on` (still `boot-on`, `startup-delay-us` 5 ms for the touch
  reset). The touch driver holds it while the system is awake, the bridge while the CRTC is on; in a system sleep
  both have released it.
- Patch 0005 (lm3630a): suspend drives the enable pin low; resume raises it, runs the probe's chip setup and
  writes the brightness of both banks (test `tools/tests/test_lm3630a_patch.py`).
- `b6-epd-pmic`: system sleep as stock: VCOM_CTRL low, WAKEUP low (GPIO only, after the minimum off time, refused
  with -EBUSY while the rails are on); resume raises WAKEUP and waits 3 ms. Nothing is restored: every power on
  writes all registers. Module parameter `sleep_in_suspend` (default Y; N keeps STANDBY for comparisons).
- Function check (certain, `chk174.log`, two 20-s sleeps through `b6-suspend`): during the sleep GPIO72, GPIO20
  and GPIO45 are low (DOUT `10000002 00000000 00800000 …`; with `sleep_in_suspend=N` GPIO45 stays high); after the
  wake the regulator has both users again, the ICN6211 init table reads back equal (24 registers, 0 differ), the
  wake update's rails come up (PG after 7 polls, `rails 0xfa00`: no fault), the frontlight is back at its values;
  touch, soft keys and frontlight work (owner).

**Measured sleep current with these changes: 5.7 mA** (night 2026-12-21, #193, a normal night's sleep of the
reader, no test run; `work/device/2026-12-21_night/`): five sleeps in a row from 02:54 to 10:16, four of 90 min
ended by the SPM timer and the last ended by the power key; coulomb counter from `b6-suspend`'s journal lines.
Per sleep 5.71, 5.68, 5.74, 5.70, 5.82 mA; 42.2 mAh in 7.37 h = 5.73 mA (strong evidence: one night, one
configuration; each figure holds a timer wake of about a second, the last one the key wake with its screen
update). Before: 9.76 mA; the single switches of the #173 run add up to 6.0 mA (−2.81, −0.37, and −0.60 if the
pin parking costs nothing with the supply off), so the EPD PMIC's SLEEP state is worth about 0.3 mA (not measured
alone). With the 2162 mAh of the battery profile: about 15.7 days of standby from full (was 9).
With the sleep-screen clock on (`clock=always`, one wake a minute): 8.4 mA, about 10.7 days (2026-12-22, #221;
`docs/eink-engine.md` "Clock on the sleep screen").

Still on during the sleep, not examined further:

- MT6357 rails enabled while awake (register snapshot decoded with MediaTek's `upmu_hw.h`): VPROC, VCORE, VMODEM,
  VS1, VSRAM_PROC, VSRAM_OTHERS, VIO18, VIO28, VEMC, VAUD28, VAUX18, VUSB33, VXO22, VRTC; their sleep modes equal
  MediaTek's table (above). Off: all RF, CONNSYS, camera, SIM, SD card, vibrator rails. VMODEM stays on in
  low-power mode as on stock although the modem domain is off.
- GPIO outputs left high by LK and claimed by no driver: GPIO28, 87, 98, 101, 102, 145, 172, 174 (function on the
  B6 unknown; the stock overlay names 87, 98, 101, 102 only in reference-board camera/fingerprint nodes; 28, 145,
  172, 174 appear nowhere in the stock DT).
- MT6371 sub-blocks (display bias, LDO, LED drivers): state not read (a full regmap dump would read the
  charger's read-to-clear interrupt flags).

Watchdog trap found on the way (certain for the cause, one observation for the hang): `wdt keep` switches the
TOPRGU watchdog on for the sleep with the timeout user space set, and systemd sets 16 s (the init: 31 s). A
20-second test sleep with `wdt keep` was reset by the watchdog after 16 s; the reader then did not boot by itself
and stayed dark to the user (old image on the panel, no reaction) until the power key was held for 20 s
(`wdt_status 0x2` in LK's RAM console at the next boot). So the watchdog is not a safety net for sleep trials:
use `wdt stop` (default) and the long press.

## Standby minimum: what is left (2026-12-22, #224, `work/device/2026-12-22_standby/`)

Start: 5.7 mA asleep without the sleep-screen clock, 8.4 mA with it (`docs/eink-engine.md`).

**SoC sleep depth: nothing deeper exists (strong evidence, vendor source + SPM status).**

- The suspend flags are MediaTek's (`mtk_spm_suspend.c`: `DIS_VCORE_DVS | DIS_VCORE_DFS | DIS_ATF_ABORT |
  SUSPEND_OPTION` = 0x80098, flags1 0); CPU, infra and DDR PHY power-down are all allowed. The idle states use
  weaker sets (`mtk_spm_idle.c`; only deep idle sets `ENABLE_CPU_SLEEP_VOLT`, because it keeps the CPU powered).
- Every sleep reports `debug_flag` 0x110ff = 26 MHz, infra, APSRC and VRF18 each went to sleep and woke, CPU
  powered down (`sleep_def.h` `SPM_DBG_DEBUG_IDX_*`); `r13` 0x6040000 = no clock or resource request from the
  modem, CONNSYS or the SSPM (`pcm_def.h` `R13_*`: only EMI idle and two acks).
- VCORE has no hardware low-power entry in the PMIC (`HW0_OP_EN` 0): MediaTek's MT6765 table has that line
  commented out (`pmic_initial_setting.c`, `CONFIG_MACH_MT6765`); the SSPM handles it after the `SPM_SUSPEND` IPI,
  which we send as stock does. Not observable from Linux: the VCORE voltage during the sleep.

**Unclaimed pins (certain for the pin state, pinctrl debugfs `pins`; function unknown).** Of the eight outputs
listed above only four are GPIO outputs driven high: GPIO28, 87, 172, 174. GPIO97/98/101/102 are in function
mode 4 = SPI5 (MI, CSB, MO, CLK; the stock overlay knows them only as the reference board's fingerprint SPI),
GPIO145 is the PMIC wrapper's chip select (in use), GPIO99/100 are camera clocks in function mode (off). No stock
DT node names 28, 172 or 174; no stock pin capture of them exists.

**MT6357 rails (certain, register snapshot `mt6357-awake.txt` decoded with `upmu_hw.h`).** User SRCLKEN0 = bit 1
of `*_OP_EN` / `*_OP_CFG` (bit 0 = software; cfg 1 = low-power mode, 0 = off). Low power while the SoC sleeps:
VMODEM, VS1, VSRAM_OTHERS, VIO18, VIO28, VAUX18, VAUD28, VUSB33, VXO22, VDRAM. No sleep mode at all: VEMC (eMMC
VCC, as in MediaTek's table), VPROC and VSRAM_PROC (SSPM). MediaTek's own modem power-off hook for this PMIC
(`vmd1_pmic_setting_off`) is empty: VMODEM is not switched off even with the modem down, so it stays untouched.

**MT6371 (charger chip) sub-blocks (certain, single-register reads through regmap debugfs: `dd bs=8 skip=REG
count=1` on `regmap/3-0034/registers` reads exactly one register, so the read-to-clear interrupt flags
0x1c0–0x1df are never touched; `mt6371-config.txt`).** Flash LED off (0x17e 0x00), LDO off (0x181 bit 7 clear),
display bias off (0x1b1 0x32: VPOS/VNEG enables clear). **The LCD backlight block is enabled**: `BL_EN` 0x1a0 =
0x7e = enable bit 6 + all four channels, brightness registers at 510 of 2047. LK switches it on as on the
reference board; the B6 has no LEDs there (the frontlight is the LM3630A), and no driver on mainline switches it
off.

**Test switches (#224, `b6-pm`)**: `b6pm/suspend` `low N` now also takes 28, 87, 172, 174; `spi5 park|keep`
(97/98/101/102 as GPIO output low during the sleep); new file `b6pm/rails`: `vaux18|vaud28|vio28|vemc|vusb33
off|lp|on` (what the LDO does while SRCLKEN0 is low; the PMIC switches by itself, nothing runs in the suspend
path) and `bled on|off` (MT6371 `BL_EN` bit 6). Function check (certain, `check1.log`, `check2.log`: one 20-s sleep
per configuration): every configuration sleeps and wakes with `debug_flag` 0x110ff and no kernel error; the pins
read low in the sleep snapshot; the eMMC is back after VEMC was off (the mmc core puts the card to sleep with
CMD5 and re-initialises it at every resume anyway); accelerometer, thermal sensor and battery temperature read
after VIO28 / VAUX18 were off.

**Measured (night 2026-12-22/23, #224, `night.log`): no single switch saves much (strong evidence).** 60 timed
sleeps of 600 s on battery (98 → 96 %, battery 27 → 23 °C), configurations in turn with a stock-state sleep
every third to fourth slot; every sleep reached the full SoC sleep (`debug_flag` 0x110ff, wake by the timer),
no kernel errors. Stock state: 16 sleeps, mean 954 µAh = **5.72 mA**, standard deviation 30 µAh (0.18 mA) per
sleep: more scatter than the counter's 11 µAh step, so four sleeps per configuration resolve about ±0.07 mA.
Difference to the two neighbouring stock-state sleeps (mean of 4, standard error):

| configuration | difference | reading |
|---|---|---|
| MT6371 backlight block off | −0.09 mA (0.06) | small, within 2 σ |
| GPIO28 low | +0.12 mA (0.07) | not better |
| GPIO87 low | +0.14 mA (0.05) | worse: leave high |
| GPIO172 low | +0.05 mA (0.10) | nothing |
| GPIO174 low | −0.02 mA (0.06) | nothing |
| SPI5 pins parked | +0.05 mA (0.07) | nothing |
| VEMC off | −0.07 mA (0.05) | small, within 2 σ |
| VIO28 off | −0.19 mA (0.08) | likely a saving |
| VAUX18 off | −0.16 mA (0.15) | unclear |
| VAUD28 off | reads 0.07–0.20 mA | **not a measurement**: the coulomb counter stops (see below) |
| VUSB33 off | 6.2 / −6.7 / 3.4 / 3.2 mA | not measured: slot after VAUD28, the counter is still off |

- **VAUD28 supplies the gauge's measuring path (strong evidence).** With it off in the sleep the counter reads
  about 20 µAh per 10 minutes, and the next sleep (VUSB33's slot, VAUD28 back in its low-power mode) still
  reads wrong in both directions. MediaTek keeps this rail for the same reason, most likely. It must stay; a
  VUSB33 measurement needs a slot that does not follow VAUD28.
- **The unclaimed pins are not a consumer**: none of the four outputs nor the SPI5 pins saves anything when
  low; two cost slightly more (a pull-up or a load that is active low: guess). They stay as LK leaves them.
- **What remains is the sum of the small ones** (VIO28, VAUX18, VEMC, backlight block: together −0.5 mA if
  they add up, about 9 %): to be confirmed as one configuration (`sum`) against the stock state, which
  resolves much better than four separate ones. The bulk of the 5.7 mA is not in any of these switches: it
  is the SoC's sleep state itself (DRAM self-refresh, VCORE/VSRAM in their low-power modes, PMIC quiescent
  current: guess, no measurement can separate them without opening the device).
- **Modem rail (#225, `vmodem off|lp`)**: function check 2026-12-23 (`check3.log`, 20-s sleeps on USB): with
  VMODEM off, alone and together with the four above, the reader slept fully and woke by the timer, no kernel
  errors, eMMC, accelerometer and thermal sensor work afterwards.

**Confirmation run (2026-12-23, #225, `work/device/2026-12-23_standby2/confirm.log`): nothing to gain
(certain for these switches).** 30 sleeps of 600 s on battery, stock state every second slot, all with
`debug_flag` 0x110ff:

| configuration | sleeps | mean |
|---|---|---|
| stock state | 15 | 5.65 mA |
| `sum`: VIO28 + VAUX18 + VEMC off, backlight block off | 5 | 5.61 mA |
| VMODEM off | 5 | **8.69 mA** |
| `all`: `sum` + VMODEM off | 5 | 8.58 mA |

- The four small ones together save 0.04 mA (standard error 0.1 mA): the night's −0.1…−0.2 mA were scatter.
  Nothing is made permanent; the rails, the backlight block and the pins stay as LK and MediaTek leave them.
- **VMODEM off costs 3 mA.** MediaTek's choice to keep the modem rail is right on this board too (cause
  unknown; guess: with the rail gone the isolated modem domain's inputs float, or another block hangs on it).
- **The 5.65 mA is the floor of this board with these means** (SoC sleep state as MediaTek defines it, all
  known board consumers off). What can still lengthen standby is time asleep, not current: the clock's
  minute wake, and a power-off after N days asleep.

**CONNSYS stuck after this run (2026-12-23 → 25, open, `wifi-fail.txt`, `conn-state.txt`).** From the run's
end (or some time after it: the kernel journal before 2026-12-24 08:46 was rotated away) every CONNSYS
power-on read chip ID 0 (`on: ip_ver 0x00000000 (10 tries)`), about 1860 times: once per clock wake (the
power-on-and-off that `b6-consys` does after every resume to get the CONN domain off) and at every WiFi
start. Consequences: no WiFi; the CONN domain stayed on (`pm_genpd_summary` conn "on"), the sleeps ran at
`debug_flag` 0x110fc with `r13` 0x6046000 (CONNSYS holds its 26 MHz request), the known ~20 mA state: the
battery went from 96 % to 53 % in 47 h (≈ 19 mA). The PMIC was not the cause (register dump against the one
of 2026-12-22: only the CONNSYS LDOs off and DVFS voltages differ; VMODEM in its stock state). A reboot
cured it. Not reproduced by one 20-s VMODEM-off sleep followed by a WiFi start. So the clock cost on #225
could not be measured in these two days. Also not reproduced by one 10-minute VMODEM-off sleep on USB
(2026-12-25: chip ID read at the second try as always, WiFi up, `debug_flag` 0x110ff).
Open: the trigger (the run's last sleep was a 10-minute VMODEM-off sleep: suspect, not shown).

**Fault record (#226, 2026-12-25).** The cause cannot be fixed without seeing the state once, and a retry is no
cure (WiFi starts already power-cycle and retry: that failed for two days). So `b6-consys` now keeps the state:
- a chip ID failure that follows another one (one alone is normal: the first power-on of every boot) is a
  fault; the first of a boot is kept in debugfs `b6consys/fault` ("none" otherwise): time, count, and the
  power state at the failed power-on, after the power-off that followed, and now (read-only: SPM `PWR_STATUS`,
  `PWR_STATUS_2ND`, `CONN_PWR_CON`; infracfg bus protection and its status; TOPRGU `SWSYSRST`; the three
  CONNSYS LDOs; runtime PM; the IDs read);
- the resume path repeats a power-on without the chip ID once; while a fault stands, one attempt per wake and
  no "on:"/"off" lines (they filled the journal until the fault's begin was rotated away);
- `b6-suspend` copies the record once per boot to `/var/log/b6-consys-fault.log` and writes a journal line;
- no automatic reboot (the owner 2026-12-25: "Show a message and let the user decide. Also show a warning in
  the statusbar and wifi settings"). #227: sysfs attribute `fault` (0/1, world-readable) on the device
  `18002000.wifi-consys` and a change uevent (`B6_CONSYS_FAULT=1|0`) when a fault begins or ends. `b6-system`
  shows a warning icon in the status bar while it stands and one notice when it begins (overlay page 4:
  Restart / Later; Later keeps the icon and does not ask again for this fault); Settings → WiFi shows a
  warning text. Host test: `test_qt_system.py` `wifi_fault`.
Test (certain, `work/device/2026-12-25_consysfault/faulttest.log`): parameter `id_fail_test`
(`/sys/module/b6_consys/parameters/`) treats every chip ID read as failed: record written at the second
failure, WiFi start fails, log quiet; with the test off "chip ID back after 6 failed power-ons", WiFi up.
Reference values of a **healthy** cycle from that test (the injected failure changes nothing in the
hardware): on = `pwr_sta` bit 1 set, `conn_pwr_con` 0x10d, protection bits 13/14/16 and `prot1` bit 18 clear;
off = `pwr_sta` bit 1 clear, `conn_pwr_con` 0x112, those protection bits set, domain "off-0".

## Clock wake: what a minute of the sleep-screen clock costs (2026-12-27, #238/#239, `work/device/2026-12-27_clockcost/`)

Measured on the reader with `tools/b6_clockcost.sh` (battery, 24-25 °C, 10 wakes per phase, clock minutes of 10 s, coulomb
counter). The current asleep varies between runs (5.4-6.7 mA, counter steps of 11 µAh); all phases below use the mean of
seven sleep runs, 6.04 mA. One phase is good to about ±1.5 µAh per wake.

| per wake | v1.2.0 | #238/#239 grey digits | dots (DU) |
|---|---|---|---|
| kernel suspend and resume only | 4.4 µAh | 3.3 | |
| + `einkctl sleep-clock` | 33.0 | 23.3-25.6 | 17.7-18.9 |
| b6-suspend itself (`real`) | 37.0 | 24.4 | 16.1 |
| asleep with the clock, calculated | 8.3 mA | 7.5 mA | 7.0 mA |

(v1.2.0 with the clock over 95 min of real sleep: 8.24 mA.) What changed:
- Driver, "eink stock" bit 23 alone (`STOCK_CHANGED`, waveform gc16 or du): only pixels whose source value changed are
  driven, the others keep the dithered level the panel has; no whole-layer index and dither pass. Known, idle image
  only, else an ordinary update of the area.
- Driver: frames are built and copied only in the rows an update drives, plus those the buffer held before (a digit: a
  seventh of 1.4 MB x 34 frames); b6eink's CPU time per wake 0.17 → 0.07 s.
- einkd: rims prepared once per font, the box of the changed pixels only.
- `b6-clocksleep` (`einkd/b6clocksleep.c`): the alarm / suspend / new time loop in one process instead of about 25 per
  minute; every other wake, USB power, low battery or error goes back to b6-suspend, whose loop stays the fallback.
- CONNSYS: the PM core skips the device (`dev_pm_syscore_device`), so genpd no longer switches the CONN domain on at every
  resume; the power cycle after a sleep runs only if the domain is on nevertheless (warning in the log; none seen).
- Bridge: 10 ms instead of 90 ms wait after a system sleep too, when the supply was on before the enable (since the touch
  panel's resume). 0 registers differ in all wakes; a mismatch still repeats the init with the board's timing.

A wake now: 90 ms to the bridge, 90 ms to the rails, 0.43 s drive (34 frames at 21-24 °C, 29 from 25 °C), 0.12 s rails down.
The drive is what is left. The option "Lower-power clock" (Settings → Sleep screen, `einkctl sleep-screen digits=dots`)
makes every minute a DU (18 / 10 frames): it needs black and white pixels wherever a digit can be, so the sleep
screen shows in dots there. Off by default: seen on the reader by the owner 2026-12-27, looks a bit worse. (White
plates behind the digits do the same and were rejected for the look.) A first DU comparison was wrong: einkd widened
these updates to the whole screen (auto clean rule in `kms_stock`).

Night of 2026-12-27 (clock "Always", fine digits, on battery, `work/device/2026-12-27_night/`): asleep 7.26 mA
(24 min) and 7.45 mA (22 min) by the gauge's charge counter (certain). The whole night averaged 14 mA: at 7 of the
suspend entries a wakeup event of the source "battery" (the gauge's `power_supply_changed` for a new level) aborted
the entry, `b6-clocksleep` returned the abort and `b6-suspend` gave up at once (its 60 s limit counted from before
the helper's sleeps): awake with WiFi until the auto sleep 10 minutes later. Fixed: the helper tries again up to 3
times unless a wake source fired, and its sleeps reset the limit (`test_b6clocksleep.py`).

With the fix (#240, 2026-12-27 12:29 to 2026-12-28 01:43, same settings, `work/device/2026-12-28_night/`): one sleep of 13 h 14 min
with 795 suspends, 94.4 mAh = **7.1 mA on average** (certain, charge counter; 8.2 with v1.2.0's code before the cheaper
clock, 14 with the fault). The kernel aborted 7 entries in it; each was tried again and the reader stayed asleep.

**Clock "While charging", v1.2.1 on battery (2026-12-28/29, `work/device/2026-12-29_battery/`):** 22.5 h asleep in four
sleeps, 134 mAh = **5.95 mA** (certain, charge counter; 5.93-6.01 per sleep), wakes only every 90 min, two aborted
entries retried at once. With the clock the day before: 7.1-7.2 mA. So 7 % per day without the clock, 8.3 % with it;
about 14 days asleep from full to empty (2054 mAh usable). The same as the floor above within the variation between runs.

### eMMC during the clock (2026-12-30, `work/device/2026-12-30_usb/`)

Before: a 16.4 h night with the clock (982 sleeps) wrote 47,345 journal lines and started the eMMC again 186 times (`PAD_DS_TUNE`,
about 0.16 s each), so in most minutes it stayed off already. The writers, and what changed:

| Writer | Change |
|---|---|
| journald: about 45 kernel information lines per wake | patch 0035 `printk.devkmsg_level`; `b6-boot-ok` sets 5 after a good boot: only warnings and errors reach the journal, `dmesg` and the RAM console keep all. A boot that is not marked good is logged in full |
| "HFP + HBP less than d-phy" warning per output enable | patch 0036: once per boot |
| systemd-resolved "Clock change detected" per wake | `LogLevelMax=notice` |
| systemd-timesyncd: saved the time to `/var/lib/systemd/timesync/clock` every minute | `SaveIntervalSec=6h` (`timesyncd.conf.d/b6.conf`) |
| `b6-clocksleep`: file system sync before every 30th sleep | every 360th (6 h); the first sleep still syncs |

A failed panel update is now a warning of its own ("b6eink: update N failed"), so the journal keeps it.

Measured with 3 s sleeps on USB power (short sleeps, not the clock itself): log level 8 / 5 = 399 / 19 journal lines for 8 sleeps;
10 sleeps after all changes, with battery logger, gauge timer, MTP and WiFi stopped = 0 writes, 0 file system transactions (certain);
12 sleeps with logger and timer running = 2 reads, 2 writes, 2 eMMC starts (origin not identified). `umtprd` logs two errors per
sleep only with a computer on the cable (few such lines from the 982 sleeps on battery).

Saving: small, under 1 % of the sleep current (estimate from 0.16 s per start; not measured). The 64 MB journal now covers far more
than two boots. Cost: a crash during a sleep leaves no information lines in the journal, only in the RAM console; a sudden loss
of power can lose what was written since the last sync (at the first sleep). Open: a night on battery with the clock.

## Awake budget (2026-12-20, #174, `work/device/2026-12-19_nightsleep/awake-174.log`)

Battery, launcher in front, untouched, 100 s per phase (`awake.sh`), coulomb counter; one run, about ±2 mA:

| Phase | Current | Difference |
|---|---|---|
| display on and idle (scanout paused), WiFi off, light off | 55.5 mA | |
| display output off (`b6-suspend pre`, no system sleep) | 35.0 mA | display path idle: 20.5 mA |
| display on, frontlight cold 159 / warm 159 | 80.8 mA | light: 25.3 mA |
| display on, light off, WiFi connected and idle (band not recorded; power save off) | 136.8 mA | WiFi: 81.3 mA |

- The CPUs are not the lever: 99.6 % of all CPU time in the cluster-off idle state in every phase, 80
  interrupts/s and 51 context switches/s at idle (certain, cpuidle residency).
- Idle is 55.5 mA here against 62 mA on #112 (2026-12-10, V1 Alpine root); not compared under equal conditions.
- Order of the consumers while reading: WiFi if it is on (81 mA, no power save), the base system awake (35 mA),
  the frontlight (25 mA at this level), the idle display path (20 mA: ICN6211 and the mm path, not separated).
- Cost of switching the display path off between updates, from the wake trace above: the bridge enable takes
  0.17–0.19 s (stock's 100 ms wait, 24 writes and read-backs at 100 kHz).

### Display output off at idle (2026-12-21, awake current step b, `work/device/2026-12-21_idleoff/`)

einkd switches the display output off (CRTC off: ICN6211, DSI, mm path; the same commit as before a sleep)
`EINKD_IDLE_OFF_MS` = 2 s after the last update and the last touch, never while a finger is down. On again:
- at a touch: the enabling commit ("eink stock" bit 22, shows nothing) runs in a thread while the app reacts;
  the app's update waits in the kernel for the rest of it;
- with an update that comes without a touch (clock, an app's own redraw): that update enables the output first.

A wake without a touch (resume with an app that redraws) counts as activity too: the first version switched the
output off again at once and the redraw enabled it a second time (found and fixed 2026-12-21).

No panel risk added: the rails are off between updates anyway and go on only with running scanout (kernel rule);
the driver keeps its knowledge of the panel image across the off.

Measured (#204, battery, launcher in front and untouched, light cold 128 / warm 102, WiFi connected with power
save, 100 s per phase, coulomb counter, A/B/A/B; certain as a measurement, ±2 mA):

| einkd | Current |
|---|---|
| output off at idle | 60.8 mA, 61.6 mA |
| output always on (scanout pause only) | 76.4 mA, 78.1 mA |

**16 mA saved** (the budget above said 20.5 mA with nothing drawn; here the clock and the launcher drew 6–14
update passes per phase). Costs (einkd `-v`, on USB): switching off 25 ms; an update without a touch before it:
commit 0.24 s instead of 0.04 s.

Stock comparison: Bigme's kernel has no such step. It stops the scanout between updates and leaves the bridge on
(idle snapshot on V1: enable pin high, display clocks on; certain for that snapshot). The 2 s are our choice.

First reaction after a pause (owner: "a bit slower"; einkd `-v`, `taps-v.log`): KOReader page turns 15–90 ms
more (it draws on release, the enable runs meanwhile); the launcher draws the pressed icon at touch-down, so
that update waited 0.16–0.20 s and the app's full-screen update 20 ms later cut it short (owner: icon
partially drawn).

**Shorter bridge enable (#206, patch 0011).** The enable was 100 ms of waiting (board timing) + 24 writes +
10 ms + 24 read-backs. Trial #205 (`icnwait.log`, module parameter `init_wait_ms`, 11–13 enables per value with
the supply on throughout): wait 90 / 40 / 20 / 10 / 5 / 0 ms after pre_enable's 10 ms: every enable read all 24
registers back equal, every update "ok"; the init step took 150 / 100 / 79 / 66 / 61 / 56 ms. Now:
- warm enable (supply on before the enable: the touch controller holds it; until 2026-12-27 also no system sleep since
  an init that passed): 10 ms (`/sys/module/chipone_icn6211/parameters/
  init_wait_ms`), init step 44–69 ms instead of 136–150 ms;
- first enable after boot and after every system sleep: the board's 100 ms;
- a failed write or a register that differs after a short wait: enable pin low and high again, the whole init
  with the board's timing.
Checked on #206: boot 90 ms, then 10 ms, after a 20 s sleep 90 ms, then 10 ms; 0 registers differ throughout.
The owner 2026-12-21 on #206: launcher icon update complete again, KOReader good, nothing else feels different
from before the output off.
Confidence: strong evidence for this chip at 27 °C; not tried cold or hot (the fallback covers a slow chip
that fails the read-back, not one that reads back right and is not ready otherwise).

### Sleep while a page is shown: measured, not built (2026-12-21, step c, `touchsleep.log`)

Idea: system sleep a few seconds after the last input with the page left on the panel, touch as wake source.
Trial kernel #207 (touch node `wakeup-source`: the edt-ft5x06 driver then stays on in a sleep; `TOUCH_WAKE` in
`b6-suspend`; both removed again). Battery, 180 s sleeps, coulomb counter between b6-suspend's own readings
(includes about 1 s awake at each end), one run each:

| Sleep | Current |
|---|---|
| normal (touch supply off), before / after | 6.9 mA / 6.9 mA |
| touch controller on, I2C pins parked | 11.2 mA |
| touch controller on, pins kept | 11.4 mA |

The touch controller costs about 4.4 mA asleep (certain as a measurement); pin parking makes no difference.
Estimate for reading with WiFi off: about 16 mA average instead of 35 mA (a page every 40 s, 6 s awake per
page; a guess), for 0.3–0.5 s more per page turn (estimate), WiFi unusable meanwhile, frontlight and clock
needing extra work. Not checked: whether a tap that wakes is delivered.

**Decision (the owner 2026-12-21): not built.** The goal is the lowest consumption that keeps interaction and use
(downloads) fast; a delay on every page turn is not worth it. The awake state stays: display output off at
idle, WiFi power save.

## cpufreq and Vcore: study (2026-12-12)

- **Vcore: done.** Mainline #116 runs VCORE at 700 mV (= V1) since `b6pm/dvfsrc` "start" (DVFSRC + SPM firmware
  do Vcore DVFS on their own; certain: regulator readback, `work/device/cpufreq-ml116-state.txt`).
- **CPU: open.** Mainline has no cpufreq; LK leaves ARMPLL_L (cpu0-3) 1.5 GHz, ARMPLL (cpu4-7) 920 MHz, CCIPLL
  600 MHz, VPROC 800 mV, VSRAM_PROC 900 mV (certain: `clk_summary`, regulators).
- V1 (`work/device/cpufreq-v1.txt`, read-only): two policies, cpu0-3 "L" 900 MHz–2.2 GHz, cpu4-7 "LL"
  400 MHz–1.6 GHz, 16 OPPs each, CCI 300–1048 MHz, governor schedutil; one VPROC (MT6357) for both clusters and
  the CCI. The B6's bin matches none of the 4.14 source tables (`cpufreq_v1/src/mach/mt6765`) nor the DT
  `dvfsp@110c00` tables (2.0/2.2 GHz tops: not this bin). The signoff table is built into the stock 4.19 Image
  (offset 0x1828da8, 48 rows `MHz, PMIC step, post-div, clk-div`; 3 more bins before it): L 2200 MHz @ 1200 mV
  … 1750 @ 850 … 900 @ 600, LL 1600 @ 1200 … 1050 @ 850 … 400 @ 600, CCI 1048 @ 1200 … 300 @ 600. EEM lowers
  the CPU voltages per chip (L top 1200 → 975 mV, 1750 MHz 850 → 768.75 mV; lowest 612.5/618.75 mV; CCI
  unchanged) (strong evidence: frequencies equal `/proc/cpufreq`, EEM values equal `/proc/eem/*/eem_status`).
- DVFS is "hybrid": the kernel writes the OPP table into CSRAM (`dvfsp` reg[1], 0x110c00) and requests an OPP
  index per cluster; the SSPM firmware switches PLL, VPROC and VSRAM (and the CCI). CSRAM layout on V1
  (`/proc/cpuhvfs/dbg_repo`): words 0-3 guard, per cluster 16 × `(pmic_step << 16) | MHz` then 16 ×
  `(clk_div << 16) | post_div` (cluster 0 at word 4, 1 at 40, CCI at 76), PPM limits at 200, current VPROC/VSRAM
  at 203/204 (µV/10), SSPM log from word 244 (certain: decoded values equal `/proc/cpufreq`). Start: IPI
  `IPI_ID_CPU_DVFS` (SSPM mailbox 0, slot 3, 4 words: cmd + 3 args) `DVFS_INIT_PTBL`, then `DVFS_INIT`; request:
  CSRAM write (`cpuhvfs_set_cluster_load_freq` / `cpuhvfs_set_dvfs`) (4.14 source; the 4.19 command numbers and
  request slot still to be confirmed in the stock Image).
- Routes for mainline:
  - A (stock route): SSPM IPI (mailbox 0, also the base for the SPM suspend IPI later) + a small cpufreq driver
    that writes the stock table into CSRAM and posts OPP indices; the SSPM does the switching as on V1.
  - B (upstream route): `mediatek-cpufreq` with OPPs in the DT; needs an MT6765 MCUCFG CPU-mux clock driver, CCI
    scaling (`mtk-cci-devfreq`), a compatible entry; the kernel drives PLLs and the shared VPROC itself.
  - Both without EEM: signoff voltages from the Image table (25–225 mV above V1's EEM values).
- Expected gain (guess): little at idle (cluster-off dominates the 62 mA); lower energy under load and up to
  2.2/1.6 GHz instead of 1.5 GHz/920 MHz.
- **Route A chosen (the owner 2026-12-12) and working (#117, 2026-12-12):** `mainline/drivers/b6-cpufreq.c` (patch
  0023, DT `sspm-dvfs@110c00`). Confirmed before: stock Image `cpuhvfs_set_init_ptbl`/`_init_sta`/
  `_cluster_on_off` send commands 0/1/2 via `sspm_ipi_send_sync_new(1, polling, buf, 4, &ack, 1)`;
  `cpuhvfs_set_dvfs` writes CSRAM 0x37c + 4 × cluster; V1 mailbox read-back (`kmod/b6mcdi`, now with SSPM mailboxes
  0/2): slot 3 = ack 0, slots 4/5 = last CLUSTER_ON args; mailbox 2 slots 3/4 = SSPM log positions (the SSPM sends
  DVFS log notices, no ack; the driver clears mailbox 2 OUT_IRQ, SPI 207). CSRAM survives a warm reboot (V1's
  values were still there at probe).
  - `start 8`: 4 IPIs acked; schedutil on two policies (cpu0-3, cpu4-7); SSPM switches PLLs, VPROC and VSRAM
    (VSRAM = VPROC + 100 mV, min 850 mV); the regulator read-back follows the SSPM's values (certain).
  - Speed check (others offline, shell loop): LL 400/745/1050 MHz → 15.43/8.25/5.85 s, L 900/1750 MHz →
    6.84/3.51 s: time × frequency constant (6.15 G cycles), i.e. the clocks really change (certain;
    `work/device/cpufreq-ml117-bench2.txt`). Cluster hotplug off/on sends CLUSTER_ON_OFF, no errors.
  - Idle: VPROC 643.75 mV (before 800 mV; V1 619 mV with EEM).
  - Default top OPP 8 (1750/1050 MHz at 850 mV signoff; L above LK's 1.5 GHz, LL above 920 MHz) until thermal
    limits exist; `b6-pm up` starts it (`CPUFREQ`, `CPUFREQ_TOP` in `/etc/b6-pm.conf`).
  - Open: current measurement (idle, load), thermal limits, EEM.

### Scheduler view of the two clusters (2026-12-20, #175)

- Until #174 the DT had no `capacity-dmips-mhz`: `cpu_capacity` read 1024 for all eight cores, the scheduler
  placed tasks without knowing that cpu0-3 reach 2.2 GHz and cpu4-7 1.6 GHz (certain, sysfs).
- #175: the stock DT's values (cpu0-3 1024, cpu4-7 801). With the cpufreq policies the kernel scales them by the
  maximum frequency: `cpu_capacity` 1024 / 582 (certain). A busy shell loop started on cpu4-7 ran on cpu0-3 two
  seconds later in 6 of 6 tries.
- Not done: an energy model (stock `dynamic-power-coefficient` 275 / 85), so no energy-aware placement. Both
  clusters share VPROC, so the gain is expected to be small (guess); candidate after the awake-current work.
- Scaling as before: schedutil on two policies, 16 OPPs each through the SSPM, normal mode capped at
  1750/1050 MHz, cpuidle governor menu with core-off and cluster-off (99.6 % cluster-off at idle).

### Energy-aware scheduling (2026-12-20, #183)

Stock runs EAS with MediaTek's own energy tables. Mainline needs three things: different capacities (#175), the
schedutil governor on every policy (given) and an energy model per cluster. `b6-cpufreq` registers one through
cpufreq's `register_em`: active power per OPP = C · V² · f, with stock's `dynamic-power-coefficient` (DT: 275 for
cpu0-3, 85 for cpu4-7) and the VPROC voltages in use (the per-chip table when `b6-pm` has loaded it).

- Model on this chip (per-chip voltages): cpu0-3 100 mW at 900 MHz … 605 mW at 2.2 GHz; cpu4-7 14 mW at 400 MHz …
  127 mW at 1.6 GHz (`/sys/kernel/debug/energy_model/`).
- Active (certain): `root_domain 0-7: pd4:{ cpus=4-7 nr_pstate=16 } pd0:{ cpus=0-3 nr_pstate=16 }`,
  "starting EAS" in the kernel log with `sched/verbose`.
- Placement (`work/device/2026-12-20_wifi-ps/eas.sh`, 100 samples per task): a light periodic task (2 ms of work
  every 20 ms) runs on cpu4-7 in 94–96 % of the samples with EAS and on cpu0-3 in 100 % without
  (`sched_energy_aware` 0); a busy loop runs on cpu0-3 in both cases.
- Limits: both clusters share VPROC, so the rail follows the higher request; a per-cluster model cannot express
  that and is a little optimistic for the cluster that asks for less. The saving in mA is not measured yet (needs
  a battery run with and without `sched_energy_aware`).

## Thermal limits (2026-12-12, kernels #118–#121)

- Stock: thermal controller at 0x1100b000 (5 CPU sensors TS1-TS5 on two controllers: TS1-3 at offset 0, TS4/5 at
  0x100, AUXADC channel 11, TS buffer = apmixedsys TS_CON0 bits 29:28), calibration from eFuse words 100-102
  (stock `get_devinfo_with_index`), formula `raw_to_temperature_roomt` (slope 153.4 + O_SLOPE, ADC_GE gain, ADC_OE
  cancels) (certain: `thermal/mt6765/src/mtk_tc.c`, 4.14 source). Same register layout as the upstream MT8183/MT8365
  entries of `auxadc_thermal.c`; calibration bit fields = upstream V1.
- Stock Android policy (`vendor/etc/.tp/thermal.conf`, obfuscated, decoded to `work/thermal/`, not committed):
  `tzcpu` trips 117 °C system reset, `cpu_adaptive` from 55 °C with target Tj 85 °C (`clctm`), sampling 200 ms;
  battery 60 °C, PMIC 136 °C reset (certain: decoded text).
- Mainline (patch 0024): `mediatek,mt6765-thermal` entry (5 sensors, 2 controllers, per-controller sensing points
  0x7/0x3, TS_CON0 buffer bits 29:28) with the stock formula; DT `cpu-thermal` zone: passive 85 °C (step_wise,
  both cpufreq policies as cooling devices), critical 117 °C (orderly power-off), polling 1 s (200 ms while
  passive). The stock hardware protection (TEMPPROT → SPM reset at 117 °C) is not ported.
- The eFuse block (0x11c50000) reads as zeros from Linux (#118, certain); LK passes the eFuse words in
  `/chosen/atag,devinfo` (count + 200 words; word i = stock devinfo index i, certain: the thermal words equal V1's
  log). `mainline/drivers/b6-devinfo.c` (patch 0025) exposes them read-only as nvmem with fixed cells (thermal
  calibration at 0x190, CPU segment at 0x78); `add_legacy_fixed_of_cells` is required, otherwise
  `auxadc_thermal` silently runs on default calibration (#119: 11.7 °C).
- #120/#121: idle 29.7–30.6 °C (V1 31.1 °C, host calculation with this chip's calibration 29.5–30.3 °C; certain);
  8 busy CPUs at top OPP 8 (L 1750 / LL 1050 MHz) for 30 s: 44.5 °C, back to 30.8 °C 10 s after the load
  (`work/device/thermal-ml121-load.txt`). Emulated 90 °C (`emul_temp`): cooling state 1 on both clusters, max
  1617/948 MHz, released at the real temperature (#121). #120 showed no limit: b6-cpufreq's table had invalid
  entries above the top OPP, and `cpufreq_cooling` indexes the table by state → compact table since #121.
- Raising `CPUFREQ_TOP` above 8 is now possible thermally (open: decision, measurement, EEM first: the top OPPs
  run at 1100–1200 mV signoff without EEM).
- Trial note: one #119 trial armed and rebooted from the mainline root did not boot (no kernel log, fell back to
  V1); the same image booted when armed from V1 (cause unknown; arm trials from V1).

## Per-chip CPU voltages from V1's EEM (2026-12-12, kernel #122)

- Decision (the owner 2026-12-12): option 2, a static per-chip table from V1's EEM results; the full EEM port (stock
  `eem_v2/mt6765`, ~5,400 lines, hardware state machine; or an adaptation of upstream `mtk-svs`) is in the backlog.
  Done 2026-12-20 ("Live voltage tracking" below); the static table is the fallback since then.
- Stock application (certain: V1 CSRAM dump vs `/proc/eem/*/eem_status`): EEM replaces the VPROC step of each L/LL
  OPP in the CSRAM table (L word 4 = 0x49 = 975 mV = `EEM_DET_L` OPP 0); the CCI keeps signoff. Stock caps each
  value at signoff + 10 steps (`MARGIN_ADD_OFF`, 62.5 mV) and VMAX, so at the lowest OPPs V1 runs *above* signoff
  (L OPP 15 612.5 mV vs 600 mV; i.e. the signoff table is slightly low there for this chip).
- Temperature: monitor-mode values vary by about one step between boots/captures; at or below 25 °C (until above
  27 °C) stock switches to the INIT02 table plus a low-temperature offset (0 on MT6765) (certain: `mtk_eem.c`
  `eem_set_eem_volt`). V1 does not expose the INIT02 table (print compiled out). The static table therefore uses
  the per-OPP maximum over 8 captures (28–31 °C) plus a margin of 4 steps (25 mV); whether 25 mV covers cold
  operation (temperature inversion) is a guess.
- Implementation: `tools/b6_eem_table.py` (V1 `eem_status` captures → `/etc/b6-cpufreq-volt`, per-chip, not in
  git), `b6-pm` loads it with `CPUFREQ_VOLT_MARGIN` (default 4) into debugfs `b6cpufreq/volt` before `start`; the
  kernel refuses values above signoff + 10 steps or 1200 mV, below 600 mV, or increasing with the OPP index (the
  cluster then keeps signoff).
- #122: tables loaded at boot (L OPP 0–15 1000–637.5 mV, LL 968.75–643.75 mV incl. margin); full load at top
  OPP 8: VPROC 800 mV (signoff 850 mV), 3 min 8 CPUs hashing 64 MiB: 381/381 correct, 42.9 °C; 2 min bursty load
  (~700 OPP transitions): 911/911 correct; no kernel errors (certain; `work/device/eem-ml122-*.txt`). Idle VPROC
  is higher than with signoff (675 mV seen vs 643.75 mV): the low OPPs run above signoff, as on V1.

## Live voltage tracking (2026-12-20, kernels #184–#186)

Stock's EEM ("PTP-OD", upstream name SVS) ported: `mainline/drivers/b6-eem.c`. It replaces the static per-chip
table of the section above as the normal source of the CPU voltages; that table stays as the fallback.

- Hardware (certain: stock `eem_v2/mt6765`, and it runs): a state machine in the thermal controller's register
  page (0x1100b000 + 0xc00, bank select at 0xf00, interrupt SPI 125). Four banks in stock's two-line layout:
  L and LL low half (OPP 8–15) and L_HI, LL_HI (OPP 0–7); the CCI bank has no features. Phases: INIT01 (at a fixed
  VPROC of 800 mV without DVFS: DC and aging offsets of the chip), INIT02 (from eFuse words 50–63 and those
  offsets: one voltage per OPP, valid at any temperature), MON (INIT02 values corrected for the temperature of
  the thermal controller; an interrupt when they change). The thermal constants MTS/BTS per bank come from eFuse
  words 100–102 (stock `get_thermal_slope_intercept`).
- Sequence on mainline: `b6-pm` starts it after the static table and before `b6cpufreq/start`, because INIT01
  needs the state LK leaves (VPROC code 45 = 800 mV, no DVFS; the driver checks both and refuses otherwise).
  During INIT01: CPU latency QoS 0 and forced PWM on the VPROC buck (MT6357 0x170e bit 2, set for the
  measurement and cleared again, as stock; the only PMIC write). INIT02 on the four banks, then MON from the
  interrupt. A table reaches `b6-cpufreq` only when both halves of a cluster have a result
  (`b6cf_update_volt`: stock `cpuhvfs_update_volt`, VPROC step in bits 27:16 of each CSRAM table word, then
  flag `0x300 + 4 * cluster`); `b6-cpufreq` checks every table again (signoff + 10 steps at most, 600 mV at
  least, falling with the OPP index).
- Fallbacks as stock: at or below 25 °C (until above 27 °C), with an unreadable temperature and after any error
  the INIT02 table; before a system sleep the INIT02 table, after it INIT02 again (the offsets are kept). A
  failed start leaves the static table.
- Settings: `/etc/b6-pm.conf` `EEM=on|dry|off` (default on; dry = measured, shown in debugfs `b6eem/status`, not
  applied), `EEM_MARGIN` = steps added to every value (default 2 = 12.5 mV; 0 = stock). Debugfs `b6eem/ctl`:
  `start`, `stop`, `apply 0|1`, `margin N`.

Results (logs in `work/device/2026-12-20_eem/`; per-chip values stay there):

- #184, dry run: the three phases finished at the first try on all four banks, no error interrupt (certain).
- Against V1 (7 `eem_status` captures at 29.8–31.5 °C, all equal): at 30–31 °C every OPP of both clusters is
  within one step (6.25 mV) of V1's value; over two boots and the re-runs after sleeps the difference was −1, 0
  or +1 step (certain). Cause (strong evidence for the first, guess for the second): the INIT01 offsets differ
  by a few counts from boot to boot (two boots: both clusters' values differed), and MON reports a change only
  beyond the block's thresholds (DTHI/DTLO), so a table depends a little on its history. V1's own offsets were
  never captured, so a constant bias of our INIT01 (CPU frequency and load at that moment are LK's and the
  boot's, stock pins an OPP) cannot be excluded: this is the reason for the default margin of 2 steps, which
  keeps every value at or above V1's.
- Temperature (certain, #184 load test): the tracked voltages rise with the temperature, L OPP 0 by 3 steps
  between 30 °C and 56 °C (975 → 993.75 mV); the INIT02 table used when cold is 7 steps above the 30 °C value at
  L OPP 0 (1018.75 mV) and 4 steps at OPP 15. Consequence for the static table (30 °C maximum + 4 steps): below
  25 °C it was 3–4 steps under stock's voltage at the upper L OPPs, at 56 °C one step was left, and by
  extrapolation it falls under stock's value above about 65 °C (guess). Tracking closes both ends.
- Load (certain): #184, tracked values without margin, 2 min, 8 workers hashing 64 MiB, full range: 1099 rounds,
  0 wrong, 56 °C. #185, without margin, both clusters capped to each of the 16 OPPs for 8 s under the same load:
  3118 rounds, 0 wrong; VPROC equals the L table's step at every OPP (987.5 mV at OPP 0 … 618.75 mV at OPP 15).
- Sleep (certain, #185/#186, 2 × 20 s SPM sleeps each): INIT02 table before the sleep, INIT02 after the wake on
  all banks, tracked values again within 3 s.
- Cold fallback (certain, #186, `emul_temp`): 20 °C → INIT02 table; 26 °C → still the INIT02 table; real
  temperature (31 °C) → cold state cleared. The tracked values return with the next MON interrupt, as stock (not
  watched: the sleep test that followed brought them back through its INIT02).
- #186 as it boots: `voltage tracking started (applied, + 2 steps)`; L 993.75–631.25 mV, LL 962.5–631.25 mV at
  37 °C. Against the static table this is 1–2 steps lower at 30 °C; the saving in mA is not measured (estimate
  from V²: about 2–3 % of the CPU's dynamic power, a guess).

### Thermal sensor after a system sleep (found with the tracking, fixed in #185)

- Finding (certain: register dump on #184): the SPM sleep clears the thermal controller's registers (and the
  AUXADC's), and mainline's `auxadc_thermal` has no sleep handling. From the first sleep on every CPU sensor read
  raw 0 = 0 °C: no throttling at 85 °C and no critical trip at 117 °C for the rest of the boot. The driver never
  had sleep handling, so this held for every kernel since the SPM sleep exists (2026-12-12; strong evidence,
  not re-tested on an old kernel).
- Fix (patch 0024): the stock sequence (`tscpu_thermal_suspend` / `_resume`): before the sleep measurements
  paused and off, sensor buffer off (TS_CON0 bits 29:28); after it buffer on and the controller setup of probe.
  #185/#186: 28.7–31.3 °C right after the wake, registers set (certain). Effect of the buffer on the sleep
  current: not measured.

Open: saving in mA; long-term stability at `EEM_MARGIN=0`; stock's "picachu" eFuse overrides (in the source, no
node in the stock DT; whether LK applies them is unknown, the match with V1 says they do not matter here).

## Speed modes (2026-12-12, kernel #123)

- Decision (the owner 2026-12-12): default cap 1750/1050 MHz (OPP 8), optional "performance" mode with the full range.
- b6-cpufreq is started with the full table (`CPUFREQ_TOP=0`); `b6-pm` sets `scaling_max_freq` per policy:
  `CPUFREQ_MODE=normal` at boot (OPP `CPUFREQ_NORMAL_OPP`, default 8), runtime switch `b6-pm cpufreq mode
  normal|performance` (not stored; the settings app can call it later). Thermal limits (85 °C) apply in both modes.
- #123: boot cap 1750/1050 MHz; performance under 8-CPU load: 2200/1600 MHz, VPROC 1000 mV (per-chip table),
  53.7 °C after 4 s; back to normal on request (certain; `work/device/cpufreq-mode-ml123.txt`).

## DVFSRC screen-state command (stock, not ported)

- Stock 4.19 `dvfsrc_fb_notifier_call` (Image disassembly, certain): on `FB_EVENT_BLANK` it calls SiP
  0xC2000506 (VCOREFS_CONTROL) sub-command 8 with 1 for `FB_BLANK_POWERDOWN` and 0 for `FB_BLANK_UNBLANK`: it
  tells the ATF/SPM firmware that the display is off, so the DVFSRC need not keep the display's Vcore/DRAM level.
- On the B6 the stock e-ink stack probably never blanks the framebuffer (the panel keeps its image; guess). On
  mainline it could be sent while the e-ink scanout is paused or during suspend; expected gain unknown (small at
  idle, the DVFSRC already runs at the lowest level then: guess). Candidate together with the display-path gating.

## Sources

Motorola `kernel-mtk`, branch `android-12-release-s2rk32.92-11-21` (kernel 4.14.186, MT6765 power code; no 4.19
branch has it), sparse checkout in `work/src/moto/kernel-mtk-mt6765` (gitignored):
`drivers/misc/mediatek/base/power/{spm,mcdi,cpufreq_v1,eem_v2,cm_mgr_v1,dcm_v1,clkbuf_v1}/mt6765`,
`drivers/misc/mediatek/sspm/mt6765`.
- SPM firmware: loaded by preloader/ATF; the kernel passes the variant (`spm_get_spmfw_idx`, DRAM type/rate) by
  SMC (`SPM_ARGS_SPMFW_IDX`, `spm/mt6765/mtk_spm.c`) and initialises the SPM by SMC.
- MCDI (`mcdi/mt6765`): only a SYSRAM area for statistics, no firmware of its own.
- cpufreq: `cpufreq_v1/src/mach/mt6765` (OPP tables per bin, `mtk_cpufreq_opp_pv_table.h`), voltage binning
  `eem_v2/mt6765`.

## Next

1. Scanout pause: depth 1 done (~6 mA); the remaining ~17 mA of the display path: DCM ruled out (LK sets it for
   both kernels); left: gating the mm path (DSI, RDMA, mutex clocks, DIS power domain) during the pause, the
   in-kernel stand-in for SODI (decision the owner).
2. cpufreq: Vcore done (700 mV = V1); CPU DVFS works through the SSPM (#117, top OPP 8); thermal limits work
   (#121: stock trips 85/117 °C, calibrated sensors); per-chip voltages from V1's EEM + 25 mV (#122, 800 vs 850 mV
   at the top OPP); open: measurement, the top OPP decision; backlog: full EEM port (temperature/aging tracking).
3. Hotplug fixed (P5), SPM firmware runs (P4), core-off and cluster-off idle work (#109, #112), enabled at boot by the b6-pm
   service: mainline base 62 mA = V1 (WiFi off); SODI measured on V1 without gain (not ported); the dvfsrc
   screen-state sub-command 8 (stock `dvfsrc_fb_notifier_call`) is unexplored.
4. Suspend works as s2idle with the power key (#115), ~33 mA asleep. **Backlog (the owner 2026-12-10, later):** SPM
   suspend (SPM_SUSPEND_ARGS, SSPM IPI SPM_SUSPEND/RESUME, CIRQ, PSCI 0x1010005; opt-in, s2idle default; verify
   the PMIC long-press reset first) — without UART (the owner 2026-12-12: device stays closed); debug through
   ramoops, the ATF log buffer (0xbff30000), SPM/SSPM registers read after resume or after the watchdog reset, expected < ~6.5 mA asleep as V1. Power-key menu.
