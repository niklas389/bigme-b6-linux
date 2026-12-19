# Battery gauge on mainline (MT6357 coulomb counter)

Decision (Niklas, 2026-12-09): coulomb counter, no Android components; study how MediaTek applies its tuning,
then build a compact driver in upstream style. Sources: MediaTek GPL stack from the Volla MT6789 5.10 tree
(`drivers/power/supply/mt6357-gauge.c`, `mtk_battery.c`, `mtk_battery_algo.c`, `include/linux/mfd/mt6357/registers.h`;
copies in `work/src/mtk-gpl/`, not committed), stock B6 DT node `mtk_gauge` (`analysis/boot_a-dtb.dts`), stock
config `CONFIG_BATTERY_MT6357=y` (same stack on the B6, certain).

## Hardware (MT6357 FGADC, certain from the GPL source)

| Item | Value |
|---|---|
| Access | PMIC registers through pwrap (mainline: the mt6397 MFD regmap) |
| Latch | set `FG_SW_READ_PRE`, poll `FG_LATCHDATA_ST` = 1; read; set `FG_SW_CLEAR`, clear `READ_PRE`, poll `LATCHDATA_ST` = 0, clear `SW_CLEAR` |
| Current | `FG_CURRENT_OUT`, 16 bit two's complement (positive = charging); x 314.331 uA / 100 -> 0.1 mA units; LSB 0.314 mA |
| Coulomb counter | `FG_CAR_15_00` bits 15..11 + `FG_CAR_31_16` bits 14..0 = 20-bit magnitude, bit 15 of the high word = sign (discharging); x 11176 / 1000, /10, round, /10 -> 0.1 mAh; LSB 11.176 uAh per step of the 21-bit value (bits 31..11 of the counter) |
| Tuning applied to both | x `DEFAULT_R_FG / r_fg` (100 / R_FG_VALUE x 10), x `car_tune / 1000` (CAR_TUNE_VALUE x 10) |
| B6 values | R_FG_VALUE 10 mOhm (= default 100 after x10), CAR_TUNE_VALUE 100 (= 1.000): **no correction** unless calibrated at runtime (`calculate_car_tune`, ioctl `Set_CARTUNE_TO_KERNEL` from Android's `fuelgauged_nvram`: unknown whether the B6 stored a calibrated value; guess: not) |
| Boot OCV | the PMIC measures the battery voltage at power on (HW OCV, `read_hw_ocv_6357_power_on`); MTK also uses a PTIM (impedance measurement) voltage |
| SOC across boots | 2 RTC spare bytes as nvmem cells "initialization", "state-of-charge" (UI SOC %, and a flag) |

## B6 parameters (stock DT, certain)

Profile `battery0_profile_t0..t5` at 50 / 25 / 10 / 0 / -6 / -10 C (t1 = t2, t3 = t4: four distinct curves),
100 rows each: depth of discharge (0.1 mAh), OCV (0.1 mV), battery resistance (0.1 mOhm). Qmax at the table end
(~3.49-3.55 V): 2142 / 2162 / 2163 / 1937 mAh. Other values: SHUTDOWN_GAUGE0_VOLTAGE 3.40 V, PMIC_MIN_VOL 3.35 V,
POWERON_SYSTEM_IBOOT 50 mA, Q_MAX_SYS_VOLTAGE 3.35 V, FG_METER_RESISTANCE 75 mOhm, KEEP_100_PERCENT 1,
DIFFERENCE_FULLOCV_ITH 200 (20 mA), SHUTDOWN_1_TIME 30, pseudo-100 = 100 (none), RBAT_PULL_UP_R 16.9 kOhm /
1.8 V (NTC). Open: stock `charge_full` read 2946 mAh, the profile says ~2160 mAh (to check with a measured full
discharge).

## MediaTek's kernel algorithm (in-kernel GM; used when no daemon registers)

1. **Init**: if the RTC holds a UI SOC and a coulomb SOC: start from those; else SOC from the boot voltage via the
   OCV table (`OCV_to_SOC_c`). The start point is stored as an OCV `fg_c_d0_ocv` (-> depth `d0`).
2. **Coulomb SOC**: `dod = d0 - CAR x 10000 / quse`, `quse` = Qmax of the table for the current temperature
   (interpolated between tables) x aging factor; `soc = c_soc` (the kernel algo has no voltage SOC: "vc mode"
   is c only).
3. **Qmax by temperature**: the table at temperature T is interpolated from the two neighbouring tables; usable
   capacity is cut where OCV - I_boot x R would reach PMIC_MIN_VOL (`fg_construct_battery_profile_by_qmax/vboot`).
4. **UI SOC** (what the user sees) follows `soc` in steps triggered by coulomb-counter thresholds: down by
   `delta_car / lt_gap` (faster when ui > soc, x ui/soc), up by `delta_car / ht_gap`; gap ~1 % of quse; ui stays
   >= 1 % while discharging, reaches 0 only by low-voltage tracking (`low_tracking_enable`: -1 % per tracking
   interval after a low-battery event); 100 % kept after charge full (KEEP_100_PERCENT).
5. **Shutdown** (mtk_battery / power_misc, defaults, not verified on the B6): battery voltage < 3.4 V (3.35 V cold)
   for a while, or UI SOC 0 -> power off; 30 s grace (SHUTDOWN_1_TIME).
6. **Persistence**: UI SOC and coulomb SOC written to the RTC spare bytes at every update.

## Compact driver: design (upstream style)

`mainline/drivers/mt6357-fg.c` (power_supply "battery"), child of the MT6357 MFD:
- Hardware: latch, current, coulomb counter as above (registers in a small local header taken from MediaTek's
  `registers.h`: only the FG fields).
- Battery data: DT `simple-battery` node (`monitored-battery`), `charge-full-design-microamp-hours`,
  `ocv-capacity-celsius` + `ocv-capacity-table-N` (from the stock profile), `resistance-temp-table` and
  `factory-internal-resistance-micro-ohms`; `power_supply_get_battery_info` / `power_supply_batinfo_ocv2cap`.
- Algorithm (MediaTek's c-only path, simplified): start SOC from the stored SOC (RTC nvmem, if present and the
  rested voltage agrees) or from the boot OCV; `soc = start - CAR / Qmax(T)`; displayed capacity follows with
  1 % steps, never 0 before the voltage says so, 100 % at charge full; temperature from the MT6357 AUXADC NTC
  channel; low-voltage floor (3.4 V) drives the last percent.
- Properties: status (from the MT6370 charger), capacity, charge_now, charge_full, current_now, voltage_now, temp.
- Writes only FG latch/clear bits (no FG configuration change in the first step: read-only bring-up).
  Since #172 (2026-12-19) one configuration write: `FG_SON_SLP_EN` (FGADC_CON0 bit 8) is cleared at probe, see
  "Gauge sleep mode" below.
- Shutdown at empty stays with user space at first (b6-power), kernel low-voltage power off later.

Bring-up: (1) read-only: latch + read current, CAR, AUXADC VBAT/temp, compare with the MT6370 ADC; (2) SOC from
OCV at boot; (3) coulomb counting over a charge/discharge; (4) persistence and low-battery behaviour.

## Implementation (2026-12-09)

| Part | File |
|---|---|
| Driver | `mainline/drivers/mt6357-fg.c` (power_supply "battery", compatible `bigme,b6-mt6357-fuel-gauge`; Kconfig `BATTERY_B6_MT6357_FG`, patch 0016) |
| Battery node | `mainline/dts/b6-battery.dtsi`, generated by `tools/b6_battery_dt.py analysis/boot_a-dtb.dts` |
| DT | `pmic_adc` (MT6357 AUXADC, mainline `mt6359-auxadc`), `fuel-gauge` node: PMIC phandle, battery, MT6370 charger as supplier, AUXADC BATADC + BAT_TEMP |
| Test | `tools/tests/test_mt6357_fg.py` |

Details: the AUXADC IIO scale of mainline omits the bit width, so the driver converts raw values itself as
MediaTek does (BATADC: raw x 3 x 1800 / 32768 mV; BAT_TEMP: raw x 1800 / 4096 mV). NTC temperature without
MediaTek's current compensation (~1 mV per 100 mA with the stock values: negligible). Poll 30 s, on charger
events after 0.5 s. Not yet: persistence across boots (RTC spare bytes are shared with LK and the stock gauge: not
written until their use by LK is known), temperature-dependent Qmax (design 2162 mAh at all temperatures),
aging, a rest-time OCV re-anchor, kernel low-battery power off.

Read-only check on mainline before the driver (2026-12-09, regmap debugfs, `work/device/e4/fg-regs.txt`):
FGADC_CON0 0x0129 (FG_ON), current -46 LSB (-14 mA, charger "full"), counter readable. Certain.

## Trial FG1 (2026-12-09, boot_a 08cdc661…, kernel #43, `work/device/fg1/`)

Probe: `start: 95.00 % from 4338000 uV at -11944 uA, 28.9 C; capacity 2162400 uAh`; `battery` power supply with
status from the MT6370 charger (Full -> capacity 100). Voltage 4.336 V vs MT6370 VBAT 4.290 V (46 mV apart,
different measurement points; to watch); temperature 28.9 C vs TPS65185 29 C. Unplug test (logger every 2 s):
plugged + Full: -45..-57 mA (charger terminated, system partly from the battery); unplugged: Discharging,
-167..-243 mA, 4.27-4.28 V; replugged: Charging +224 mA, Full after ~2 s. Current sign and status certain.
Observations: idle draw on battery ~175 mA on mainline (no idle/suspend work yet; guess: CPU idle states);
coulomb count not yet validated (needs a long discharge; capacity 2162 mAh vs stock `charge_full` 2946 mAh open).

Capacity (Niklas, 2026-12-09): the battery is 2100 mAh. Fits the profile's Qmax 2162 mAh at 25 C (rated
capacity is usually a little below Qmax); the stock `charge_full` 2946 mAh is therefore not the real capacity.
The driver keeps 2162 mAh (MediaTek's Qmax, the value its OCV tables are built on); the discharge run checks it.
Status bar showed 100 % on mainline (Niklas, 2026-12-09).

Discharge run tool: `tools/b6_drainlog.sh` (one synced line per minute to `/var/log/b6-drain.log`; below 3.40 V for
3 samples while discharging: stops einkd, powers off). Test `tools/tests/test_b6_drainlog.py`.

## Gauge sleep mode (`FG_SON_SLP_EN`, 2026-12-19, kernel #172)

- The MT6357 gauge has its own sleep mode: `FG_SON_SLP_EN` (FGADC_CON0 0xd08 bit 8), entered while the current is
  below `FG_SON_SLP_CUR_TH` (0xd26; on the B6 0x1f = 31 LSB = 9.7 mA) for `FG_SON_SLP_TIME` (0xd28, 0x14), with
  `FG_SON_DET_TIME` (0xd2a, 0xff) and `FG_FP_FTIME` (0xd2c, 3). Field definitions: MediaTek's
  `mach/upmu_hw.h` for MT6765 (certain). What the mode does inside the chip is not documented in the source.
- The bit is set after power-on (FGADC_CON0 read 0x0129 on mainline). MediaTek's 4.19 MT6765 driver clears it:
  `fgauge_initial` in `drivers/misc/mediatek/pmic/mt6357/v1/mt6357_gauge.c`,
  `pmic_set_register_value(PMIC_FG_SON_SLP_EN, 0)` (certain, source). The 5.10 copy for MT6789 does not touch it.
- Effect on the B6 (certain, A/B in `docs/power-mainline.md` "Night sleep 2026-12-19"): the sleep current is at
  the threshold, and with the mode on equal 5-minute sleeps read anything from 0.9 to 15.8 mA (mean 8.8–12.8 mA
  depending on the run, negative values with the charger idle); with the mode off 9.73 mA ± 0.29 mA.
- `mt6357-fg` clears the bit at probe (kernel log "gauge sleep mode off (FGADC_CON0 was 0x0129)"). Test switch:
  device attribute `son_slp` (0/1, root) in `/sys/bus/platform/drivers/mt6357-fg/*/`.
- Not checked: the counter's absolute accuracy at ~10 mA (offset register 0xd92 read −207…−220 LSB between
  snapshots; 1 LSB = 0.31 mA).

