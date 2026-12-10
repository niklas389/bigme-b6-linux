# Mainline power: base consumption, idle, cpufreq, suspend

Plan (Niklas 2026-12-10): 1. base consumption (mainline ~43 mA above V1 with WiFi off: 105 vs 62 mA),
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

1. Study the stock SPM/MCDI init SMCs (`mtk_spm.c`, `mtk_mcdi_plat.c`) and what V1 sends; test CPU_ON after
   CPU_OFF again with that init.
2. Then idle states (core/cluster off), SODI, cpufreq (tables from the sources, voltages via MT6357 VPROC).
3. Suspend (needs the same SPM path), power-key menu (b6keys on mainline).
