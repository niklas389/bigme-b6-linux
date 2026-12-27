// SPDX-License-Identifier: GPL-2.0-only
/*
 * b6-epd-pmic: TPS65185 e-ink power for the Bigme B6, mirroring the stock driver byte for byte
 * (docs/m4-display-safety.md "Rails-on review", design A; docs/eink-driver.md power trace).
 *
 * DT: compatible "bigme,b6-tps65185", reg 0x68 on the display I2C bus,
 *     wakeup-gpios (GPIO45), vcom-ctrl-gpios (GPIO43), pwrup-gpios (GPIO19), all active high.
 *
 * Always built (CONFIG_B6_EPD_PMIC):
 *   probe: WAKEUP high (as LK leaves it), VCOM_CTRL low and PWRUP low (stock idle), REVID must be 0x66;
 *          registers logged; if the rails are found on, they are switched off. No other register write.
 *   sysfs (read only): registers, temperature (starts one ADC conversion: TMST1 bit 7, as stock every 10 s),
 *          power_state.
 *   panic / reboot notifiers and .shutdown: GPIO only (no I2C, safe in panic context): VCOM_CTRL low,
 *          PWRUP low, WAKEUP low (SLEEP: the chip sequences every rail down).
 *   system sleep as stock (papyrus_pm_sleep / papyrus_pm_resume, disassembled): VCOM_CTRL low, WAKEUP low = the
 *          chip's SLEEP state instead of STANDBY (its V3P3 switch opens, the registers fall back to their reset
 *          values); WAKEUP high again at the resume. GPIO only. Nothing is restored: every power on writes all
 *          registers. Refused (-EBUSY) while the rails are on. Parameter sleep_in_suspend=0 keeps STANDBY
 *          (comparison measurements of the sleep current).
 *   VCOM belongs to the single panel and is never built in: sysfs "vcom" takes the text of this reader's own
 *          partition `vcom` (mV, written by the init in the same boot image) and accepts it only when it is
 *          plausible and equal to what the boot loader left in VCOM1/VCOM2 (read at probe). Without it
 *          b6_epd_ready() fails and no power on happens. Any other value is refused: user space cannot choose one.
 * In-kernel interface (one power owner at a time):
 *   b6_epd_temperature() always; b6_epd_power_on(window ms, &temp) / b6_epd_power_off() / b6_epd_status() only with
 *   CONFIG_B6_EPD_PMIC_POWER (the e-ink engine, mtk_eink.c, calls them).
 *   E4: b6_epd_power_extend(window ms <= 2000): the engine chains a queued update without a power cycle; only
 *   while the rails are on (not tripped), PG still good (read over I2C), and the time since the power on plus the
 *   new window stays within ON_MAX_MS; then the window timer restarts from now. Else -EIO: the caller powers off.
 * Only with CONFIG_B6_EPD_PMIC_POWER and without the e-ink engine (test tools b6empty/b6du/b6play):
 *   /dev/b6-epd-pmic, ioctl ON(window ms <= 2000) / OFF / STATUS; one opener; closing the file powers off.
 *   ON: temperature 0..50 C; VADJ/UPSEQ0/UPSEQ1/DWNSEQ0/DWNSEQ1/VCOM1/VCOM2 written with the stock values and
 *       read back (VCOM2 never with PROG); window timer armed; ENABLE = 0xaf; PG over I2C every 2 ms until
 *       (PG & 0x5a) == 0x5a, max 100 polls; 2.5 ms; VCOM_CTRL high. Any failure: off at once.
 *   OFF: VCOM_CTRL low, ENABLE = 0x6f (STANDBY); on an I2C error WAKEUP low.
 *   Window timer (hrtimer, hard IRQ context): GPIO only: VCOM_CTRL low, PWRUP low, WAKEUP low.
 *   Minimum off time OFF_MIN_MS between any power off (or trip) and the next ON: the power-down must be
 *       complete, or PG can still show the old rails (SLVSAQ8G 8.3.1: an ACTIVE during power-down finishes the
 *       strobes first, then powers up; stock DWNSEQ1 0xe0 = 3 + 6 + 24 + 48 ms strobes, then 100 ms discharge).
 */
#include <linux/b6-eink.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/hrtimer.h>
#include <linux/i2c.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/panic_notifier.h>
#include <linux/reboot.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define REG_TMST_VALUE	0x00
#define REG_ENABLE	0x01
#define REG_VADJ	0x02
#define REG_VCOM1	0x03
#define REG_VCOM2	0x04
#define REG_INT1	0x07
#define REG_INT2	0x08
#define REG_UPSEQ0	0x09
#define REG_UPSEQ1	0x0a
#define REG_DWNSEQ0	0x0b
#define REG_DWNSEQ1	0x0c
#define REG_TMST1	0x0d
#define REG_PG		0x0f
#define REG_REVID	0x10
#define NREGS		0x11

#define REVID_B6	0x66
#define ENABLE_ACTIVE	0x80
#define ENABLE_ON	0xaf	/* stock power on: ACTIVE, V3P3, VDDH, VPOS, VEE, VNEG */
#define ENABLE_OFF	0x6f	/* stock power off: STANDBY, V3P3, VDDH, VPOS, VEE, VNEG */
#define PG_MASK		0x5a
#define PG_POLLS	100
#define INT1_FAULTS	0x64	/* TSD, HOT, UVLO */
#define INT2_FAULTS	0xfe	/* VB_UV, VDDH_UV, VN_UV, VPOS_UV, VEE_UV, VCOMF, VN_OC (not EOC) */
#define OFF_MIN_MS	200	/* power-down strobes 81 ms + discharge 100 ms (stock DWNSEQ1), + margin */
#define TMST1_READ	0x80
#define TMST1_CONV_END	0x20
#define VCOM2_PROG	0x40
#define WINDOW_MAX_MS	2000
#define ON_MAX_MS	10000	/* E4: longest rails-on time of one power on, chained windows included */
#define TEMP_MIN	0
#define TEMP_MAX	50

#define VCOM_STEP_MV	10
#define VCOM_MIN_MV	500	/* plausible range of a panel's VCOM (negative); the chip can do 0..5110 */
#define VCOM_MAX_MV	4500

/* stock power-on register set, in the stock order; the last two = this reader's VCOM (power_reg) */
static const u8 stock_regs[][2] = {
	{ REG_VADJ, 0x03 }, { REG_UPSEQ0, 0xe1 }, { REG_UPSEQ1, 0x00 }, { REG_DWNSEQ0, 0x1e },
	{ REG_DWNSEQ1, 0x00 }, { REG_VCOM1, 0 }, { REG_VCOM2, 0 },
};

struct b6epd {
	struct i2c_client *client;
	struct gpio_desc *wakeup, *vcom, *pwrup;
	struct mutex lock;		/* I2C sequences, state */
	bool on;
	int boot_vcom;			/* VCOM steps the boot loader left in the registers, < 0 = read error */
	int vcom_steps;			/* confirmed VCOM (-10 mV each), 0 = unknown: no power on */
	bool slept;			/* the suspend put the chip to SLEEP: the resume wakes it */
	atomic_t tripped;		/* window timer or notifier dropped the rails */
	struct notifier_block panic_nb, reboot_nb;
#ifdef CONFIG_B6_EPD_PMIC_POWER
	struct hrtimer window;
	struct work_struct trip_work;
	struct miscdevice misc;
	struct file *owner;
	unsigned int last_pg_polls;
	u32 last_rails;			/* rails_check: bit 0 fault, bits 8.. PG, 16.. INT1, 24.. INT2 */
	ktime_t off_at;			/* last power off or trip */
	ktime_t on_at;			/* last power on (E4 on-time cap) */
#endif
};

/* the ioctl interface only where no kernel engine owns the power */
#define B6EPD_UAPI	(IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER) && !IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK))

static struct b6epd *the_epd;		/* one panel */

static int rd(struct b6epd *e, u8 reg)
{
	return i2c_smbus_read_byte_data(e->client, reg);
}

static int wr(struct b6epd *e, u8 reg, u8 val)
{
	if (reg == REG_VCOM2 && (val & VCOM2_PROG))
		return -EPERM;		/* never program the VCOM EEPROM */
	return i2c_smbus_write_byte_data(e->client, reg, val);
}

/* GPIO-only rails drop: any context (panic, hard IRQ). WAKEUP low = SLEEP: all rails sequence down. */
static void drop_rails_gpio(struct b6epd *e)
{
	gpiod_set_value(e->vcom, 0);
	gpiod_set_value(e->pwrup, 0);
	gpiod_set_value(e->wakeup, 0);
	atomic_set(&e->tripped, 1);
}

static int read_temp_locked(struct b6epd *e, int *temp)
{
	int v, i;

	if (!gpiod_get_value(e->wakeup))
		return -EAGAIN;
	v = rd(e, REG_TMST1);
	if (v < 0)
		return v;
	v = wr(e, REG_TMST1, v | TMST1_READ);
	if (v < 0)
		return v;
	for (i = 0; i < 20; i++) {
		usleep_range(1000, 1500);
		v = rd(e, REG_TMST1);
		if (v < 0)
			return v;
		if (v & TMST1_CONV_END)
			break;
	}
	if (!(v & TMST1_CONV_END))
		return -ETIMEDOUT;
	v = rd(e, REG_TMST_VALUE);
	if (v < 0)
		return v;
	*temp = (s8)v;
	return 0;
}

#ifdef CONFIG_B6_EPD_PMIC_POWER
/*
 * The rails at the end of a drive (before power off, before a window is extended): power good and the chip's
 * fault flags since the power on (reading clears them; power_on reads them once before the rails go on). A fault
 * shuts the rails down inside the chip while the engine goes on streaming: the rest of the update never reaches
 * the pixels. Read only. Returns power good; the flags are reported (last_rails bit 0, log).
 */
static bool rails_check_locked(struct b6epd *e, const char *when)
{
	int pg, i1, i2;
	bool bad;

	if (!gpiod_get_value(e->wakeup))
		return false;
	pg = rd(e, REG_PG);
	i1 = rd(e, REG_INT1);
	i2 = rd(e, REG_INT2);
	bad = pg < 0 || i1 < 0 || i2 < 0 || (pg & PG_MASK) != PG_MASK || (i1 & INT1_FAULTS) || (i2 & INT2_FAULTS);
	e->last_rails = (bad ? 1 : 0) | (pg & 0xff) << 8 | (i1 & 0xff) << 16 | (u32)(i2 & 0xff) << 24;
	if (bad)
		dev_warn(&e->client->dev, "rails fault %s, %lld ms after power on: PG 0x%02x INT1 0x%02x INT2 0x%02x\n",
			 when, ktime_ms_delta(ktime_get(), e->on_at), pg, i1, i2);
	return pg >= 0 && (pg & PG_MASK) == PG_MASK;
}

static void off_locked(struct b6epd *e)
{
	hrtimer_cancel(&e->window);
	if (e->on && !atomic_read(&e->tripped))
		rails_check_locked(e, "at power off");
	gpiod_set_value(e->vcom, 0);
	if (!gpiod_get_value(e->wakeup) || wr(e, REG_ENABLE, ENABLE_OFF) < 0)
		gpiod_set_value(e->wakeup, 0);	/* I2C failed (or chip asleep): SLEEP drops every rail */
	e->on = false;
	e->off_at = ktime_get();
}

static enum hrtimer_restart window_expired(struct hrtimer *t)
{
	struct b6epd *e = container_of(t, struct b6epd, window);

	drop_rails_gpio(e);
	e->off_at = ktime_get();
	schedule_work(&e->trip_work);
	return HRTIMER_NORESTART;
}

static void trip_work_fn(struct work_struct *w)
{
	struct b6epd *e = container_of(w, struct b6epd, trip_work);

	mutex_lock(&e->lock);
	e->on = false;
	mutex_unlock(&e->lock);
	dev_warn(&e->client->dev, "power window expired: rails dropped (WAKEUP low)\n");
}

/* value of stock_regs entry i: VCOM1 = the low 8 bits of the confirmed VCOM, VCOM2 = bit 8 only (never PROG) */
static u8 power_reg(const struct b6epd *e, int i)
{
	if (stock_regs[i][0] == REG_VCOM1)
		return e->vcom_steps & 0xff;
	if (stock_regs[i][0] == REG_VCOM2)
		return (e->vcom_steps >> 8) & 0x01;
	return stock_regs[i][1];
}

static int power_on(struct b6epd *e, u32 ms, int *temp_out)
{
	int i, v, temp, ret;
	s64 off_ms;

	if (ms < 1 || ms > WINDOW_MAX_MS)
		return -EINVAL;
	mutex_lock(&e->lock);
	if (e->on) {
		ret = -EBUSY;
		goto out;
	}
	if (!e->vcom_steps) {
		dev_err_ratelimited(&e->client->dev, "VCOM not confirmed: rails stay off\n");
		ret = -ENODATA;
		goto out;
	}
	off_ms = ktime_ms_delta(ktime_get(), e->off_at);
	if (off_ms >= 0 && off_ms < OFF_MIN_MS)	/* the previous power-down is still running */
		msleep(OFF_MIN_MS - off_ms);
	if (!gpiod_get_value(e->wakeup)) {	/* after a trip: wake the chip, registers are at reset values */
		gpiod_set_value(e->wakeup, 1);
		usleep_range(3000, 4000);
	}
	atomic_set(&e->tripped, 0);
	v = rd(e, REG_REVID);
	if (v != REVID_B6) {
		ret = v < 0 ? v : -ENODEV;
		goto fail;
	}
	ret = read_temp_locked(e, &temp);
	if (ret)
		goto fail;
	if (temp_out)
		*temp_out = temp;
	if (temp < TEMP_MIN || temp > TEMP_MAX) {
		dev_err(&e->client->dev, "temperature %d C outside %d..%d\n", temp, TEMP_MIN, TEMP_MAX);
		ret = -ERANGE;
		goto fail;
	}
	for (i = 0; i < ARRAY_SIZE(stock_regs); i++) {
		u8 want = power_reg(e, i);

		ret = wr(e, stock_regs[i][0], want);
		if (ret)
			goto fail;
		v = rd(e, stock_regs[i][0]);
		if (v != want) {
			dev_err(&e->client->dev, "reg 0x%02x = 0x%02x, wrote 0x%02x\n",
				stock_regs[i][0], v, want);
			ret = v < 0 ? v : -EIO;
			goto fail;
		}
	}
	rd(e, REG_INT1);			/* old flags: rails_check reports this power on only */
	rd(e, REG_INT2);
	/* window first: from here on the rails drop on time even if this thread stalls */
	e->on = true;
	e->on_at = ktime_get();
	hrtimer_start(&e->window, ms_to_ktime(ms), HRTIMER_MODE_REL_HARD);
	ret = wr(e, REG_ENABLE, ENABLE_ON);
	if (ret)
		goto fail;
	for (i = 1; i <= PG_POLLS; i++) {
		usleep_range(2000, 2100);
		v = rd(e, REG_PG);
		if (v >= 0 && (v & PG_MASK) == PG_MASK)
			break;
	}
	e->last_pg_polls = i;
	if (i > PG_POLLS || atomic_read(&e->tripped)) {
		dev_err(&e->client->dev, "no power good (PG 0x%02x)\n", v);
		ret = -ETIMEDOUT;
		goto fail;
	}
	usleep_range(2500, 3000);
	gpiod_set_value(e->vcom, 1);
	dev_info(&e->client->dev, "rails on: PG after %u polls, %d C, window %u ms\n", i, temp, ms);
	ret = 0;
	goto out;
fail:
	off_locked(e);
	dev_err(&e->client->dev, "power on failed (%d): rails off\n", ret);
out:
	mutex_unlock(&e->lock);
	return ret;
}

/* E4: rails stay on for a chained update: new window of ms from now; -EIO when not safe (caller powers off) */
static int extend(struct b6epd *e, u32 ms)
{
	int ret = -EIO;

	if (ms < 1 || ms > WINDOW_MAX_MS)
		return -EINVAL;
	mutex_lock(&e->lock);
	if (!e->on || atomic_read(&e->tripped))
		goto out;
	if (ktime_ms_delta(ktime_get(), e->on_at) + ms > ON_MAX_MS)
		goto out;
	if (!rails_check_locked(e, "before a chained update"))
		goto out;
	hrtimer_cancel(&e->window);
	if (atomic_read(&e->tripped))		/* expired meanwhile: the rails are already dropping */
		goto out;
	hrtimer_start(&e->window, ms_to_ktime(ms), HRTIMER_MODE_REL_HARD);
	ret = 0;
out:
	mutex_unlock(&e->lock);
	return ret;
}

static void power_off(struct b6epd *e)
{
	mutex_lock(&e->lock);
	if (e->on || atomic_read(&e->tripped))
		off_locked(e);
	mutex_unlock(&e->lock);
}

/* in-kernel power interface (e-ink engine) */
/* rails on for at most window_ms; *temp = the temperature this power on read (checked 0..50 C) */
int b6_epd_power_on(u32 window_ms, int *temp)
{
	struct b6epd *e = READ_ONCE(the_epd);

	return e ? power_on(e, window_ms, temp) : -ENODEV;
}
EXPORT_SYMBOL_GPL(b6_epd_power_on);

void b6_epd_power_off(void)
{
	struct b6epd *e = READ_ONCE(the_epd);

	if (e)
		power_off(e);
}
EXPORT_SYMBOL_GPL(b6_epd_power_off);

int b6_epd_power_extend(u32 window_ms)
{
	struct b6epd *e = READ_ONCE(the_epd);

	return e ? extend(e, window_ms) : -ENODEV;
}
EXPORT_SYMBOL_GPL(b6_epd_power_extend);

/* bit 0 on, bit 1 tripped (window or notifier dropped the rails), bits 8.. PG polls of the last power on */
u32 b6_epd_status(void)
{
	struct b6epd *e = READ_ONCE(the_epd);

	return e ? (e->on ? 1 : 0) | (atomic_read(&e->tripped) ? 2 : 0) | (e->last_pg_polls << 8) : 0;
}
EXPORT_SYMBOL_GPL(b6_epd_status);

/* the rails at the last power off or extend: bit 0 fault (the drive before it was not complete), bits 8.. PG,
 * 16.. INT1, 24.. INT2 */
u32 b6_epd_rails(void)
{
	struct b6epd *e = READ_ONCE(the_epd);

	return e ? READ_ONCE(e->last_rails) : 0;
}
EXPORT_SYMBOL_GPL(b6_epd_rails);

#if B6EPD_UAPI
#define B6EPD_IOC_ON		_IOW('E', 1, __u32)
#define B6EPD_IOC_OFF		_IO('E', 2)
#define B6EPD_IOC_STATUS	_IOR('E', 3, __u32)

static int b6epd_open(struct inode *inode, struct file *f)
{
	struct b6epd *e = the_epd;
	int ret = 0;

	mutex_lock(&e->lock);
	if (e->owner)
		ret = -EBUSY;
	else
		e->owner = f;
	mutex_unlock(&e->lock);
	return ret;
}

static int b6epd_release(struct inode *inode, struct file *f)
{
	struct b6epd *e = the_epd;

	power_off(e);
	mutex_lock(&e->lock);
	e->owner = NULL;
	mutex_unlock(&e->lock);
	return 0;
}

static long b6epd_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct b6epd *e = the_epd;
	u32 v;

	switch (cmd) {
	case B6EPD_IOC_ON:
		if (get_user(v, (u32 __user *)arg))
			return -EFAULT;
		return power_on(e, v, NULL);
	case B6EPD_IOC_OFF:
		power_off(e);
		return 0;
	case B6EPD_IOC_STATUS:
		v = (e->on ? 1 : 0) | (atomic_read(&e->tripped) ? 2 : 0) | (e->last_pg_polls << 8);
		return put_user(v, (u32 __user *)arg);
	}
	return -ENOTTY;
}

static const struct file_operations b6epd_fops = {
	.owner = THIS_MODULE,
	.open = b6epd_open,
	.release = b6epd_release,
	.unlocked_ioctl = b6epd_ioctl,
};
#endif /* B6EPD_UAPI */
#endif /* CONFIG_B6_EPD_PMIC_POWER */

/* 0 when this reader's VCOM is confirmed (sysfs vcom), else no update may be driven; any build */
int b6_epd_ready(void)
{
	struct b6epd *e = READ_ONCE(the_epd);

	if (!e)
		return -ENODEV;
	return READ_ONCE(e->vcom_steps) ? 0 : -ENODATA;
}
EXPORT_SYMBOL_GPL(b6_epd_ready);

/* panel temperature (TPS65185 NTC, one conversion), deg C; any build */
int b6_epd_temperature(int *temp)
{
	struct b6epd *e = READ_ONCE(the_epd);
	int ret;

	if (!e)
		return -ENODEV;
	mutex_lock(&e->lock);
	ret = read_temp_locked(e, temp);
	mutex_unlock(&e->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(b6_epd_temperature);

static int b6epd_panic(struct notifier_block *nb, unsigned long ev, void *p)
{
	struct b6epd *e = container_of(nb, struct b6epd, panic_nb);

	drop_rails_gpio(e);
	pr_emerg("b6-epd-pmic: panic: VCOM_CTRL %d PWRUP %d WAKEUP %d (all must be 0)\n",
		 gpiod_get_value(e->vcom), gpiod_get_value(e->pwrup), gpiod_get_value(e->wakeup));
	return NOTIFY_DONE;
}

static int b6epd_reboot(struct notifier_block *nb, unsigned long ev, void *p)
{
	struct b6epd *e = container_of(nb, struct b6epd, reboot_nb);

	drop_rails_gpio(e);
	pr_info("b6-epd-pmic: reboot: VCOM_CTRL %d PWRUP %d WAKEUP %d\n",
		gpiod_get_value(e->vcom), gpiod_get_value(e->pwrup), gpiod_get_value(e->wakeup));
	return NOTIFY_DONE;
}

static ssize_t registers_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct b6epd *e = dev_get_drvdata(dev);
	int r, v, n = 0;

	mutex_lock(&e->lock);
	for (r = 0; r < NREGS; r++) {
		v = gpiod_get_value(e->wakeup) ? rd(e, r) : -EAGAIN;
		n += sysfs_emit_at(buf, n, v < 0 ? "%02x: error %d\n" : "%02x: %02x\n", r, v);
	}
	mutex_unlock(&e->lock);
	return n;
}
static DEVICE_ATTR_RO(registers);

static ssize_t temperature_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct b6epd *e = dev_get_drvdata(dev);
	int t, ret;

	mutex_lock(&e->lock);
	ret = read_temp_locked(e, &t);
	mutex_unlock(&e->lock);
	return ret ? ret : sysfs_emit(buf, "%d\n", t);
}
static DEVICE_ATTR_RO(temperature);

static ssize_t power_state_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct b6epd *e = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%s%s wakeup %d vcom_ctrl %d pwrup %d\n", e->on ? "on" : "off",
			  atomic_read(&e->tripped) ? " tripped" : "", gpiod_get_value(e->wakeup),
			  gpiod_get_value(e->vcom), gpiod_get_value(e->pwrup));
}
static DEVICE_ATTR_RO(power_state);

static ssize_t vcom_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct b6epd *e = dev_get_drvdata(dev);
	int s = READ_ONCE(e->vcom_steps);

	return s ? sysfs_emit(buf, "%d\n", -s * VCOM_STEP_MV) : sysfs_emit(buf, "unknown\n");
}

/* the value of the partition `vcom` in mV; no register write here: power_on writes and verifies it */
static ssize_t vcom_store(struct device *dev, struct device_attribute *a, const char *buf, size_t len)
{
	struct b6epd *e = dev_get_drvdata(dev);
	int mv, ret;

	ret = kstrtoint(buf, 10, &mv);
	if (ret)
		return ret;
	if (mv > -VCOM_MIN_MV || mv < -VCOM_MAX_MV) {
		dev_err(dev, "VCOM %d mV not plausible: no display\n", mv);
		return -ERANGE;
	}
	mutex_lock(&e->lock);
	if (e->boot_vcom != -mv / VCOM_STEP_MV) {
		dev_err(dev, "VCOM: partition %d mV, boot loader %d mV: no display\n", mv,
			e->boot_vcom < 0 ? 0 : -e->boot_vcom * VCOM_STEP_MV);
		ret = -EINVAL;
	} else {
		WRITE_ONCE(e->vcom_steps, e->boot_vcom);
	}
	mutex_unlock(&e->lock);
	if (ret)
		return ret;
	dev_info(dev, "VCOM confirmed (partition = boot loader)\n");
	return len;
}
static DEVICE_ATTR_RW(vcom);

static struct attribute *b6epd_attrs[] = {
	&dev_attr_registers.attr, &dev_attr_temperature.attr, &dev_attr_power_state.attr, &dev_attr_vcom.attr, NULL,
};
ATTRIBUTE_GROUPS(b6epd);

static int b6epd_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct b6epd *e;
	int v, en, pg, r;

	if (the_epd)
		return -EBUSY;
	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return -ENODEV;
	e = devm_kzalloc(dev, sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->client = client;
	mutex_init(&e->lock);
	e->wakeup = devm_gpiod_get(dev, "wakeup", GPIOD_OUT_HIGH);
	if (IS_ERR(e->wakeup))
		return dev_err_probe(dev, PTR_ERR(e->wakeup), "wakeup gpio\n");
	e->vcom = devm_gpiod_get(dev, "vcom-ctrl", GPIOD_OUT_LOW);
	if (IS_ERR(e->vcom))
		return dev_err_probe(dev, PTR_ERR(e->vcom), "vcom-ctrl gpio\n");
	e->pwrup = devm_gpiod_get(dev, "pwrup", GPIOD_OUT_LOW);
	if (IS_ERR(e->pwrup))
		return dev_err_probe(dev, PTR_ERR(e->pwrup), "pwrup gpio\n");
	usleep_range(3000, 4000);	/* WAKEUP rising edge to I2C ready: 1.8 ms */

	v = rd(e, REG_REVID);
	if (v != REVID_B6) {
		dev_err(dev, "REVID %d (want 0x%02x): not the B6 TPS65185, nothing done\n", v, REVID_B6);
		return -ENODEV;
	}
	en = rd(e, REG_ENABLE);
	pg = rd(e, REG_PG);
	if (en < 0 || pg < 0)
		return -EIO;
	if ((en & ENABLE_ACTIVE) || (pg & PG_MASK)) {
		/* LK always leaves STANDBY (F1/F2); anything else: off now */
		dev_warn(dev, "rails found on (ENABLE 0x%02x PG 0x%02x): switching off\n", en, pg);
		if (wr(e, REG_ENABLE, ENABLE_OFF) < 0)
			gpiod_set_value(e->wakeup, 0);
	}
	for (r = 0; r < NREGS; r++) {
		v = rd(e, r);
		dev_info(dev, "reg %02x = %02x\n", r, v);
	}
	/* the boot loader writes VCOM from the partition at every boot; nothing of ours has touched it yet */
	v = rd(e, REG_VCOM1);
	r = rd(e, REG_VCOM2);
	e->boot_vcom = v < 0 || r < 0 ? -EIO : v | (r & 0x01) << 8;
	i2c_set_clientdata(client, e);

	e->panic_nb.notifier_call = b6epd_panic;
	e->panic_nb.priority = INT_MAX;		/* before anything else that might hang */
	atomic_notifier_chain_register(&panic_notifier_list, &e->panic_nb);
	e->reboot_nb.notifier_call = b6epd_reboot;
	e->reboot_nb.priority = INT_MAX;
	register_reboot_notifier(&e->reboot_nb);
#ifdef CONFIG_B6_EPD_PMIC_POWER
	hrtimer_setup(&e->window, window_expired, CLOCK_MONOTONIC, HRTIMER_MODE_REL_HARD);
	INIT_WORK(&e->trip_work, trip_work_fn);
#endif
	the_epd = e;		/* published after the window timer exists: the in-kernel API may be called now */
#if B6EPD_UAPI
	e->misc.minor = MISC_DYNAMIC_MINOR;
	e->misc.name = "b6-epd-pmic";
	e->misc.fops = &b6epd_fops;
	v = misc_register(&e->misc);
	if (v)
		dev_err(dev, "misc_register: %d (no power interface)\n", v);
	dev_info(dev, "TPS65185 REVID 0x66, rails off; power interface /dev/b6-epd-pmic\n");
#elif IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	dev_info(dev, "TPS65185 REVID 0x66, rails off; power interface for the e-ink engine (in kernel)\n");
#else
	dev_info(dev, "TPS65185 REVID 0x66, rails off; no power interface (read only build)\n");
#endif
	return 0;
}

static void b6epd_remove(struct i2c_client *client)
{
	struct b6epd *e = i2c_get_clientdata(client);

#if B6EPD_UAPI
	misc_deregister(&e->misc);
#endif
#ifdef CONFIG_B6_EPD_PMIC_POWER
	power_off(e);
	cancel_work_sync(&e->trip_work);
#endif
	unregister_reboot_notifier(&e->reboot_nb);
	atomic_notifier_chain_unregister(&panic_notifier_list, &e->panic_nb);
	the_epd = NULL;
}

static void b6epd_shutdown(struct i2c_client *client)
{
	struct b6epd *e = i2c_get_clientdata(client);

	if (e)
		drop_rails_gpio(e);
}

static bool sleep_in_suspend = true;
module_param(sleep_in_suspend, bool, 0644);
MODULE_PARM_DESC(sleep_in_suspend, "TPS65185 SLEEP (WAKEUP low) during system sleep, as stock; 0 = STANDBY");

static int b6epd_suspend(struct device *dev)
{
	struct b6epd *e = dev_get_drvdata(dev);
	int ret = 0;

	mutex_lock(&e->lock);
	if (e->on) {
		ret = -EBUSY;		/* an update is being driven: no sleep with the rails on */
	} else if (sleep_in_suspend && gpiod_get_value(e->wakeup)) {
#ifdef CONFIG_B6_EPD_PMIC_POWER
		s64 off_ms = ktime_ms_delta(ktime_get(), e->off_at);

		if (off_ms >= 0 && off_ms < OFF_MIN_MS)	/* let the power-down finish in STANDBY */
			msleep(OFF_MIN_MS - off_ms);
#endif
		gpiod_set_value(e->vcom, 0);
		gpiod_set_value(e->wakeup, 0);
		e->slept = true;
	}
	mutex_unlock(&e->lock);
	return ret;
}

static int b6epd_resume(struct device *dev)
{
	struct b6epd *e = dev_get_drvdata(dev);

	mutex_lock(&e->lock);
	if (e->slept) {
		e->slept = false;
		gpiod_set_value(e->wakeup, 1);
		usleep_range(3000, 4000);	/* WAKEUP rising edge to I2C ready: 1.8 ms */
	}
	mutex_unlock(&e->lock);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(b6epd_pm_ops, b6epd_suspend, b6epd_resume);

static const struct of_device_id b6epd_of_match[] = {
	{ .compatible = "bigme,b6-tps65185" },
	{ }
};
MODULE_DEVICE_TABLE(of, b6epd_of_match);

static struct i2c_driver b6epd_driver = {
	.driver = {
		.name = "b6-epd-pmic",
		.of_match_table = b6epd_of_match,
		.dev_groups = b6epd_groups,
		.pm = pm_sleep_ptr(&b6epd_pm_ops),
	},
	.probe = b6epd_probe,
	.remove = b6epd_remove,
	.shutdown = b6epd_shutdown,
};
module_i2c_driver(b6epd_driver);

MODULE_DESCRIPTION("Bigme B6 e-ink power (TPS65185), stock sequence");
MODULE_LICENSE("GPL");
