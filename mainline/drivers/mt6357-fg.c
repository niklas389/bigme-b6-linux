// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6357 fuel gauge (coulomb counter) for the Bigme B6 (docs/battery-gauge.md).
 *
 * Hardware (MediaTek GPL mt6357-gauge.c): the FGADC block of the MT6357 PMIC, enabled by the preloader (FG_ON),
 * read through the PMIC's regmap. A read latches the counters: FG_SW_READ_PRE = 1, wait LATCHDATA_ST = 1, read,
 * FG_SW_CLEAR = 1 + READ_PRE = 0, wait LATCHDATA_ST = 0, SW_CLEAR = 0. The only other write: FG_SON_SLP_EN = 0 at
 * probe, as MediaTek's fgauge_initial (4.19 mt6357_gauge.c) does. The bit is set after power-on; with it the gauge
 * goes into its own sleep mode below FG_SON_SLP_CUR_TH (31 LSB = 9.7 mA): the B6's sleep current, where the
 * counter then scattered between 0 and 16 mA per 5 minutes (docs/power-mainline.md). Test switch: device attribute
 * son_slp (0/1). No other FG configuration, no counter reset.
 *   current: FG_CURRENT_OUT, s16, 314.331 uA per LSB (positive = charging)
 *   charge:  FG_CAR bits 31..11 as a signed 21-bit value, 11.176 uAh per LSB
 * B6 tuning: R_FG 10 mOhm (= the MT6357 default), CAR_TUNE 1.000: no correction.
 *
 * Battery data: the monitored-battery node (simple-battery, generated from the stock profile by
 * tools/b6_battery_dt.py): design capacity, OCV tables per temperature, internal resistance by temperature.
 *
 * Algorithm (MediaTek's in-kernel "c" path, simplified):
 *   start: SOC from the open-circuit voltage at probe (battery voltage minus I x R), counter value noted;
 *   then soc = start + (car - car_start) / capacity, clamped to 0..100 %: the SOC of the battery profile's
 *   tables, whose 100 % is a rested 4.39 V (the stock firmware charges to 4.40 V);
 *   the charger stops earlier (4.35 V, 250 mA: 89 % of the tables, measured, "bigme,charge-full-percent", attribute
 *   full_soc), so the displayed capacity is soc / full_soc: 100 % = what a charge reaches, 0 % = empty. When
 *   the charger reports full the counter start moves to full_soc. (Before 2026-12-21 that moment was 100 % of
 *   the tables: the percentage fell by 12 at the next boot, and the reader would have been empty at "10 %".)
 *   Displayed capacity moves in whole percent and only in the direction of the current (no rise while
 *   discharging, no fall while charging), 100 % while the charger reports full;
 *   below voltage-min-design for 3 polls in a row while discharging: capacity 0 (user space shuts down).
 * Across boots: the boot loader resets the counter, so the SOC would start from the voltage at every boot
 *   (under load, a few percent off, worse on the flat part of the curve). User space keeps it: attribute soc
 *   (0.01 %, table scale; b6-gauge saves it to a file and writes it back at boot). A written value is taken only
 *   when it is within RESTORE_TOL of the driver's own SOC: charged or discharged while off, the voltage wins.
 * Battery temperature: MT6357 AUXADC NTC channel, 10 kOhm NTC (MediaTek table) on a 16.9 kOhm pull-up to 1.8 V
 * (stock RBAT_PULL_UP_R / RBAT_PULL_UP_VOLT).
 * Status: from the supplier (MT6370 charger, DT power-supplies).
 */
#include <linux/delay.h>
#include <linux/devm-helpers.h>
#include <linux/iio/consumer.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* MT6357 FGADC registers (MediaTek include/linux/mfd/mt6357/registers.h) */
#define FGADC_CON0		0xd08
#define FG_ON			BIT(0)
#define FG_SON_SLP_EN		BIT(8)
#define FGADC_CON1		0xd0a
#define FG_SW_READ_PRE		BIT(0)
#define FG_SW_CLEAR		BIT(3)
#define FG_LATCHDATA_ST		BIT(15)
#define FGADC_CAR_CON0		0xd12
#define FGADC_CAR_CON1		0xd14
#define FGADC_CUR_CON0		0xd8a

#define UNIT_FGCURRENT_NUA	314331	/* nA per LSB */
#define UNIT_FGCAR_NUAH		11176	/* nAh per LSB of the 21-bit counter */
#define LATCH_POLLS		1000
#define POLL_MS			30000
#define LOW_POLLS		3
#define FULL_SOC_DEFAULT	8900	/* 0.01 %: table SOC where the charger terminates (CV 4.35 V, IEOC 250 mA) */
#define FULL_SOC_MIN		5000
#define RESTORE_TOL		1500	/* 0.01 %: a stored SOC further from the voltage's SOC than this is not used */
#define NTC_PULLUP_OHM		16900
#define NTC_PULLUP_MV		1800
/* AUXADC raw -> mV (MediaTek reg_to_mv: full range 1800 mV, BATADC divided by 3, 15 bit; BAT_TEMP 12 bit) */
#define VBAT_MV(raw)		((raw) * 3 * 1800 / 32768)
#define TEMP_MV(raw)		((raw) * 1800 / 4096)

struct mt6357_fg {
	struct device *dev;
	struct regmap *regmap;
	struct power_supply *psy;
	struct power_supply_battery_info *info;
	struct iio_channel *vbat, *temp;
	struct delayed_work work;
	struct mutex lock;
	int design_uah;
	s64 car_start_nuah;		/* counter at the start point */
	int soc_start;			/* 0.01 % */
	int soc;			/* computed, 0.01 % of the battery profile's capacity */
	int full_soc;			/* 0.01 %: soc when the charger reports full = 100 % displayed */
	int cap;			/* displayed, % */
	int low;
	int last_status;
	bool ready;			/* probe complete: battery data and start point set */
};

/* 10 kOhm NTC: MediaTek fg_temp_table (BAT_NTC_10) */
static const struct { int c; int ohm; } ntc[] = {
	{ -40, 195652 }, { -35, 148171 }, { -30, 113347 }, { -25, 87559 }, { -20, 68237 }, { -15, 53650 },
	{ -10, 42506 }, { -5, 33892 }, { 0, 27219 }, { 5, 22021 }, { 10, 17926 }, { 15, 14674 }, { 20, 12081 },
	{ 25, 10000 }, { 30, 8315 }, { 35, 6948 }, { 40, 5834 }, { 45, 4917 }, { 50, 4161 }, { 55, 3535 },
	{ 60, 3014 },
};

static int fg_latch(struct mt6357_fg *fg, bool on)
{
	unsigned int v = 0;
	int i, r;

	if (on)
		r = regmap_update_bits(fg->regmap, FGADC_CON1, FG_SW_READ_PRE, FG_SW_READ_PRE);
	else
		r = regmap_update_bits(fg->regmap, FGADC_CON1, FG_SW_CLEAR | FG_SW_READ_PRE, FG_SW_CLEAR);
	if (r)
		return r;
	for (i = 0; i < LATCH_POLLS; i++) {
		r = regmap_read(fg->regmap, FGADC_CON1, &v);
		if (r)
			return r;
		if (!!(v & FG_LATCHDATA_ST) == on)
			break;
		udelay(10);
	}
	if (!on)
		regmap_update_bits(fg->regmap, FGADC_CON1, FG_SW_CLEAR, 0);
	return i < LATCH_POLLS ? 0 : -ETIMEDOUT;
}

/* latched current (uA, + = charging) and charge counter (nAh) */
static int fg_read(struct mt6357_fg *fg, int *ua, s64 *car_nuah)
{
	unsigned int cur = 0, lo = 0, hi = 0;
	int r, r2;
	s32 car;

	r = fg_latch(fg, true);
	if (!r)
		r = regmap_read(fg->regmap, FGADC_CUR_CON0, &cur);
	if (!r)
		r = regmap_read(fg->regmap, FGADC_CAR_CON0, &lo);
	if (!r)
		r = regmap_read(fg->regmap, FGADC_CAR_CON1, &hi);
	r2 = fg_latch(fg, false);
	if (r || r2)
		return r ? r : r2;
	if (ua)
		*ua = (int)div_s64((s64)(s16)cur * UNIT_FGCURRENT_NUA, 1000);
	car = (s32)((hi << 16 | lo) & 0xffffffffu) >> 11;	/* bits 31..11, sign extended */
	if (car_nuah)
		*car_nuah = (s64)car * UNIT_FGCAR_NUAH;
	return 0;
}

static int fg_vbat_uv(struct mt6357_fg *fg, int *uv)
{
	int raw, r = iio_read_channel_raw(fg->vbat, &raw);

	if (r < 0)
		return r;
	*uv = VBAT_MV(raw) * 1000;
	return 0;
}

/* battery temperature in 0.1 C */
static int fg_temp(struct mt6357_fg *fg, int *dc)
{
	int mv, r, ohm, i, raw;

	r = iio_read_channel_raw(fg->temp, &raw);
	if (r < 0)
		return r;
	mv = TEMP_MV(raw);
	if (mv <= 0 || mv >= NTC_PULLUP_MV)
		return -ERANGE;
	ohm = NTC_PULLUP_OHM * mv / (NTC_PULLUP_MV - mv);
	if (ohm >= ntc[0].ohm) {
		*dc = ntc[0].c * 10;
		return 0;
	}
	for (i = 1; i < ARRAY_SIZE(ntc); i++)
		if (ohm >= ntc[i].ohm) {
			*dc = ntc[i - 1].c * 10 + (ntc[i - 1].ohm - ohm) * (ntc[i].c - ntc[i - 1].c) * 10 /
			      (ntc[i - 1].ohm - ntc[i].ohm);
			return 0;
		}
	*dc = ntc[ARRAY_SIZE(ntc) - 1].c * 10;
	return 0;
}

static int fg_status(struct mt6357_fg *fg)
{
	union power_supply_propval v;

	if (power_supply_get_property_from_supplier(fg->psy, POWER_SUPPLY_PROP_STATUS, &v))
		return POWER_SUPPLY_STATUS_DISCHARGING;
	return v.intval;
}

/* SOC (0.01 %) from the open-circuit voltage: battery voltage minus I x R at temperature */
static int fg_ocv_soc(struct mt6357_fg *fg, int uv, int ua, int dc)
{
	int ri = fg->info->factory_internal_resistance_uohm, pct;

	if (fg->info->resist_table)
		ri = ri * power_supply_temp2resist_simple(fg->info->resist_table, fg->info->resist_table_size,
							  dc / 10) / 100;
	uv -= (int)div_s64((s64)ua * ri, 1000000);
	pct = power_supply_batinfo_ocv2cap(fg->info, uv, dc / 10);
	return clamp(pct, 0, 100) * 100;
}

/* Displayed per cent of a table SOC (0.01 %): the charger's full point is 100. */
static int fg_cap_of(int soc, int full_soc)
{
	return clamp(DIV_ROUND_CLOSEST(soc * 100, full_soc), 0, 100);
}

/* May a SOC stored by user space replace the computed one? Not when the voltage says something else. */
static bool fg_restore_ok(int stored, int soc)
{
	return stored >= 0 && stored <= 10000 && abs(stored - soc) <= RESTORE_TOL;
}

static void fg_set_start(struct mt6357_fg *fg, int soc, s64 car)
{
	fg->soc_start = soc;
	fg->car_start_nuah = car;
	fg->soc = soc;
}

static void fg_update(struct mt6357_fg *fg)
{
	int ua, uv, dc = 250, st, cap;
	s64 car;
	bool changed;

	if (fg_read(fg, &ua, &car) || fg_vbat_uv(fg, &uv))
		return;
	fg_temp(fg, &dc);
	st = fg_status(fg);

	mutex_lock(&fg->lock);
	fg->soc = fg->soc_start + (int)div_s64((car - fg->car_start_nuah) * 10, fg->design_uah);
	fg->soc = clamp(fg->soc, 0, 10000);
	if (st == POWER_SUPPLY_STATUS_FULL && fg->last_status != POWER_SUPPLY_STATUS_FULL)
		fg_set_start(fg, fg->full_soc, car);	/* charge full: counter start moves to the full point */
	cap = fg_cap_of(fg->soc, fg->full_soc);
	if (st == POWER_SUPPLY_STATUS_FULL)
		cap = 100;
	else if (st == POWER_SUPPLY_STATUS_CHARGING)
		cap = max(cap, fg->cap);		/* no fall while charging */
	else
		cap = min(cap, fg->cap);		/* no rise while discharging */
	if (st != POWER_SUPPLY_STATUS_CHARGING && st != POWER_SUPPLY_STATUS_FULL &&
	    uv < fg->info->voltage_min_design_uv) {
		if (++fg->low >= LOW_POLLS)
			cap = 0;
	} else {
		fg->low = 0;
	}
	if (cap == 0 && fg->low < LOW_POLLS)
		cap = 1;				/* 0 % only from the voltage floor */
	changed = cap != fg->cap || st != fg->last_status;
	fg->cap = cap;
	fg->last_status = st;
	mutex_unlock(&fg->lock);
	if (changed)
		power_supply_changed(fg->psy);
}

static void fg_work(struct work_struct *w)
{
	struct mt6357_fg *fg = container_of(to_delayed_work(w), struct mt6357_fg, work);

	if (!READ_ONCE(fg->ready))
		return;				/* probe schedules the first run */
	fg_update(fg);
	queue_delayed_work(system_freezable_wq, &fg->work, msecs_to_jiffies(POLL_MS));
}

static void fg_external_power_changed(struct power_supply *psy)
{
	struct mt6357_fg *fg = power_supply_get_drvdata(psy);

	mod_delayed_work(system_freezable_wq, &fg->work, msecs_to_jiffies(500));
}

static const enum power_supply_property fg_props[] = {
	POWER_SUPPLY_PROP_STATUS, POWER_SUPPLY_PROP_PRESENT, POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CAPACITY, POWER_SUPPLY_PROP_CAPACITY_LEVEL, POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW, POWER_SUPPLY_PROP_CHARGE_NOW, POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_TEMP,
};

static int fg_get(struct power_supply *psy, enum power_supply_property p, union power_supply_propval *v)
{
	struct mt6357_fg *fg = power_supply_get_drvdata(psy);
	int r = 0, cap;

	if (!READ_ONCE(fg->ready) && (p == POWER_SUPPLY_PROP_CAPACITY || p == POWER_SUPPLY_PROP_CAPACITY_LEVEL ||
				      p == POWER_SUPPLY_PROP_CHARGE_NOW))
		return -ENODATA;
	switch (p) {
	case POWER_SUPPLY_PROP_STATUS:
		v->intval = fg_status(fg);
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		v->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		v->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		mutex_lock(&fg->lock);
		v->intval = fg->cap;
		mutex_unlock(&fg->lock);
		break;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		mutex_lock(&fg->lock);
		cap = fg->cap;
		mutex_unlock(&fg->lock);
		v->intval = cap == 100 ? POWER_SUPPLY_CAPACITY_LEVEL_FULL :
			    cap > 15 ? POWER_SUPPLY_CAPACITY_LEVEL_NORMAL :
			    cap > 5 ? POWER_SUPPLY_CAPACITY_LEVEL_LOW : POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		r = fg_vbat_uv(fg, &v->intval);
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		r = fg_read(fg, &v->intval, NULL);
		break;
	case POWER_SUPPLY_PROP_CHARGE_NOW:
		mutex_lock(&fg->lock);
		v->intval = (int)div_s64((s64)fg->soc * fg->design_uah, 10000);
		mutex_unlock(&fg->lock);
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:		/* what a charge reaches (the charger's full point) */
		mutex_lock(&fg->lock);
		v->intval = (int)div_s64((s64)fg->full_soc * fg->design_uah, 10000);
		mutex_unlock(&fg->lock);
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		v->intval = fg->design_uah;
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER: {
		/* raw coulomb counter (uAh, + = charged), read now: consumption between two readings, e.g. a sleep */
		s64 car;

		r = fg_read(fg, NULL, &car);
		if (!r)
			v->intval = (int)div_s64(car, 1000);
		break;
	}
	case POWER_SUPPLY_PROP_TEMP:
		r = fg_temp(fg, &v->intval);
		break;
	default:
		r = -EINVAL;
	}
	return r;
}

static const struct power_supply_desc fg_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = fg_props,
	.num_properties = ARRAY_SIZE(fg_props),
	.get_property = fg_get,
	.external_power_changed = fg_external_power_changed,
};

/* the PMIC's regmap: the pwrap device (parent of the PMIC MFD device), as mt6397-core does */
static struct regmap *fg_pmic_regmap(struct device *dev)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "mediatek,pmic", 0);
	struct platform_device *pmic;
	struct regmap *map = NULL;

	if (!np)
		return ERR_PTR(-ENODEV);
	pmic = of_find_device_by_node(np);
	of_node_put(np);
	if (!pmic)
		return ERR_PTR(-EPROBE_DEFER);
	if (pmic->dev.parent)
		map = dev_get_regmap(pmic->dev.parent, NULL);
	put_device(&pmic->dev);
	return map ? map : ERR_PTR(-EPROBE_DEFER);
}

static int mt6357_fg_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct power_supply_config cfg = {};
	struct mt6357_fg *fg;
	unsigned int con0;
	int r, ua, uv, dc = 250;
	u32 full;
	s64 car;

	fg = devm_kzalloc(dev, sizeof(*fg), GFP_KERNEL);
	if (!fg)
		return -ENOMEM;
	fg->dev = dev;
	platform_set_drvdata(pdev, fg);
	mutex_init(&fg->lock);
	fg->regmap = fg_pmic_regmap(dev);
	if (IS_ERR(fg->regmap))
		return dev_err_probe(dev, PTR_ERR(fg->regmap), "PMIC regmap\n");
	fg->vbat = devm_iio_channel_get(dev, "vbat");
	if (IS_ERR(fg->vbat))
		return dev_err_probe(dev, PTR_ERR(fg->vbat), "vbat channel\n");
	fg->temp = devm_iio_channel_get(dev, "temp");
	if (IS_ERR(fg->temp))
		return dev_err_probe(dev, PTR_ERR(fg->temp), "temp channel\n");

	r = regmap_read(fg->regmap, FGADC_CON0, &con0);
	if (r)
		return r;
	if (!(con0 & FG_ON))
		return dev_err_probe(dev, -ENODEV, "FG not enabled (FGADC_CON0 0x%04x)\n", con0);
	if (con0 & FG_SON_SLP_EN) {
		r = regmap_update_bits(fg->regmap, FGADC_CON0, FG_SON_SLP_EN, 0);
		if (r)
			return dev_err_probe(dev, r, "FG_SON_SLP_EN\n");
		dev_info(dev, "gauge sleep mode off (FGADC_CON0 was 0x%04x)\n", con0);
	}

	/* before the registration: the charger may call external_power_changed at once */
	r = devm_delayed_work_autocancel(dev, &fg->work, fg_work);
	if (r)
		return r;
	cfg.drv_data = fg;
	cfg.fwnode = dev_fwnode(dev);
	fg->psy = devm_power_supply_register(dev, &fg_desc, &cfg);
	if (IS_ERR(fg->psy))
		return dev_err_probe(dev, PTR_ERR(fg->psy), "register\n");
	r = power_supply_get_battery_info(fg->psy, &fg->info);
	if (r)
		return dev_err_probe(dev, r, "monitored-battery\n");
	fg->design_uah = fg->info->charge_full_design_uah;
	if (fg->design_uah <= 0 || fg->info->voltage_min_design_uv <= 0 || !fg->info->ocv_table_size[0])
		return dev_err_probe(dev, -EINVAL, "battery data incomplete\n");

	r = fg_read(fg, &ua, &car);
	if (!r)
		r = fg_vbat_uv(fg, &uv);
	if (r)
		return dev_err_probe(dev, r, "first reading\n");
	fg_temp(fg, &dc);
	fg->full_soc = FULL_SOC_DEFAULT;
	if (!device_property_read_u32(dev, "bigme,charge-full-percent", &full) && full * 100 >= FULL_SOC_MIN &&
	    full <= 100)
		fg->full_soc = full * 100;
	fg_set_start(fg, fg_ocv_soc(fg, uv, ua, dc), car);
	fg->cap = fg_cap_of(fg->soc, fg->full_soc);
	fg->last_status = -1;
	dev_info(dev, "start: %d.%02d %% from %d uV at %d uA, %d.%d C; capacity %d uAh, full at %d.%02d %%\n",
		 fg->soc / 100, fg->soc % 100, uv, ua, dc / 10, abs(dc % 10), fg->design_uah, fg->full_soc / 100,
		 fg->full_soc % 100);

	WRITE_ONCE(fg->ready, true);
	queue_delayed_work(system_freezable_wq, &fg->work, 0);
	return 0;
}

/* test switch: the gauge's own sleep mode (0 = off, the driver's setting, as stock; 1 = the power-on value) */
static ssize_t son_slp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);
	unsigned int con0;
	int r = regmap_read(fg->regmap, FGADC_CON0, &con0);

	return r ? r : sysfs_emit(buf, "%d\n", !!(con0 & FG_SON_SLP_EN));
}

static ssize_t son_slp_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);
	bool on;
	int r = kstrtobool(buf, &on);

	if (!r)
		r = regmap_update_bits(fg->regmap, FGADC_CON0, FG_SON_SLP_EN, on ? FG_SON_SLP_EN : 0);
	return r ? r : n;
}
static DEVICE_ATTR_ADMIN_RW(son_slp);

/* SOC in 0.01 % of the battery profile's capacity. Write: the value user space stored before the last shutdown. */
static ssize_t soc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);
	int soc;

	if (!READ_ONCE(fg->ready))
		return -ENODATA;
	mutex_lock(&fg->lock);
	soc = fg->soc;
	mutex_unlock(&fg->lock);
	return sysfs_emit(buf, "%d\n", soc);
}

static ssize_t soc_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);
	int v, r, old;
	s64 car;

	r = kstrtoint(buf, 10, &v);
	if (r)
		return r;
	if (!READ_ONCE(fg->ready))
		return -ENODATA;
	r = fg_read(fg, NULL, &car);
	if (r)
		return r;
	mutex_lock(&fg->lock);
	old = fg->soc_start + (int)div_s64((car - fg->car_start_nuah) * 10, fg->design_uah);
	old = clamp(old, 0, 10000);
	if (!fg_restore_ok(v, old)) {
		mutex_unlock(&fg->lock);
		dev_info(dev, "stored %d.%02d %% not used: the gauge is at %d.%02d %%\n", v / 100, abs(v % 100),
			 old / 100, old % 100);
		return -ERANGE;
	}
	fg_set_start(fg, v, car);
	if (fg->last_status != POWER_SUPPLY_STATUS_FULL)
		fg->cap = fg_cap_of(v, fg->full_soc);
	mutex_unlock(&fg->lock);
	dev_info(dev, "restored %d.%02d %% (the voltage said %d.%02d %%)\n", v / 100, v % 100, old / 100, old % 100);
	power_supply_changed(fg->psy);
	return n;
}
static DEVICE_ATTR_ADMIN_RW(soc);

/* the full point (0.01 %), for tuning; the default comes from the DT */
static ssize_t full_soc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(fg->full_soc));
}

static ssize_t full_soc_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct mt6357_fg *fg = dev_get_drvdata(dev);
	int v, r = kstrtoint(buf, 10, &v);

	if (r)
		return r;
	if (v < FULL_SOC_MIN || v > 10000)
		return -ERANGE;
	mutex_lock(&fg->lock);
	fg->full_soc = v;
	mutex_unlock(&fg->lock);
	mod_delayed_work(system_freezable_wq, &fg->work, 0);
	return n;
}
static DEVICE_ATTR_ADMIN_RW(full_soc);

static struct attribute *mt6357_fg_attrs[] = {
	&dev_attr_son_slp.attr,
	&dev_attr_soc.attr,
	&dev_attr_full_soc.attr,
	NULL
};
ATTRIBUTE_GROUPS(mt6357_fg);

static const struct of_device_id mt6357_fg_of_match[] = {
	{ .compatible = "bigme,b6-mt6357-fuel-gauge" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6357_fg_of_match);

static struct platform_driver mt6357_fg_driver = {
	.probe = mt6357_fg_probe,
	.driver = {
		.name = "mt6357-fg",
		.of_match_table = mt6357_fg_of_match,
		.dev_groups = mt6357_fg_groups,
	},
};
module_platform_driver(mt6357_fg_driver);

MODULE_DESCRIPTION("MT6357 fuel gauge (Bigme B6)");
MODULE_LICENSE("GPL");
