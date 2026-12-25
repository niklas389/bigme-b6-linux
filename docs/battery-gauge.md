# Battery gauge on mainline (MT6357 coulomb counter)

Decision (owner, 2026-12-09): coulomb counter, no Android components; study how MediaTek applies its tuning,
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
events after 0.5 s. Since #194: the charger's full point and the state across boots, see "Full point and state
across boots" below (the RTC spare bytes stay unwritten: shared with LK and the stock gauge, their use by LK is
not known). Not yet: temperature-dependent Qmax (design 2162 mAh at all temperatures), aging, a rest-time OCV
re-anchor, kernel low-battery power off.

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

Capacity (owner, 2026-12-09): the battery is 2100 mAh. Fits the profile's Qmax 2162 mAh at 25 C (rated
capacity is usually a little below Qmax); the stock `charge_full` 2946 mAh is therefore not the real capacity.
The driver keeps 2162 mAh (MediaTek's Qmax, the value its OCV tables are built on); the discharge run checks it.
Status bar showed 100 % on mainline (owner, 2026-12-09).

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

## Full point and state across boots (2026-12-21, kernel #194, `work/device/2026-12-21_gauge/`)

Symptom (owner, night 2026-12-21): 100 % before a reboot, 87–88 % after it.

Two causes (certain, driver source + logs):

1. **"Full" was not 100 % of the profile.** The driver set the SOC to 100 % of the battery profile when the
   charger reported full. The profile's 100 % is a rested 4.3928 V (25 °C table). The MT6371 as mainline runs it
   stops at CV 4.35 V and 250 mA (`constant_charge_voltage` 4350000, `charge_term_current` 250000 read on the
   reader; stock ran 4.40 V and 150 mA: `docs/mainline.md` "Charger plan", stock DT `battery_cv` 4.40 V). Where
   that is on the profile's scale, measured twice:
   - boot voltage: charger full until about 02:40, unplugged, reboot 02:48: start 88.00 % (4.231 V at −157 mA,
     IR-compensated), after at most 9 minutes on battery (≤ 1 %);
   - rested voltage: 4.236 V at 10:16 after 7.4 h of sleep at 5.7 mA = 86.5 % of the table, 54.9 mAh (2.5 %)
     after that boot → 89.0 % at the boot; the charger was full again at +6.4 mAh → 89.3 %.

   Full point = **89 %** of the profile (strong evidence, ± 1.5 %: two methods, one battery temperature range,
   the profile's Qmax taken as true). A charge therefore holds about 1924 mAh of the profile's 2162 mAh.
2. **Every boot started from the voltage.** The coulomb counter restarts near 0 at each boot (readings: +435 µAh
   and −12.7 mAh minutes after two boots; who clears it, preloader or LK, is not checked), so nothing carried
   the SOC over. The boot voltage is read under load (IR-compensated with the profile's resistance) or under
   charge: 92–93 % read at two boots on the charger just before it reported full.

Fix:

- Driver: `soc` keeps the profile's scale; the displayed `capacity` is `soc / full_soc` (100 % = what a charge
  reaches, 0 % = the profile's 0 %); charger full → `soc = full_soc`. `full_soc` from the DT
  (`bigme,charge-full-percent = <89>` in the `fuel-gauge` node; attribute `full_soc`, 0.01 %, for tuning).
  New property `charge_full` (= full point × design capacity). `charge_now` stays on the profile's scale.
- State across boots: attribute `soc` (0.01 %, root) in `/sys/bus/platform/drivers/mt6357-fg/*/`. A write is
  taken only when it is within 15 % of the driver's own SOC at that moment (charged or discharged while off: the
  voltage wins; kernel log "restored …" / "stored … not used"). It writes no PMIC register.
- `b6-gauge save|restore|status` (`rootfs/overlay/usr/local/sbin/b6-gauge`, state file `/var/lib/b6/gauge`:
  `SOC TIME`): `b6-gauge.service` restores at boot and saves at shutdown, `b6-gauge.timer` saves every
  10 minutes (a hard power-off loses at most that), `b6-suspend` saves before a sleep. Test
  `tools/tests/test_b6_gauge.py`; driver side in `tools/tests/test_mt6357_fg.py`.

Checked on the reader (#194, on USB): boot → start 92.00 % from the voltage (displayed 100) → charger full →
`soc` 8900, capacity 100; reboot: state saved at shutdown, "restored 89.00 %" 4.7 s after the kernel start; a
state file of 50 % → "stored 50.00 % not used: the gauge is at 89.00 %"; writes of 10001, text and a `full_soc`
of 4000 refused; a write of −2.5 % taken and written back. Not checked: a reboot on battery at a middle charge
(the case the stored state is for; needs the reader off USB), the timer's save across a hard power-off, the
empty end (does the voltage floor arrive near displayed 0 %: the full discharge run shows it).

Observations: with the charger full on USB the battery current reads −22…−33 mA (as in trial FG1) and the
charger restarts every 15–25 minutes; the capacity stays 100 % while the status is "Full" and shows the counted
value after unplugging.

## Stock charging profile (2026-12-21, kernel #198, `work/device/2026-12-21_gauge/`)

The owner 2026-12-21: change to the stock charging profile. Is the battery smaller than advertised? No sign of
that: the cell is rated 2100 mAh, the profile's Qmax is 2162 mAh, and the 1924 mAh above was the charger stopping
early, not the cell. The real capacity is still unmeasured: the full discharge run gives it.

What stock does (certain: stock DT, registers read on V1 in `docs/mainline.md` "Charger plan") against mainline:

| | Stock | Mainline before #195 | Since #195 |
|---|---|---|---|
| Charge voltage | 4.40 V (`battery_cv`, register read 4.40 V; the MT6370 node's `cv` 4.35 V is only the start value) | 4.35 V (left by the boot loader) | 4.40 V |
| Termination current | 150 mA (`ieoc`) | 250 mA (chip default) | 150 mA |
| Charging temperature | stops below 0 °C and from 50 °C, resumes at 6 °C / 47 °C (`min_charge_temp`, `max_charge_temp` and their `_x_degree` values; no `enable_sw_jeita`) | none: charged at any temperature | as stock |
| Charge current | 500 mA USB, 1.5 A wall charger | 900 mA (driver minimum), input limit 500 mA | unchanged |

- The battery node carries the profile: `constant-charge-voltage-max-microvolt = <4400000>`,
  `charge-term-current-microamp = <150000>`, taken by `tools/b6_battery_dt.py` from the stock DT (refused when
  the voltage is above the profile's 100 % voltage + 20 mV or the current is outside 100–500 mA).
- `mt6357-fg` programs the charger (its supplier) through the charger's power-supply properties, clamped to
  4.00–4.40 V and 100–500 mA, whenever the read-back differs (every poll: the boot loader brings 4.35 V / 250 mA
  back at each boot). Kernel log "charger voltage (uV) 4350000 -> 4400000".
- Temperature window in `mt6357-fg`: battery NTC below 0 °C or ≥ 50 °C → the charger's `charge_behaviour` =
  `inhibit-charge`, back to `auto` at ≥ 6 °C / ≤ 47 °C; battery property `health` = Cold / Overheat / Good.
  Kernel patch 0033 adds `charge_behaviour` to `mt6370-charger`: the CHG_EN bit (CHG_CTRL2 bit 0), the bit vendor
  kernels use for this. The comparison operators (`<` min, `≥` max) follow MediaTek's `mtk_charger.c` from
  memory, not re-read (strong evidence); the numbers are the stock DT's (certain, checked by the self-test).
- Test attribute `chg_temp_test` (0.1 °C or `off`, root): a temperature for the window rule only. The reported
  battery temperature, which the e-ink driver uses for the waveform range, stays the measured one.
- A "full" from the charger within 30 s of a settings change does not move the full point unless the charger
  has left "full" in between: at boot the charger is still "done" by the boot loader's 4.35 V for a few seconds
  (#196/#197 anchored on it; fixed in #198).

Checked on the reader (#195–#198, on USB, 22–24 °C): charger reads 4400000 / 150000 after boot and charges on
from the old full state (4.397 V at 273 mA); test temperatures 50.0 → stopped ("Not charging", −25 mA, health
Overheat), 48.0 → still stopped, 47.0 → charging; −0.1 → stopped (Cold), 3.0 → still stopped, 6.0 → charging;
USB gadget stays configured throughout; 95.0 refused. State restore with a real difference: "restored 91.75 %
(the voltage said 95.00 %)".

### Awake while charging, charge currents (2026-12-21, kernel #201)

The owner 2026-12-21: keep the reader awake while charging so that the temperature protection keeps working; charge
at stock speed.

The temperature window above is checked at the 30 s poll, which is frozen while the system sleeps. (Stock, certain,
read in Motorola's MT6765 4.19 tree `work/src/moto/kernel-mtk-mt6765`, `drivers/power/supply/mediatek/charger/
mtk_charger.c`: the charger thread is run every `CHARGING_INTERVAL` 10 s by a boot-time alarm that wakes the
system and holds a wakelock only for the run. The earlier note "stock keeps the system awake" was imprecise.) Three rules now:

1. **No charging during a system sleep** (kernel, certain by construction): `mt6357-fg`'s suspend callback sets
   the charger to `inhibit-charge`, the resume allows it again (unless the temperature rule or rule 3 says no)
   and runs the poll at once. Whatever user space does, the battery is never charged unwatched.
2. **No sleep while the charger charges** (`b6-suspend now`, any charger, not a setting): with battery status
   "Charging" and USB power the loop waits with the screen off (sleep screen shown, light off, WiFi off as for a
   sleep) until the battery is full, USB power is gone or the power key cancels (seen within 0.2 s), then
   sleeps. After every wake with USB power it gives the charger `CHARGE_SETTLE` (3 s) to start. A computer with
   `USB_STAY_AWAKE=yes` keeps the reader awake anyway.
3. **A full battery rests** (#204; #201 only after a sleep): allowing charging again makes the MT6371 start a
   new charge even on a full battery (seen: 190–230 mA at 4.396 V for more than 40 s after a 20 s sleep; its
   own recharge threshold only works while it stays in its "done" state). So from the poll that sees the
   charger's "full", the charger stays at `inhibit-charge` until the SOC is 2 % below the full point
   (`CHG_RECHARGE`) or the charger is unplugged; the battery status reads "Full" meanwhile (capacity 100).
   The charger keeps supplying the system (see "Living off the charger"). After the rest a charge runs with
   the reader awake.

Charge currents by charger type (stock DT node "mediatek,charger", the kernel's; LK's node has other numbers;
table as MediaTek's switch-charging algorithm, from memory):

| Charger (BC1.2) | Stock input / charge | Now |
|---|---|---|
| Wall charger (DCP) | 1.8 A / 1.5 A | 1.8 A / 1.5 A (`constant-charge-current-max-microamp` in the battery node, capped at 0.75 C by the generator) |
| Charging port (CDP) | 1.5 A / 1.5 A | 1.5 A / 1.5 A |
| Computer (SDP), unknown, none | 0.5 A / 0.5 A | 0.5 A / 0.9 A (the charger driver's minimum; the input limit rules: about 0.36 A into the battery seen) |

Set at every poll and 0.5 s after a charger event; back to the USB values on unplug, so the next plug starts at
0.5 A. The input-voltage regulation (MIVR 4.4 V, left by the boot loader) holds a weak adapter's voltage.

Checked on the reader (#200/#201, computer port, `work/device/2026-12-21_gauge/chgsleep*.log`, `201-rest.log`):
- #200, real sleeps through `b6-suspend now` with a 20 s timer: `charge_behaviour` inhibit during the sleep, auto
  after it, "charging: staying awake with the screen off until the battery is full" 3 s after the timed wake,
  ended by the cancel file; no I2C or driver errors.
- #201: battery full before the sleep: three sleeps in a row, "Not charging" after each wake, no waiting;
  SOC set 2.5 % below full: still resting; 3.5 % below: "charging allowed at 25.7 C, 91.45 %", 181 mA.
- Input limit 500000 / charge current 900000 on the computer port.

#202–#204 (the rest at "full"): #202 took the boot loader's stale "done" for the full point 30 s after the boot
(the battery was above the charger's recharge threshold, so it never left "done"; `202-boot.log`). Since #203
a new CV / termination current switches the charger off and on once (2 s apart since #204), which starts a
charge by the new settings: "charging allowed" 3 s after the kernel start, full at 558 s, "charging stopped at
27.3 C, 95.00 %: full, resting" (`204-boot.log`, `204-restmeas.log`). Temperature rule: back below 47 C as
stock (`temperature < max_charge_temp_minus_x_degree`; #201 had ≤ 47 C).

### Living off the charger (2026-12-21, #204, computer port, `204-restmeas.log`, `204-loadtest.log`)

Question (owner): does a full, resting reader on a charger lose charge, and can it live off the charger?

| State (full, charging stopped, USB power) | Battery current (gauge) |
|---|---|
| asleep, 303 s through `b6-suspend now` | −89 µAh = about 1 mA (upper bound: includes 2–3 s awake at each end); on battery: 5.7 mA |
| awake, light on (128/102), 60 s windows | −27 mA, −27 mA |
| awake, light off | −20 mA |
| awake, 4 cores busy 40 s | −31 mA (idle before/after −28 / −27); charger input 0 → 150 mA |

- The charger does supply the system while charging is stopped (certain: the load of four busy cores went to
  the charger input, not to the battery).
- A fixed load of about 20 mA plus the frontlight (7–8 mA at this level) is fed by the battery whatever the
  charger does, only while the system is awake (certain as a measurement; which consumers: not known. Guess:
  parts wired to the battery node, for example the frontlight boost and the WiFi front end).
- So: asleep on a charger the battery is close to idle: 2 % takes about 40 h or more, then one short charge.
  Awake on a charger (computer with `USB_STAY_AWAKE`, or screen on) 2 % takes about 1.5–2 h.
- Zero battery current is not reachable in software: the only way to cover a battery-side load from the charger
  is to keep charging enabled without termination (float at 4.40 V), which ages the cell more than these
  2 % cycles. Not done.

**Awake while charging or a wake every 10 s** (the owner's second question): kept awake. The stock way (alarm
every 10 s, above) would mean about 8600 suspend/resume cycles per day on a charger, each about 1 s awake, each
through the SPM sleep entry; the energy saved comes from the charger, not the battery; charging itself would
have to continue during the sleep, unwatched between the wakes. The cost of staying awake: on a 0.5 A computer
port the system's share (30–50 mA with the screen off) slows the charge slightly. Once full, the reader sleeps.

Gaps:

- **Full point with the stock profile: 95 %** (`bigme,charge-full-percent`, #199): the first complete charge
  (`198-charge-to-full.log`) ended at 94.94 %, counted from the 89 % anchor (charger "full" at 4.395 V with the
  gauge reading 132–139 mA). Strong evidence, ± 2 %: it inherits the anchor's error. A charge then holds about
  2054 mAh of the profile's 2162 mAh (1924 mAh before). Still to do: the check against a rested voltage after a
  night on battery.
- Stock's IR compensation (`ircmp_resistor` 25 mΩ, `ircmp_vclamp` 32 mV), safety timer (12 h) and charger
  watchdog are not set; what the chip runs with for those was not read.
- Stock's non-standard adapters (1.5 A) are an SDP for the mainline charger driver: 0.5 A input.
- The wall-charger currents and the awake-while-charging rule on a wall charger are not yet run on the reader
  (only a computer port was at hand): to do with the owner.
- Someone writing `charge_behaviour` by hand is overruled at the next poll.

## 100 % held after "Full" (2026-12-22, #219)

A battery that rests full on the charger (charging stopped until 2 % below the full point) is shown as 100 %
whatever the counter says; unplugged, the display fell to the counter's value at once (99 %, the owner: "feels
like something is wrong"). Now 100 % stays shown until the SOC is 1 % of the full point below it
(`FULL_HOLD`, `fg_full_holds`), then the display continues at 99 %. Not kept across a reboot. Static test in
`tools/tests/test_mt6357_fg.py`; not yet seen on the reader (needs an unplug after a rest). Open: whether the
system runs from the battery while it rests on the charger (then a long stay cycles it between 98 and 100 %).
