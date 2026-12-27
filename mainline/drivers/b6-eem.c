// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 (MT6765): CPU voltage tracking with the SoC's EEM block ("PTP-OD", upstream name SVS), as the stock
 * kernel's eem_v2/mt6765 driver does it (docs/power-mainline.md "Live voltage tracking").
 *
 * The block sits in the thermal controller's register page (0x1100b000 + 0xc00, banked by EEMCORESEL at 0xf00;
 * the thermal driver never touches these). Per bank a state machine measures the silicon with on-chip detectors:
 *   INIT01  at a fixed VPROC of 800 mV (VBOOT), no DVFS: DC and aging offsets of this chip, now
 *   INIT02  from eFuse data + those offsets: the voltage each frequency needs (8 values per bank), valid at any
 *           temperature; this table is the fallback
 *   MON     the same table corrected for the temperature the thermal controller measures; an interrupt whenever
 *           it changes
 * Four banks ("two-line", stock ENABLE_LOO): L and LL low half (OPP 8-15, INIT01 + INIT02 + MON) and L_HI, LL_HI
 * (OPP 0-7, INIT02 + MON with the offsets of the low bank). The CCI bank has no features in stock.
 *
 * This driver only measures and computes. Voltages are applied by the SSPM from b6-cpufreq's table
 * (b6cf_update_volt, which checks every value again: signoff + 10 steps at most, 600 mV at least, falling with
 * the OPP index), and only with "apply 1". At or below 25 °C (until above 27 °C), with an unreadable temperature
 * and after any error the INIT02 table is used, as stock.
 *
 * debugfs b6eem/ctl: "start" (INIT01 needs the boot state: before b6cpufreq/start, VPROC at 800 mV), "stop",
 * "apply 0|1", "margin N" (extra steps on every value, default 0 = stock); b6eem/status. Run by b6-pm.
 * System sleep as stock: INIT02 table while asleep, INIT02 again after the wake (the offsets are kept).
 */
#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_qos.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/thermal.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "b6-cpufreq.h"

/* registers (stock mtk_defeem.h); 0xc00-0xc88 are per bank */
#define EEM_DESCHAR		0xc00
#define EEM_TEMPCHAR		0xc04
#define EEM_DETCHAR		0xc08
#define EEM_DCCONFIG		0xc10
#define EEM_AGECONFIG		0xc14
#define EEM_FREQPCT30		0xc18
#define EEM_FREQPCT74		0xc1c
#define EEM_LIMITVALS		0xc20
#define EEM_VBOOT		0xc24
#define EEM_DETWINDOW		0xc28
#define EEM_CONFIG		0xc2c
#define EEM_TSCALCS		0xc30
#define EEM_RUNCONFIG		0xc34
#define EEM_EN			0xc38
#define EEM_INIT2VALS		0xc3c
#define EEM_DCVALUES		0xc40
#define EEM_AGEVALUES		0xc44
#define EEM_VOP30		0xc48
#define EEM_VOP74		0xc4c
#define EEM_TEMP		0xc50
#define EEM_INTSTS		0xc54
#define EEM_INTEN		0xc5c
#define EEM_CHKSHIFT		0xc64
#define EEM_CTL0		0xc88
#define EEM_CORESEL		0xf00
#define EEM_ODINTST		0xf08

/* stock mtk_eem_config.h */
#define VBOOT_VAL		0x30	/* EEM steps: 500 mV + 6.25 mV * n = 800 mV */
#define VMAX_VAL		0x64
#define VMIN_VAL		0x10
#define VCO_VAL			0x10
#define DVTFIXED_VAL		0x8
#define DVTFIXED_M_VAL		0x4
#define DTHI_VAL		0x01
#define DTLO_VAL		0xfe
#define DETMAX_VAL		0xffff
#define DETWINDOW_VAL		0xa28
#define AGECONFIG_VAL		0x555555
#define DCCONFIG_VAL		0x555555
#define CORESEL_VAL		0x8fff0000
#define CORESEL_INIT2_VAL	0x0fff0000
#define INVERT_TEMP		25000	/* m°C: at or below, the INIT02 table */
#define OVER_INV_TEMP		27000
#define MARGIN_ADD_OFF		10	/* PMIC steps above signoff at most */
#define EEM_TO_PMIC		3	/* EEM step n = PMIC step n - 3 (500 mV vs 518.75 mV base, both 6.25 mV) */

/* MT6357, as stock: forced PWM on VPROC during INIT01; the buck's output code */
#define MT6357_BUCK_VPROC_DBG0		0x14a2
#define MT6357_VCORE_VPROC_ANA_CON0	0x170e
#define MT6357_VPROC_FPWM		BIT(2)

#define NR_OPP			B6CF_EEM_NR_OPP
#define NR_BANK			5
#define NR_WORDS		14	/* devinfo indices 50-63 */

enum { DET_L, DET_2L, DET_L_HI, DET_2L_HI, NR_DET };
enum { ST_IDLE, ST_INIT01, ST_INIT02, ST_RUN, ST_ERROR };

struct b6eem_det {
	const char *name;
	u8 bank, cluster, lo;		/* lo: index of the low-half detector (itself for a low one) */
	bool hi;
	u32 max_khz, ctl0;
	u8 dvtfixed;
	/* eFuse */
	u8 mdes, bdes, dcmdet, dcbdet, mtdes;
	bool initen, monen;
	/* thermal calibration */
	u32 mts, bts;
	/* INIT01 */
	u32 dcvoffset, agevoffset;
	bool init01, init02, inv, both;
	u8 freq[NR_OPP];
	u8 volt[NR_OPP], volt_init2[NR_OPP];	/* EEM steps */
	u8 pmic[NR_OPP];			/* PMIC steps computed for the cluster (low detectors) */
	u32 n_init01, n_init02, n_mon, n_err, n_skip, n_verr, n_apply, n_refused;
	u32 last_vop30, last_vop74, last_temp_reg, last_sts, last_en;
	int temp;
};

struct b6eem {
	struct device *dev;
	void __iomem *base;
	struct regmap *pmic;
	struct mutex lock;		/* bank select + every register of the block + state */
	wait_queue_head_t wq;
	struct b6eem_det det[NR_DET];
	u32 efuse[NR_WORDS];
	bool efuse_ok, apply, suspended;
	unsigned int margin;
	int state, err;
	struct thermal_zone_device *tz;
	struct dentry *dir;
};

static const struct {
	const char *name;
	u8 bank, cluster, lo;
	bool hi;
	u32 max_khz, ctl0;
	u8 dvtfixed;
} b6eem_dets[NR_DET] = {
	[DET_L]     = { "L",     0, 0, DET_L,  false, 1750000, 0x00000001, DVTFIXED_M_VAL },
	[DET_2L]    = { "LL",    1, 1, DET_2L, false, 1050000, 0x00010001, DVTFIXED_M_VAL },
	[DET_L_HI]  = { "L_HI",  3, 0, DET_L,  true,  2301000, 0x00000001, DVTFIXED_VAL },
	[DET_2L_HI] = { "LL_HI", 4, 1, DET_2L, true,  1800000, 0x00010001, DVTFIXED_VAL },
};

static u32 rd(struct b6eem *e, u32 reg)
{
	return readl(e->base + reg);
}

static void wr(struct b6eem *e, u32 reg, u32 val)
{
	writel(val, e->base + reg);
}

/* stock base_ops_switch_bank */
static void b6eem_bank(struct b6eem *e, unsigned int bank, bool init01)
{
	u32 v = (rd(e, EEM_CORESEL) & ~GENMASK(2, 0)) | bank;

	if (init01) {
		v |= CORESEL_VAL;
	} else {
		v |= CORESEL_INIT2_VAL;
		v &= 0x0fffffff;
	}
	wr(e, EEM_CORESEL, v);
}

/* stock base_ops_set_phase; phase: 1 = INIT01, 5 = INIT02, 2 = MON (the EEMEN values) */
static void b6eem_set_phase(struct b6eem *e, struct b6eem_det *d, u32 phase)
{
	const u8 *f = d->freq + (d->hi ? 0 : NR_OPP / 2);

	b6eem_bank(e, d->bank, phase == 1);
	wr(e, EEM_DESCHAR, (u32)d->bdes << 8 | d->mdes);
	wr(e, EEM_TEMPCHAR, VCO_VAL << 16 | (u32)d->mtdes << 8 | d->dvtfixed);
	wr(e, EEM_DETCHAR, (u32)d->dcbdet << 8 | d->dcmdet);
	wr(e, EEM_DCCONFIG, DCCONFIG_VAL);
	wr(e, EEM_AGECONFIG, AGECONFIG_VAL);
	if (phase == 2)
		wr(e, EEM_TSCALCS, (d->bts << 12 & 0xfff000) | (d->mts & 0xfff));
	wr(e, EEM_RUNCONFIG, 0x80000000);	/* AGEM = 0 */
	wr(e, EEM_FREQPCT30, (u32)f[3] << 24 | (u32)f[2] << 16 | (u32)f[1] << 8 | f[0]);
	wr(e, EEM_FREQPCT74, (u32)f[7] << 24 | (u32)f[6] << 16 | (u32)f[5] << 8 | f[4]);
	wr(e, EEM_LIMITVALS, VMAX_VAL << 24 | VMIN_VAL << 16 | DTHI_VAL << 8 | DTLO_VAL);
	wr(e, EEM_VBOOT, VBOOT_VAL);
	wr(e, EEM_DETWINDOW, DETWINDOW_VAL);
	wr(e, EEM_CONFIG, DETMAX_VAL);
	wr(e, EEM_CHKSHIFT, 0x77);
	wr(e, EEM_CTL0, d->ctl0);
	wr(e, EEM_INTSTS, 0xffffffff);
	switch (phase) {
	case 1:
		wr(e, EEM_INTEN, 0x00005f01);
		wr(e, EEM_EN, 0x1);
		udelay(250);	/* stock: all banks' phase cannot be set without delay */
		break;
	case 5:
		wr(e, EEM_INTEN, 0x00005f01);
		wr(e, EEM_INIT2VALS, (d->agevoffset << 16 & 0xffff0000) |
		   (FIELD_GET(GENMASK(7, 4), e->efuse[0]) ? d->dcvoffset & 0xffff : 0));
		wr(e, EEM_EN, 0x5);
		udelay(200);
		break;
	default:
		wr(e, EEM_INTEN, 0x00ff0000);
		wr(e, EEM_EN, 0x2);
		break;
	}
}

static void b6eem_off(struct b6eem *e, unsigned int bank)
{
	b6eem_bank(e, bank, false);
	wr(e, EEM_EN, 0);
	wr(e, EEM_INTSTS, 0x00ffffff);
}

/* stock read_volt_from_VOP: a low bank fills OPP 8-15, a high bank OPP 0-7 */
static void b6eem_read_vop(struct b6eem *e, struct b6eem_det *d)
{
	u8 *v = d->volt + (d->hi ? 0 : NR_OPP / 2);
	u32 a = rd(e, EEM_VOP30), b = rd(e, EEM_VOP74);
	int i;

	d->last_vop30 = a;
	d->last_vop74 = b;
	for (i = 0; i < 4; i++) {
		v[i] = a >> (8 * i);
		v[4 + i] = b >> (8 * i);
	}
}

static int b6eem_pmic_clamp(int step)
{
	return clamp(step, VMIN_VAL - EEM_TO_PMIC, VMAX_VAL - EEM_TO_PMIC);
}

/*
 * Stock eem_set_eem_volt for the cluster of @org: the table of its low detector (the high one's half copied in)
 * to PMIC steps, capped at signoff + 10 steps, made to fall with the OPP index, and handed to b6-cpufreq. Not
 * before both halves have an INIT02 result (stock applies the mix of one half and signoff - 3 steps for a moment).
 */
static void b6eem_set_volt(struct b6eem *e, struct b6eem_det *org)
{
	struct b6eem_det *d = &e->det[org->lo];
	u8 p[NR_OPP];
	int i, temp = 0;

	if (org->hi)
		memcpy(d->volt, org->volt, NR_OPP / 2);
	if (!e->tz || thermal_zone_get_temp(e->tz, &temp)) {
		d->temp = INT_MIN;
		d->inv = true;
	} else {
		d->temp = temp;
		if (temp <= INVERT_TEMP)
			d->inv = true;
		else if (d->inv && temp > OVER_INV_TEMP)
			d->inv = false;
	}
	if (d->inv)
		memcpy(d->volt, d->volt_init2, NR_OPP);
	if (!d->both)
		return;
	for (i = 0; i < NR_OPP; i++) {
		p[i] = min(b6eem_pmic_clamp(d->volt[i] - EEM_TO_PMIC + (int)e->margin),
			   b6eem_pmic_clamp(b6cf_signoff_step(d->cluster, i) + MARGIN_ADD_OFF));
		if (i && p[i] > p[i - 1]) {
			if (org->hi) {
				p[i] = p[i - 1];
			} else {
				p[i - 1] = p[i];
				if (i > 1 && p[i] > p[i - 2])
					p[i - 2] = p[i];
			}
		}
	}
	memcpy(d->pmic, p, NR_OPP);
	if (!e->apply || e->suspended)
		return;
	if (b6cf_update_volt(d->cluster, p))
		d->n_refused++;
	else
		d->n_apply++;
}

static void b6eem_fail(struct b6eem *e, struct b6eem_det *d, int err)
{
	struct b6eem_det *lo = &e->det[d->lo];

	d->n_err++;
	d->last_sts = rd(e, EEM_INTSTS);
	d->last_en = rd(e, EEM_EN);
	wr(e, EEM_EN, 0);
	wr(e, EEM_INTSTS, 0x00ffffff);
	dev_err(e->dev, "%s: error (INTSTS %#x, EN %#x): INIT02 table\n", d->name, d->last_sts, d->last_en);
	/* stock BY_MON_ERROR / BY_INIT_ERROR: back to the INIT02 table (or, without one, what b6-cpufreq has) */
	if (lo->both) {
		memcpy(lo->volt, lo->volt_init2, NR_OPP);
		b6eem_set_volt(e, lo);
	}
	if (e->state != ST_RUN) {
		e->state = ST_ERROR;
		e->err = err;
	}
}

static void b6eem_handle(struct b6eem *e, struct b6eem_det *d)
{
	struct b6eem_det *lo = &e->det[d->lo];
	u32 sts = rd(e, EEM_INTSTS), en = rd(e, EEM_EN);
	u8 *v = d->volt + (d->hi ? 0 : NR_OPP / 2);
	bool verr = false;
	int i;

	if (sts == 0x1 && (en & 0x7) == 0x1) {			/* INIT01 done */
		/* stock ("hw bug, workaround"): the offset negated, 0 when that is negative */
		d->dcvoffset = ~(rd(e, EEM_DCVALUES) & 0xffff) + 1;
		if (d->dcvoffset & 0x8000)
			d->dcvoffset = 0;
		d->agevoffset = rd(e, EEM_AGEVALUES) & 0xffff;
		wr(e, EEM_EN, 0);
		wr(e, EEM_INTSTS, 0x1);
		d->init01 = true;
		d->n_init01++;
	} else if (sts == 0x1 && (en & 0x7) == 0x5) {		/* INIT02 done */
		b6eem_read_vop(e, d);
		memcpy(lo->volt_init2 + (d->hi ? 0 : NR_OPP / 2), v, NR_OPP / 2);
		d->init02 = true;
		d->n_init02++;
		if (e->det[DET_L + d->cluster].init02 && e->det[DET_L_HI + d->cluster].init02)
			lo->both = true;
		b6eem_set_volt(e, d);
		wr(e, EEM_EN, 0);
		wr(e, EEM_INTSTS, 0x1);
		if (d->initen && d->monen)
			b6eem_set_phase(e, d, 2);
	} else if (sts & 0x00ff0000) {				/* MON: new values */
		d->last_temp_reg = rd(e, EEM_TEMP);
		/* stock: 0x65-0xb1 = the thermal controller has no valid reading yet */
		if ((d->last_temp_reg & 0xff) > 0x64 && (d->last_temp_reg & 0xff) < 0xb2) {
			d->n_skip++;
		} else {
			b6eem_read_vop(e, d);
			/* the low bank's interrupt may not come: its values again while it used the INIT02 table */
			if (d->hi && lo->both && lo->inv) {
				b6eem_bank(e, lo->bank, false);
				b6eem_read_vop(e, lo);
				b6eem_bank(e, d->bank, false);
			}
			for (i = 1; i < NR_OPP / 2; i++)
				verr |= v[i] > v[i - 1];
			if (verr) {
				d->n_verr++;
				memcpy(lo->volt, lo->volt_init2, NR_OPP);
				if (d->hi)
					memcpy(d->volt, lo->volt_init2, NR_OPP / 2);
			}
			d->n_mon++;
			b6eem_set_volt(e, d);
		}
		wr(e, EEM_INTSTS, 0x00ff0000);
	} else {
		b6eem_fail(e, d, -EIO);
	}
}

static irqreturn_t b6eem_irq(int irq, void *data)
{
	struct b6eem *e = data;
	int i;

	mutex_lock(&e->lock);
	for (i = 0; i < NR_BANK; i++) {
		struct b6eem_det *d = NULL;
		int j;

		if (rd(e, EEM_ODINTST) & BIT(i))	/* bit set = this bank has no interrupt */
			continue;
		for (j = 0; j < NR_DET; j++)
			if (e->det[j].bank == i)
				d = &e->det[j];
		if (!d) {				/* the CCI bank is never started */
			b6eem_off(e, i);
			continue;
		}
		b6eem_bank(e, i, false);
		b6eem_handle(e, d);
	}
	mutex_unlock(&e->lock);
	wake_up(&e->wq);
	return IRQ_HANDLED;
}

static bool b6eem_all(struct b6eem *e, bool init02)
{
	int i;

	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];

		if (init02 ? !d->init02 : (!d->hi && !d->init01))
			return false;
	}
	return true;
}

static void b6eem_stop_locked(struct b6eem *e)
{
	int i;

	for (i = 0; i < NR_BANK; i++)
		b6eem_off(e, i);
}

/* INIT02 on all four banks (start, and after a system sleep); the interrupts go on into MON */
static int b6eem_init02(struct b6eem *e)
{
	int i;

	mutex_lock(&e->lock);
	e->state = ST_INIT02;
	for (i = 0; i < NR_DET; i++) {
		e->det[i].init02 = false;
		b6eem_set_phase(e, &e->det[i], 5);
	}
	mutex_unlock(&e->lock);
	if (!wait_event_timeout(e->wq, b6eem_all(e, true) || e->state == ST_ERROR, msecs_to_jiffies(500)) ||
	    e->state == ST_ERROR) {
		mutex_lock(&e->lock);
		b6eem_stop_locked(e);
		if (e->state != ST_ERROR)
			e->err = -ETIMEDOUT;
		e->state = ST_ERROR;
		mutex_unlock(&e->lock);
		dev_err(e->dev, "INIT02 failed (%d)\n", e->err);
		return e->err;
	}
	mutex_lock(&e->lock);
	e->state = ST_RUN;
	mutex_unlock(&e->lock);
	return 0;
}

static int b6eem_init01(struct b6eem *e)
{
	struct pm_qos_request qos;
	unsigned int vosel = 0;
	int i, ret;

	/* INIT01 needs VPROC at VBOOT and no DVFS: the state LK leaves, before the SSPM takes over */
	if (b6cf_started()) {
		dev_err(e->dev, "start refused: CPU DVFS already runs\n");
		return -EBUSY;
	}
	ret = regmap_read(e->pmic, MT6357_BUCK_VPROC_DBG0, &vosel);
	if (ret || (vosel & 0x7f) != VBOOT_VAL - EEM_TO_PMIC) {
		dev_err(e->dev, "start refused: VPROC code %#x, need %#x (800 mV) (%d)\n", vosel & 0x7f,
			VBOOT_VAL - EEM_TO_PMIC, ret);
		return ret ? ret : -EINVAL;
	}
	/* stock: no deep idle, forced PWM on the buck while the detectors measure */
	cpu_latency_qos_add_request(&qos, 0);
	regmap_update_bits(e->pmic, MT6357_VCORE_VPROC_ANA_CON0, MT6357_VPROC_FPWM, MT6357_VPROC_FPWM);
	usleep_range(1000, 2000);
	mutex_lock(&e->lock);
	e->state = ST_INIT01;
	b6eem_set_phase(e, &e->det[DET_L], 1);
	b6eem_set_phase(e, &e->det[DET_2L], 1);
	mutex_unlock(&e->lock);
	ret = wait_event_timeout(e->wq, b6eem_all(e, false) || e->state == ST_ERROR, msecs_to_jiffies(500));
	regmap_update_bits(e->pmic, MT6357_VCORE_VPROC_ANA_CON0, MT6357_VPROC_FPWM, 0);
	cpu_latency_qos_remove_request(&qos);
	mutex_lock(&e->lock);
	if (!ret || e->state == ST_ERROR) {
		b6eem_stop_locked(e);
		if (e->state != ST_ERROR)
			e->err = -ETIMEDOUT;
		e->state = ST_ERROR;
		mutex_unlock(&e->lock);
		dev_err(e->dev, "INIT01 failed (%d)\n", e->err);
		return e->err;
	}
	for (i = DET_L_HI; i < NR_DET; i++) {
		e->det[i].dcvoffset = e->det[e->det[i].lo].dcvoffset;
		e->det[i].agevoffset = e->det[e->det[i].lo].agevoffset;
	}
	mutex_unlock(&e->lock);
	return 0;
}

static int b6eem_start(struct b6eem *e)
{
	bool have01;
	int i, j, ret;

	ret = b6cf_check_bin();		/* the signoff limits are one speed bin's */
	if (ret)
		return ret;
	mutex_lock(&e->lock);
	if (e->state != ST_IDLE || !e->efuse_ok) {
		ret = e->efuse_ok ? -EBUSY : -ENODATA;
		mutex_unlock(&e->lock);
		return ret;
	}
	if (!e->tz) {
		e->tz = thermal_zone_get_zone_by_name("cpu-thermal");
		if (IS_ERR(e->tz))
			e->tz = NULL;	/* no temperature: the INIT02 table, as stock */
	}
	/* the offsets of an INIT01 of this boot stay valid: a start after a stop goes on from INIT02 */
	have01 = e->det[DET_L].init01 && e->det[DET_2L].init01;
	e->err = 0;
	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];

		d->init02 = d->both = d->inv = false;
		if (!d->hi)	/* until INIT02: signoff */
			for (j = 0; j < NR_OPP; j++)
				d->volt[j] = d->volt_init2[j] = b6cf_signoff_step(d->cluster, j) + EEM_TO_PMIC;
	}
	mutex_unlock(&e->lock);
	if (!have01) {
		ret = b6eem_init01(e);
		if (ret)
			return ret;
	}
	ret = b6eem_init02(e);
	if (!ret)
		dev_info(e->dev, "running (%s), INIT02 table: L %u-%u mV, LL %u-%u mV\n",
			 e->apply ? "applied" : "dry run",
			 B6CF_EEM_STEP_UV(e->det[DET_L].pmic[0]) / 1000,
			 B6CF_EEM_STEP_UV(e->det[DET_L].pmic[NR_OPP - 1]) / 1000,
			 B6CF_EEM_STEP_UV(e->det[DET_2L].pmic[0]) / 1000,
			 B6CF_EEM_STEP_UV(e->det[DET_2L].pmic[NR_OPP - 1]) / 1000);
	return ret;
}

static void b6eem_stop(struct b6eem *e)
{
	int i;

	mutex_lock(&e->lock);
	b6eem_stop_locked(e);
	if (e->state == ST_RUN)
		for (i = DET_L; i <= DET_2L; i++) {
			memcpy(e->det[i].volt, e->det[i].volt_init2, NR_OPP);
			e->det[i].inv = true;
			b6eem_set_volt(e, &e->det[i]);
		}
	e->state = ST_IDLE;
	mutex_unlock(&e->lock);
}

static ssize_t b6eem_ctl_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	struct b6eem *e = f->private_data;
	char buf[32];
	unsigned int v;
	int ret = 0, i;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	strim(buf);
	if (!strcmp(buf, "start")) {
		ret = b6eem_start(e);
	} else if (!strcmp(buf, "stop")) {
		b6eem_stop(e);
	} else if (sscanf(buf, "apply %u", &v) == 1 && v <= 1) {
		mutex_lock(&e->lock);
		e->apply = v;
		if (e->state == ST_RUN)
			for (i = DET_L; i <= DET_2L; i++)
				b6eem_set_volt(e, &e->det[i]);
		mutex_unlock(&e->lock);
	} else if (sscanf(buf, "margin %u", &v) == 1 && v <= MARGIN_ADD_OFF) {
		mutex_lock(&e->lock);
		e->margin = v;
		if (e->state == ST_RUN)
			for (i = DET_L; i <= DET_2L; i++)
				b6eem_set_volt(e, &e->det[i]);
		mutex_unlock(&e->lock);
	} else {
		ret = -EINVAL;
	}
	return ret ? ret : len;
}

static const struct file_operations b6eem_ctl_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = b6eem_ctl_write,
	.llseek = default_llseek,
};

static int b6eem_status_show(struct seq_file *s, void *unused)
{
	static const char * const st[] = { "idle", "init01", "init02", "running", "error" };
	struct b6eem *e = s->private;
	int i, j;

	mutex_lock(&e->lock);
	seq_printf(s, "state %s%s, apply %u, margin %u, efuse %s, error %d\n", st[e->state],
		   e->suspended ? " (suspended)" : "", e->apply, e->margin, e->efuse_ok ? "ok" : "missing", e->err);
	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];

		seq_printf(s, "%s: bank %u mdes %#x bdes %#x mtdes %#x dcmdet %#x dcbdet %#x initen %u monen %u mts %#x bts %#x\n",
			   d->name, d->bank, d->mdes, d->bdes, d->mtdes, d->dcmdet, d->dcbdet, d->initen, d->monen,
			   d->mts, d->bts);
		seq_printf(s, "%s: dcv %#x agev %#x init01 %u/%u init02 %u/%u mon %u skip %u verr %u err %u vop %#010x %#010x temp-reg %#x\n",
			   d->name, d->dcvoffset, d->agevoffset, d->init01, d->n_init01, d->init02, d->n_init02,
			   d->n_mon, d->n_skip, d->n_verr, d->n_err, d->last_vop30, d->last_vop74, d->last_temp_reg);
		seq_printf(s, "%s: freq", d->name);
		for (j = 0; j < NR_OPP; j++)
			seq_printf(s, " %u", d->freq[j]);
		seq_putc(s, '\n');
	}
	for (i = DET_L; i <= DET_2L; i++) {
		struct b6eem_det *d = &e->det[i];

		seq_printf(s, "%s: temp %d inv %u both %u applied %u refused %u\n", d->name, d->temp, d->inv, d->both,
			   d->n_apply, d->n_refused);
		seq_printf(s, "%s init2", d->name);
		for (j = 0; j < NR_OPP; j++)
			seq_printf(s, " %d", b6eem_pmic_clamp(d->volt_init2[j] - EEM_TO_PMIC));
		seq_printf(s, "\n%s now", d->name);
		for (j = 0; j < NR_OPP; j++)
			seq_printf(s, " %u", d->pmic[j]);
		seq_printf(s, "\n%s mV", d->name);
		for (j = 0; j < NR_OPP; j++)
			seq_printf(s, " %u.%02u", B6CF_EEM_STEP_UV(d->pmic[j]) / 1000,
				   B6CF_EEM_STEP_UV(d->pmic[j]) % 1000 / 10);
		seq_putc(s, '\n');
	}
	mutex_unlock(&e->lock);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(b6eem_status);

/* stock get_devinfo + eem_init_det (two-line layout); every word must be programmed */
static bool b6eem_parse_efuse(struct b6eem *e)
{
	static const u8 word[NR_WORDS - 2] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 11, 12, 13 };	/* indices 50-58, 61-63 */
	/* per detector: word of BDES/MDES/DCBDET/DCMDET, word and shift of MTDES/INITEN/MONEN */
	static const u8 map[NR_DET][3] = {
		[DET_L] = { 1, 2, 16 }, [DET_2L] = { 3, 2, 0 }, [DET_L_HI] = { 4, 5, 16 }, [DET_2L_HI] = { 6, 5, 0 },
	};
	const u32 *w = e->efuse;
	int i;

	for (i = 1; i < ARRAY_SIZE(word); i++)
		if (!w[word[i]])
			return false;
	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];
		u32 a = w[map[i][0]], b = w[map[i][1]] >> map[i][2];

		d->bdes = a;
		d->mdes = a >> 8;
		d->dcbdet = a >> 16;
		d->dcmdet = a >> 24;
		d->mtdes = b;
		d->initen = b & BIT(8);
		d->monen = b & BIT(9);
	}
	return true;
}

/*
 * Stock thermal driver (mtk_tc.c tscpu_thermal_cal_prepare, _2, get_thermal_slope_intercept): slope MTS and
 * intercept BTS of the sensor the bank's monitor mode uses. @t: devinfo words 100, 101, 102.
 */
static void b6eem_thermal_cal(struct b6eem *e, const u32 *t)
{
	int adc_ge = FIELD_GET(GENMASK(31, 22), t[1]), adc_oe = FIELD_GET(GENMASK(21, 12), t[1]);
	int vts[2] = { FIELD_GET(GENMASK(25, 17), t[0]), FIELD_GET(GENMASK(16, 8), t[0]) };
	int degc = FIELD_GET(GENMASK(6, 1), t[0]), slope = FIELD_GET(GENMASK(31, 26), t[0]);
	bool sign = t[0] & BIT(7), cal = t[0] & BIT(0), id = t[1] & BIT(9);
	int ge, oe, gain, o_slope, i;

	if (!id)
		slope = 0;
	if (cal) {	/* stock eDataCorrector */
		if (adc_ge < 265 || adc_ge > 758)
			adc_ge = 512;
		if (adc_oe < 265 || adc_oe > 758)
			adc_oe = 512;
		for (i = 0; i < 2; i++)
			if (vts[i] > 484)
				vts[i] = 260;
		if (degc < 1 || degc > 63)
			degc = 40;
	} else {
		adc_ge = adc_oe = 512;
		vts[0] = vts[1] = 260;
		degc = 40;
		sign = false;
		slope = 0;
	}
	ge = (adc_ge - 512) * 10000 / 4096;
	oe = adc_oe - 512;
	gain = 10000 + ge;
	o_slope = sign ? 1534 - slope * 10 : 1534 + slope * 10;
	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];
		/* stock: L -> THERMAL_BANK0 = sensor 1, LL -> THERMAL_BANK1 = sensor 2 */
		int x_roomt = ((vts[d->cluster] + 3350 - oe) * 10000 / 4096) * 10000 / gain;
		unsigned int t0 = (10000 * 100000 / gain) * 15 / 18, t1, t2;

		d->mts = t0 * 10 / o_slope;
		t0 = degc * 10 / 2;
		t1 = ((10000 * 100000 / 4096 / gain) * oe + x_roomt * 10) * 15 / 18;
		t2 = t1 * 100 / o_slope;
		d->bts = (t0 + t2 - 250) * 4 / 10;
	}
}

static int b6eem_read_cell(struct device *dev, const char *name, u32 *out, size_t words)
{
	struct nvmem_cell *cell = nvmem_cell_get(dev, name);
	size_t len;
	u32 *buf;

	if (IS_ERR(cell))
		return PTR_ERR(cell);
	buf = nvmem_cell_read(cell, &len);
	nvmem_cell_put(cell);
	if (IS_ERR(buf))
		return PTR_ERR(buf);
	if (len < words * 4) {
		kfree(buf);
		return -EINVAL;
	}
	memcpy(out, buf, words * 4);
	kfree(buf);
	return 0;
}

static int b6eem_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct platform_device *pmic;
	struct device_node *np;
	struct resource *res;
	struct b6eem *e;
	struct clk *clk;
	u32 tcal[3];
	int i, j, irq, ret;

	e = devm_kzalloc(dev, sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->dev = dev;
	mutex_init(&e->lock);
	init_waitqueue_head(&e->wq);
	/* the page belongs to the thermal driver: mapped, not claimed */
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -EINVAL;
	e->base = devm_ioremap(dev, res->start, resource_size(res));
	if (!e->base)
		return -ENOMEM;
	clk = devm_clk_get_enabled(dev, NULL);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	np = of_parse_phandle(dev->of_node, "b6,pmic", 0);
	pmic = np ? of_find_device_by_node(np) : NULL;
	of_node_put(np);
	if (!pmic)
		return -EPROBE_DEFER;
	e->pmic = dev_get_regmap(pmic->dev.parent, NULL);
	put_device(&pmic->dev);
	if (!e->pmic)
		return -EPROBE_DEFER;
	ret = b6eem_read_cell(dev, "eem-data", e->efuse, NR_WORDS);
	if (ret)
		return ret;
	ret = b6eem_read_cell(dev, "thermal-data", tcal, 3);
	if (ret)
		return ret;
	for (i = 0; i < NR_DET; i++) {
		struct b6eem_det *d = &e->det[i];

		d->name = b6eem_dets[i].name;
		d->bank = b6eem_dets[i].bank;
		d->cluster = b6eem_dets[i].cluster;
		d->lo = b6eem_dets[i].lo;
		d->hi = b6eem_dets[i].hi;
		d->max_khz = b6eem_dets[i].max_khz;
		d->ctl0 = b6eem_dets[i].ctl0;
		d->dvtfixed = b6eem_dets[i].dvtfixed;
		for (j = 0; j < NR_OPP; j++)	/* stock PERCENT(): rounded up */
			d->freq[j] = DIV_ROUND_UP(b6cf_opp_mhz(d->cluster, j) * 100000U, d->max_khz);
	}
	e->efuse_ok = b6eem_parse_efuse(e);
	for (i = 0; i < NR_DET; i++)
		e->efuse_ok &= e->det[i].initen;
	b6eem_thermal_cal(e, tcal);

	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	mutex_lock(&e->lock);
	b6eem_stop_locked(e);	/* nothing pending from an earlier kernel */
	mutex_unlock(&e->lock);
	ret = devm_request_threaded_irq(dev, irq, NULL, b6eem_irq, IRQF_ONESHOT, "b6-eem", e);
	if (ret)
		return ret;
	platform_set_drvdata(pdev, e);
	e->dir = debugfs_create_dir("b6eem", NULL);
	debugfs_create_file("ctl", 0200, e->dir, e, &b6eem_ctl_fops);
	debugfs_create_file("status", 0400, e->dir, e, &b6eem_status_fops);
	if (!e->efuse_ok)
		dev_warn(dev, "no EEM eFuse data: voltage tracking unavailable\n");
	return 0;
}

static void b6eem_remove(struct platform_device *pdev)
{
	struct b6eem *e = platform_get_drvdata(pdev);

	b6eem_stop(e);
	debugfs_remove_recursive(e->dir);
}

/* stock eem_suspend / eem_resume */
static int b6eem_suspend(struct device *dev)
{
	struct b6eem *e = dev_get_drvdata(dev);
	int i;

	mutex_lock(&e->lock);
	if (e->state == ST_RUN) {
		b6eem_stop_locked(e);
		for (i = DET_L; i <= DET_2L; i++) {
			memcpy(e->det[i].volt, e->det[i].volt_init2, NR_OPP);
			e->det[i].inv = true;
			b6eem_set_volt(e, &e->det[i]);
		}
	}
	e->suspended = true;
	mutex_unlock(&e->lock);
	return 0;
}

static int b6eem_resume(struct device *dev)
{
	struct b6eem *e = dev_get_drvdata(dev);
	bool run;

	mutex_lock(&e->lock);
	e->suspended = false;
	run = e->state == ST_RUN;
	mutex_unlock(&e->lock);
	if (run && b6eem_init02(e)) {
		/* the INIT02 table of before the sleep stays in use; tracking is off until the next boot */
		dev_warn(dev, "no INIT02 after the sleep: fixed table\n");
	}
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(b6eem_pm_ops, b6eem_suspend, b6eem_resume);

static const struct of_device_id b6eem_of_match[] = {
	{ .compatible = "b6,mt6765-eem" },
	{ }
};

static struct platform_driver b6eem_driver = {
	.probe = b6eem_probe,
	.remove = b6eem_remove,
	.driver = {
		.name = "b6-eem",
		.of_match_table = b6eem_of_match,
		.pm = pm_sleep_ptr(&b6eem_pm_ops),
	},
};
/* after b6-cpufreq (same directory, linked later) */
module_platform_driver(b6eem_driver);

MODULE_DESCRIPTION("Bigme B6 (MT6765) CPU voltage tracking (EEM)");
MODULE_LICENSE("GPL");
