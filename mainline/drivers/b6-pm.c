// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 (MT6765) power management bring-up: the MediaTek SPM/MCDI calls of the stock kernel into the ATF
 * (docs/power-mainline.md). Step P1: debugfs b6pm/spm
 *   read             SPM firmware status (SiP SPM_FIRMWARE_STATUS, read-only in the stock kernel:
 *                    spm_load_firmware_status, drivers/misc/mediatek/base/power/spm/mt6765/mtk_spm_utils.c)
 *   write "spmfw N"  SiP SPM_ARGS(SPM_ARGS_SPMFW_IDX, N): the SPM firmware variant, as the stock
 *                    spm_module_init (mtk_spm.c) does once at boot; V1 logs index 1 (LPDDR4X 3200)
 * Only these two SiP calls (allowlist); nothing else reaches the secure monitor from here.
 * Step P2: debugfs b6pm/clkoff: write a clock name from b6pm_clk_allow[] to switch it off in hardware (enable +
 * disable through the clock framework: with clk_ignore_unused LK's PLLs stay on although nothing uses them);
 * read lists the allowed clocks and their state. For measuring each clock's share of the base consumption.
 * Step P3: debugfs b6pm/mcdi: the SSPM's MCDI firmware (LK starts it) and the kernel share mailbox 3 (0x10480000,
 * 4-byte SRAM slots, no IRQ; stock mcdi/mt6765/mtk_mcdi_reg.h). read: slots 0-17; write "ready": slot 7
 * AVAIL_CPU_MASK = online CPUs and slot 17 AP_READY = 1 (stock: mcdi_governor_init, and the governor 10 s after
 * boot); afterwards CPU hotplug updates slot 7 (stock mcdi_hotplug_cb_init). No other slot is written.
 * Step P4: debugfs b6pm/dvfsrc: the stock dvfsrc driver's ATF calls (SiP 0xC2000506 VCOREFS_CONTROL; stock Image,
 * mtk_dvfsrc_probe + mtk_dvfsrc_up_probe, no source: docs/power-mainline.md). read: sub-commands 2 (opp type) and
 * 3 (fw type = the SPMFW index set by spm "spmfw N"), both queries (a0 status, a1 value), and DVFSRC registers; write "start" (once): 3, INIT 0 (args 0 0: the stock DT has no
 * dvfsrc,mode / dvfsrc_vmode), the stock register init table for the fw type, 2, 3, 1 ("vcore_dvfs kick": starts
 * the SPM firmware). Sub-commands 4+ (OPP tables, debug, screen state) are not sent.
 * Step P5 (always active): CPU hotplug power-down. PSCI CPU_OFF on this ATF only parks the core; the stock kernel
 * then powers it down from a surviving CPU (stock Image cpuhp_cpu_dead -> cpu_hotplug_cb_notifier, CPU_DEAD):
 * SiP POWER_DOWN_CORE (cpu), and POWER_DOWN_CLUSTER (cpu / 4) when no CPU of that cluster is online. Without it
 * the next CPU_ON powers an already powered core that never resets: "CPU7: failed to come online" (ATF log
 * work/device/atf-log-ml106.bin vs atf-log-v1b.bin: V1 logs "mt_core_ops: cpu=7, state=0" from another core).
 * Step P6: cluster off. A CPU PM notifier counts the idle (powered-down) cores per cluster; when the last online
 * core of a cluster enters, it writes mailbox slot 0/1 CLUSTER_x_CAN_POWER_OFF = 1 (stock mcdi governor
 * cluster_off_check -> mcdi_notify_cluster_off). Only after "ready", and not while a core of that cluster is being
 * brought up (hotplug, resume). The cluster state itself is the stock DT
 * "mcdi-cluster" PSCI state (0x1010001), coordinated by the ATF.
 * Step P7: SPM system suspend, as "deep" in /sys/power/mem_sleep (replaces PSCI SYSTEM_SUSPEND, which the stock
 * kernel never uses; s2idle stays the default through mem_sleep_default=s2idle). Stock spm_go_to_sleep
 * (mtk_spm_suspend.c), traced on V1 with kmod/b6spmtrace (work/device/spmtrace-v1.txt, 2026-12-12):
 *   SiP SPM_GET_PWR_CTRL_ARGS(SUSPEND, WAKE_SRC) (query only; V1 0xe87ddef), SiP SPM_ARGS(PCM_WDT, 1, 30),
 *   watchdog stopped, GIC: every SPI masked but the wake lines (stock: SPM SPI 181; here: EINT SPI 171 and the
 *   GIC lines of wakeup interrupts, not the SPM interrupt: see b6pm_gic_mask), SSPM IPI SPM_SUSPEND (mailbox 1 0x10460000, slots 2-9, IRQ bit 1: cmd 0,
 *   sched_clock ns lo/hi, system counter lo/hi, spm_opt 0; ack in slot 2), SiP SPM_SUSPEND_ARGS(pcm flags
 *   0x80098, flags1 0, PCM timer, resource usage 0), PSCI CPU_SUSPEND 0x01010005 (DT state "suspend", via
 *   cpu_suspend), then after the wake: SPM wake status registers, IPI SPM_RESUME (cmd 1), GIC and watchdog back,
 *   SPM_ARGS(PCM_WDT, 0, 0).
 *   The PCM watchdog resets through TOPRGU if the SPM firmware does not wake within PCM timer + 30 s.
 * debugfs b6pm/suspend: read = settings, counters, wake status of the last sleep; write "timer SEC" (PCM timer
 * wake, 0 = off, default 5400 as V1's ~5401), "wdt keep|stop" (keep = TOPRGU watchdog switched on for the
 * sleep with the timeout user space set: 31 s from the init, 16 s once systemd has it. Only for sleeps shorter
 * than that: the watchdog then resets out of the sleep, and on 2026-12-19 the B6 did not boot again by itself
 * after such a reset), "gic stock|off" (off = no SPI masking, for comparison).
 * CIRQ (edge interrupts while the GIC sleeps) is not used yet: the wake lines EINT and SPM are level.
 * I2C2 (11009100, shared with the camera CCU) runs in multi-channel DMA mode, a secure register the sleep resets:
 * after the wake SiP I2C_SEC_WRITE(2, V2_OFFSET_MULTI_DMA 0xf8c, I2C_SHADOW_REG_MODE 2) with the I2C and AP DMA
 * clocks on, as the stock mt_i2c_resume_noirq (i2c-mtk.c). Without it every transfer on that bus times out
 * (#133: frontlight lm3630a -ETIMEDOUT after the first SPM sleep, also after a re-probe).
 * Pin parking (stock Bigme hook mt_i2c_pll_suspend/resume, "super standby"): the I2C0/I2C1 pins 81-84 (SDA1, SDA0,
 * SCL0, SCL1) are switched to GPIO output low for the sleep and restored after the wake (MODE 0x3a0 bits 4-19,
 * DIR 0x20 / DOUT 0x120 bits 17-20 of GPIO 0x10005000). I2C1 carries the TPS65185: its rails are off in suspend
 * (b6-epd-pmic), as on stock. debugfs "pins park|keep" (default park).
 * Test switch "low N|none" (sleep-current search, docs/power-mainline.md): an output that is high is driven low for
 * the sleep and set high again after the wake; only GPIO20 (frontlight LM3630A enable: the chip loses its registers,
 * probe it again afterwards), GPIO72 (supply switch of the touch controller and the ICN6211; both drivers set
 * their chips up again after a power cycle) and the outputs LK leaves high without a user (28, 87, 172, 174;
 * function unknown). "spi5 park|keep": pins 97, 98, 101, 102 (SPI5 function mode from LK, no user) as GPIO output
 * low for the sleep. Never the EPD PMIC's pins. The read also shows GPIO DIR/DOUT/DIN as
 * they were during the last sleep.
 * SMC IDs: MediaTek mtk_secure_api.h, SMC64 (0xC2000xxx).
 */
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/cpu.h>
#include <linux/cpu_pm.h>
#include <linux/cpuidle.h>
#include <linux/cpuhotplug.h>
#include <linux/cpumask.h>
#include <linux/io.h>
#include <linux/debugfs.h>
#include <linux/i2c.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/uaccess.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/psci.h>
#include <linux/sched/clock.h>
#include <linux/suspend.h>
#include <asm/suspend.h>
#include <clocksource/arm_arch_timer.h>

#define B6_SIP_SPM_FIRMWARE_STATUS	0xC2000221
#define B6_SIP_SPM_ARGS			0xC200022A
#define B6_SPM_ARGS_SPMFW_IDX		0
#define B6_SPMFW_IDX_MAX		3	/* LP4_2CH_3200, LP4X_2CH_3200, LP3_1CH_1866, LP4_2CH_2400 */

static DEFINE_MUTEX(b6pm_lock);
static struct dentry *b6pm_dir;
static long b6pm_last_idx = -1;
static unsigned long b6pm_last_ret;

static unsigned long b6pm_smc(unsigned long id, unsigned long a1, unsigned long a2, unsigned long a3,
			      struct arm_smccc_res *res)
{
	arm_smccc_smc(id, a1, a2, a3, 0, 0, 0, 0, res);
	return res->a0;
}

static ssize_t b6pm_spm_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	struct arm_smccc_res res;
	char out[160];
	int n;

	mutex_lock(&b6pm_lock);
	b6pm_smc(B6_SIP_SPM_FIRMWARE_STATUS, 0, 0, 0, &res);
	n = scnprintf(out, sizeof(out), "firmware_status %lx (%lx %lx %lx)\nspmfw_idx %ld ret %lx\n",
		      res.a0, res.a1, res.a2, res.a3, b6pm_last_idx, b6pm_last_ret);
	mutex_unlock(&b6pm_lock);
	return simple_read_from_buffer(buf, len, ppos, out, n);
}

static ssize_t b6pm_spm_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	struct arm_smccc_res res;
	char cmd[32];
	unsigned long idx;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	strim(cmd);
	if (strncmp(cmd, "spmfw ", 6) || kstrtoul(cmd + 6, 0, &idx) || idx > B6_SPMFW_IDX_MAX)
		return -EINVAL;

	mutex_lock(&b6pm_lock);
	b6pm_last_ret = b6pm_smc(B6_SIP_SPM_ARGS, B6_SPM_ARGS_SPMFW_IDX, idx, 0, &res);
	b6pm_last_idx = idx;
	mutex_unlock(&b6pm_lock);
	pr_info("b6-pm: SPM_ARGS SPMFW_IDX %lu -> %lx\n", idx, b6pm_last_ret);
	return len;
}

static const struct file_operations b6pm_spm_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_spm_read,
	.write = b6pm_spm_write,
	.llseek = default_llseek,
};

/*
 * PLLs LK leaves running that nothing on the B6's mainline uses (register snapshot 2026-12-10,
 * work/device/power-regs-ml98.txt): MFGPLL 460 MHz (GPU, no GPU driver), MMPLL 457 MHz (the display path
 * runs from MAINPLL/4: mm_sel 273 MHz).
 */
static const char *const b6pm_clk_allow[] = { "mfgpll", "mmpll" };

static ssize_t b6pm_clk_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	char out[160];
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(b6pm_clk_allow); i++) {
		struct clk *c = __clk_lookup(b6pm_clk_allow[i]);

		n += scnprintf(out + n, sizeof(out) - n, "%s %s\n", b6pm_clk_allow[i],
			       !c ? "missing" : __clk_is_enabled(c) ? "on" : "off");
	}
	return simple_read_from_buffer(buf, len, ppos, out, n);
}

static ssize_t b6pm_clk_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	char name[32];
	struct clk *c = NULL;
	int i, ret;

	if (len >= sizeof(name))
		return -EINVAL;
	if (copy_from_user(name, ubuf, len))
		return -EFAULT;
	name[len] = 0;
	strim(name);
	for (i = 0; i < ARRAY_SIZE(b6pm_clk_allow); i++)
		if (!strcmp(name, b6pm_clk_allow[i]))
			c = __clk_lookup(b6pm_clk_allow[i]);
	if (!c)
		return -EINVAL;
	mutex_lock(&b6pm_lock);
	/* the framework only switches a clock off on the transition 1 -> 0 of its own count */
	ret = clk_prepare_enable(c);
	if (!ret)
		clk_disable_unprepare(c);
	mutex_unlock(&b6pm_lock);
	pr_info("b6-pm: %s off (%d), now %s\n", name, ret, __clk_is_enabled(c) ? "on" : "off");
	return ret ? ret : len;
}

static const struct file_operations b6pm_clk_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_clk_read,
	.write = b6pm_clk_write,
	.llseek = default_llseek,
};

#define B6_MCDI_MBOX		0x10480000	/* SSPM mbox3_base (stock DT sspm@10440000) */
#define B6_MCDI_SLOTS		18
#define B6_MCDI_AVAIL_CPU_MASK	7
#define B6_MCDI_AP_READY	17
#define B6_MCDI_CLUSTER0_CAN_POWER_OFF	0	/* + cluster */
#define B6_MCDI_CLUSTERS	2
#define B6_MCDI_CPUS_PER_CLUSTER	4

static void __iomem *b6pm_mbox;
static bool b6pm_mcdi_ready;
static bool b6pm_spm_suspending;	/* P7 begin..end: MCDI is not part of the stock suspend */
static int b6pm_hp_ap = -1, b6pm_hp_bp = -1;

/* only these two slots are ever written */
static void b6pm_mcdi_mask(void)
{
	u32 mask = 0;
	int cpu;

	for_each_online_cpu(cpu)
		if (cpu < 8)
			mask |= BIT(cpu);
	writel(mask, b6pm_mbox + 4 * B6_MCDI_AVAIL_CPU_MASK);
}

static atomic_t b6pm_cl_idle[B6_MCDI_CLUSTERS];
static atomic_t b6pm_cl_notify[B6_MCDI_CLUSTERS];
/*
 * A core of the cluster is being brought up (BP_PREPARE until AP_ONLINE): no cluster-off notification, the
 * other cores' idle would let the MCDI firmware cut the cluster under the booting core (#110 hung there).
 */
static atomic_t b6pm_cl_busy[B6_MCDI_CLUSTERS];
static bool b6pm_cpu_coming[B6_MCDI_CLUSTERS * B6_MCDI_CPUS_PER_CLUSTER];

static void b6pm_hp_done(unsigned int cpu)
{
	if (cpu < ARRAY_SIZE(b6pm_cpu_coming) && b6pm_cpu_coming[cpu]) {
		b6pm_cpu_coming[cpu] = false;
		atomic_dec(&b6pm_cl_busy[cpu / B6_MCDI_CPUS_PER_CLUSTER]);
	}
}

/*
 * cpuidle paused for a CPU bring-up (stock mcdi_cpuhp_notify_enter/leave: MCDI paused, all cores out of deep idle):
 * CPU_ON into a cluster that idle has powered off hangs the new core (#110, #111). Hotplug operations are
 * serialised (cpu_hotplug_lock), one flag is enough. Not during suspend/resume: the PM core pauses cpuidle there.
 */
static bool b6pm_idle_paused;

/* BP_PREPARE startup (before CPU_ON) */
static int b6pm_hp_prepare(unsigned int cpu)
{
	if (!cpuhp_tasks_frozen && !b6pm_idle_paused) {
		cpuidle_pause();
		b6pm_idle_paused = true;
	}
	if (cpu < ARRAY_SIZE(b6pm_cpu_coming) && !b6pm_cpu_coming[cpu]) {
		b6pm_cpu_coming[cpu] = true;
		atomic_inc(&b6pm_cl_busy[cpu / B6_MCDI_CPUS_PER_CLUSTER]);
	}
	return 0;
}

/*
 * AP_ONLINE startup (CPU up) and BP_PREPARE teardown (CPU dead, or rollback of a failed bring-up): as stock
 * mcdi_cpuhp_notify_leave; ends the cluster's bring-up window
 */
static int b6pm_hp_update(unsigned int cpu)
{
	b6pm_hp_done(cpu);
	if (b6pm_idle_paused) {
		b6pm_idle_paused = false;
		cpuidle_resume();
	}
	if (READ_ONCE(b6pm_mcdi_ready))
		b6pm_mcdi_mask();
	return 0;
}


static unsigned int b6pm_cl_online(unsigned int c)
{
	unsigned int i, n = 0;

	for (i = c * B6_MCDI_CPUS_PER_CLUSTER; i < (c + 1) * B6_MCDI_CPUS_PER_CLUSTER; i++)
		if (cpu_online(i))
			n++;
	return n;
}

static int b6pm_cpu_pm(struct notifier_block *nb, unsigned long action, void *data)
{
	unsigned int cpu = smp_processor_id(), c = cpu / B6_MCDI_CPUS_PER_CLUSTER;

	if (c >= B6_MCDI_CLUSTERS)
		return NOTIFY_DONE;
	switch (action) {
	case CPU_PM_ENTER:
		if (atomic_inc_return(&b6pm_cl_idle[c]) >= b6pm_cl_online(c) && READ_ONCE(b6pm_mcdi_ready) &&
		    !atomic_read(&b6pm_cl_busy[c]) && !READ_ONCE(b6pm_spm_suspending)) {
			writel(1, b6pm_mbox + 4 * (B6_MCDI_CLUSTER0_CAN_POWER_OFF + c));
			atomic_inc(&b6pm_cl_notify[c]);
		}
		break;
	case CPU_PM_ENTER_FAILED:
	case CPU_PM_EXIT:
		atomic_dec(&b6pm_cl_idle[c]);
		break;
	}
	return NOTIFY_OK;
}

static struct notifier_block b6pm_cpu_pm_nb = { .notifier_call = b6pm_cpu_pm };

static int b6pm_hp_nop(unsigned int cpu)
{
	return 0;
}

static ssize_t b6pm_mcdi_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	char out[512];
	int i, n = 0;

	for (i = 0; i < B6_MCDI_SLOTS; i++)
		n += scnprintf(out + n, sizeof(out) - n, "%2d %08x\n", i, readl(b6pm_mbox + 4 * i));
	n += scnprintf(out + n, sizeof(out) - n, "ready %d\n", b6pm_mcdi_ready);
	n += scnprintf(out + n, sizeof(out) - n, "cluster_off_notify %d %d\n", atomic_read(&b6pm_cl_notify[0]),
		       atomic_read(&b6pm_cl_notify[1]));
	return simple_read_from_buffer(buf, len, ppos, out, n);
}

static ssize_t b6pm_mcdi_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	char cmd[16];

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	strim(cmd);
	if (strcmp(cmd, "ready"))
		return -EINVAL;
	mutex_lock(&b6pm_lock);
	cpus_read_lock();
	b6pm_mcdi_mask();
	writel(1, b6pm_mbox + 4 * B6_MCDI_AP_READY);
	WRITE_ONCE(b6pm_mcdi_ready, true);
	cpus_read_unlock();
	mutex_unlock(&b6pm_lock);
	pr_info("b6-pm: MCDI ready, avail mask %x, action stat %x\n", readl(b6pm_mbox + 4 * B6_MCDI_AVAIL_CPU_MASK),
		readl(b6pm_mbox + 4 * 9));
	return len;
}

static const struct file_operations b6pm_mcdi_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_mcdi_read,
	.write = b6pm_mcdi_write,
	.llseek = default_llseek,
};

/*
 * DVFSRC (0x10012000): register init table of the stock mtk_dvfsrc_probe (of_device_id "mediatek,mt6765-dvfsrc"
 * match data, configs 0-4 by fw type; 0, 1, 3, 4 are identical). V1's live registers match the common table
 * (work/device/power-dvfsrc-v1.txt). Written in this order, as the stock loop does (0x000 and 0x300 twice).
 */
#define B6_DVFSRC_BASE		0x10012000
#define B6_DVFSRC_SIZE		0x700
#define B6_SIP_VCOREFS_CONTROL	0xC2000506
#define B6_DVFSRC_INIT		0
#define B6_DVFSRC_KICK		1
#define B6_DVFSRC_OPP_TYPE	2
#define B6_DVFSRC_FW_TYPE	3
#define B6_DVFSRC_FW_TYPES	5

struct b6pm_reg { u16 off; u32 val; };

static const struct b6pm_reg b6pm_dvfsrc_common[] = {
	{ 0x00c, 0x240009 }, { 0x014, 0x9000000 }, { 0x018, 0x3e362c }, { 0x024, 0x33 }, { 0x028, 0x4c },
	{ 0x03c, 0x7 }, { 0x040, 0x38 }, { 0x044, 0x80c0 }, { 0x078, 0x80c0 }, { 0x048, 0xc0000 }, { 0x050, 0x36 },
	{ 0x084, 0x20000000 }, { 0x0d8, 0x14 }, { 0x09c, 0x3 }, { 0x0e0, 0x10000 }, { 0x0e4, 0x20101 },
	{ 0x0e8, 0x1020012 }, { 0x0ec, 0x2120112 }, { 0x0f0, 0x230013 }, { 0x0f4, 0x1230113 }, { 0x0f8, 0x2230213 },
	{ 0x0fc, 0x3230323 }, { 0x300, 0x20000000 }, { 0x604, 0xc }, { 0x180, 0x407f }, { 0x000, 0x407b },
	{ 0x000, 0x17b }, { 0x300, 0x0 },
};

static const struct b6pm_reg b6pm_dvfsrc_type2[] = {
	{ 0x00c, 0x240009 }, { 0x014, 0x9000000 }, { 0x018, 0x20 }, { 0x024, 0x26 }, { 0x028, 0x33 },
	{ 0x03c, 0x7 }, { 0x040, 0x38 }, { 0x044, 0x80c0 }, { 0x050, 0x20 }, { 0x084, 0x20000000 }, { 0x0d8, 0x14 },
	{ 0x09c, 0x3 }, { 0x0e0, 0x10000 }, { 0x0e4, 0x20101 }, { 0x0e8, 0x1020012 }, { 0x0ec, 0x2120112 },
	{ 0x0f0, 0x230013 }, { 0x0f4, 0x1230113 }, { 0x0f8, 0x2230213 }, { 0x0fc, 0x3230323 }, { 0x300, 0x20000000 },
	{ 0x604, 0xc }, { 0x180, 0x407f }, { 0x000, 0x407b }, { 0x000, 0x17b }, { 0x300, 0x0 },
};

static void __iomem *b6pm_dvfsrc;
static bool b6pm_dvfsrc_started;
static char b6pm_dvfsrc_log[256];

static ssize_t b6pm_dvfsrc_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	static const u16 regs[] = { 0x000, 0x018, 0x180, 0x300, 0x604, 0x608 };
	struct arm_smccc_res r2, r3;
	char out[640];
	int i, n;

	mutex_lock(&b6pm_lock);
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_OPP_TYPE, 0, 0, &r2);
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_FW_TYPE, 0, 0, &r3);
	n = scnprintf(out, sizeof(out), "opp_type %lx/%lx\nfw_type %lx/%lx\nstarted %d\n%s",
		      r2.a0, r2.a1, r3.a0, r3.a1, b6pm_dvfsrc_started, b6pm_dvfsrc_log);
	for (i = 0; i < ARRAY_SIZE(regs); i++)
		n += scnprintf(out + n, sizeof(out) - n, "%03x %08x\n", regs[i], readl(b6pm_dvfsrc + regs[i]));
	mutex_unlock(&b6pm_lock);
	return simple_read_from_buffer(buf, len, ppos, out, n);
}

static int b6pm_dvfsrc_start(void)
{
	const struct b6pm_reg *t = b6pm_dvfsrc_common;
	struct arm_smccc_res res;
	unsigned long type, opp;
	int i, nt = ARRAY_SIZE(b6pm_dvfsrc_common), n = 0;

	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_FW_TYPE, 0, 0, &res);
	type = res.a1;
	n += scnprintf(b6pm_dvfsrc_log + n, sizeof(b6pm_dvfsrc_log) - n, "fw_type %lx/%lx", res.a0, type);
	if (res.a0 || type >= B6_DVFSRC_FW_TYPES)
		return -ENODEV;
	if (type == 2) {
		t = b6pm_dvfsrc_type2;
		nt = ARRAY_SIZE(b6pm_dvfsrc_type2);
	}
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_INIT, 0, 0, &res);
	n += scnprintf(b6pm_dvfsrc_log + n, sizeof(b6pm_dvfsrc_log) - n, " init %lx", res.a0);
	if (res.a0)
		return -EIO;
	for (i = 0; i < nt; i++) {
		dsb(st);
		writel_relaxed(t[i].val, b6pm_dvfsrc + t[i].off);
	}
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_OPP_TYPE, 0, 0, &res);
	opp = res.a1;
	n += scnprintf(b6pm_dvfsrc_log + n, sizeof(b6pm_dvfsrc_log) - n, " opp_type %lx/%lx", res.a0, opp);
	if (res.a0)
		return -EIO;
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_FW_TYPE, 0, 0, &res);
	if (res.a0)
		return -EIO;
	b6pm_smc(B6_SIP_VCOREFS_CONTROL, B6_DVFSRC_KICK, 0, 0, &res);
	n += scnprintf(b6pm_dvfsrc_log + n, sizeof(b6pm_dvfsrc_log) - n, " kick %lx\n", res.a0);
	return res.a0 ? -EIO : 0;
}

static ssize_t b6pm_dvfsrc_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	char cmd[16];
	int ret;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	strim(cmd);
	if (strcmp(cmd, "start"))
		return -EINVAL;
	mutex_lock(&b6pm_lock);
	if (b6pm_dvfsrc_started) {
		mutex_unlock(&b6pm_lock);
		return -EALREADY;
	}
	b6pm_dvfsrc_started = true;	/* one attempt per boot, also after a failure */
	b6pm_dvfsrc_log[0] = 0;
	ret = b6pm_dvfsrc_start();
	mutex_unlock(&b6pm_lock);
	pr_info("b6-pm: dvfsrc start %d: %s", ret, b6pm_dvfsrc_log);
	return ret ? ret : len;
}

static const struct file_operations b6pm_dvfsrc_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_dvfsrc_read,
	.write = b6pm_dvfsrc_write,
	.llseek = default_llseek,
};

#define B6_SIP_POWER_DOWN_CLUSTER	0xC2000210
#define B6_SIP_POWER_DOWN_CORE		0xC2000212
/* Step P7: SPM system suspend (header) */
#define B6_SIP_SPM_SUSPEND_ARGS		0xC2000220
#define B6_SIP_SPM_GET_PWR_CTRL_ARGS	0xC200022B
#define B6_SPM_ARGS_PCM_WDT		8
#define B6_SPM_PWR_CTRL_SUSPEND		17
#define B6_PW_WAKE_SRC			12
#define B6_SPM_SUSPEND_FLAGS		0x80098	/* DIS_VCORE_DVS | DIS_VCORE_DFS | DIS_ATF_ABORT | SUSPEND_OPTION */
#define B6_PSCI_STATE_SUSPEND		0x01010005
#define B6_PCM_WDT_SEC			30
#define B6_PCM_TIMER_MAX		(0xffffffffu - B6_PCM_WDT_SEC * 32768)
#define B6_SSPM_MBOX1			0x10460000
#define B6_SSPM_MBOX1_CTRL		0x10461000
#define B6_SSPM_SLOT_SPM		2
#define B6_SSPM_BIT_SPM			BIT(1)
#define B6_SSPM_SPM_WORDS		8
#define B6_SSPM_SPM_SUSPEND		0
#define B6_SSPM_SPM_RESUME		1
#define B6_SPM_BASE			0x10006000
#define B6_TOPRGU_BASE			0x10007000
#define B6_TOPRGU_MODE_EN		BIT(0)
#define B6_TOPRGU_MODE_KEY		0x22000000
#define B6_TOPRGU_RST			0x08
#define B6_TOPRGU_RST_KEY		0x1971
#define B6_GICD_BASE			0x0c000000
#define B6_GICD_TYPER			0x004
#define B6_GICD_ISENABLER		0x100
#define B6_GICD_ICENABLER		0x180
#define B6_SIP_I2C_SEC_WRITE		0xC20002A0
#define B6_I2C2_ID			2
#define B6_I2C_V2_OFFSET_MULTI_DMA	0xf8c
#define B6_I2C_SHADOW_REG_MODE		0x2
#define B6_GPIO_BASE			0x10005000
#define B6_GPIO_MODE_81_84		0x3a0	/* pins 80-87, 4 bits each */
#define B6_GPIO_MODE_81_84_MASK		0x000ffff0
#define B6_GPIO_DIR_64_95		0x020
#define B6_GPIO_DOUT_64_95		0x120
#define B6_GPIO_BITS_81_84		0x001e0000
#define B6_GPIO_MODE_96_103		0x3c0	/* SPI5: 97 MI, 98 CSB, 101 MO, 102 CLK */
#define B6_GPIO_MODE_SPI5_MASK		0x0ff00ff0
#define B6_GPIO_DIR_96_127		0x030
#define B6_GPIO_DOUT_96_127		0x130
#define B6_GPIO_BITS_SPI5		0x00000066
#define B6_GPIO_DIR			0x000	/* 32 pins per word, words 0x10 apart */
#define B6_GPIO_DOUT			0x100
#define B6_GPIO_DIN			0x200
#define B6_GPIO_WORDS			6
#define B6_GIC_SPI_EINT			171
#define B6_GIC_SPI_SPM			181
#define B6_GIC_MAX_WORDS		32	/* 1024 lines */
#define B6_GICD_ISPENDR			0x200
#define B6_GICR_BASE			0x0c100000	/* first redistributor: CPU0 (checked: GICR_TYPER affinity 0) */
#define B6_GICR_TYPER			0x008
#define B6_GICR_SGI			0x10000		/* SGI_base: ISENABLER0 0x100, ISPENDR0 0x200 */
#define B6_PEND_MAX			8

/* stock __spm_get_wakeup_status (mtk_spm_internal.c) */
static const struct { const char *name; u16 off; } b6pm_wake_regs[] = {
	{ "assert_pc", 0x028 }, { "r12", 0x608 }, { "r12_ext", 0x144 }, { "raw_sta", 0x15c },
	{ "raw_ext_sta", 0x160 }, { "wake_misc", 0x41c }, { "timer_out", 0x420 }, { "r13", 0x134 },
	{ "idle_sta", 0x170 }, { "req_sta", 0x17c }, { "debug_flag", 0x604 }, { "debug_flag1", 0x780 },
	{ "event_reg", 0x424 }, { "isr", 0x158 },
};

/* stock wakesrc_str (R12 bits) */
static const char *const b6pm_r12_names[32] = {
	[0] = "PCM_TIMER", [1] = "SSPM_WDT_EVENT_B", [2] = "KP_IRQ_B", [3] = "APWDT_EVENT_B",
	[4] = "APXGPT1_EVENT_B", [5] = "CONN2AP_SPM_WAKEUP_B", [6] = "EINT_EVENT_B", [7] = "CONN_WDT_IRQ_B",
	[8] = "CCIF0_EVENT_B", [9] = "LOWBATTERY_IRQ_B", [10] = "SSPM_SPM_IRQ_B", [11] = "SCP_IPC_MD2SPM_B",
	[12] = "SCP_WDT_EVENT_B", [13] = "PCM_WDT_WAKEUP_B", [14] = "USB_CDSC_B", [15] = "USB_POWERDWN_B",
	[16] = "SYS_TIMER_EVENT_B", [17] = "EINT_EVENT_SECURE_B", [18] = "CCIF1_EVENT_B", [19] = "UART0_IRQ_B",
	[20] = "AFE_IRQ_MCU_B", [21] = "THERM_CTRL_EVENT_B", [22] = "SYS_CIRQ_IRQ_B", [23] = "MD2AP_PEER_EVENT_B",
	[24] = "CSYSPWREQ_B", [25] = "MD1_WDT_B", [26] = "CLDMA_EVENT_B", [27] = "SEJ_WDT_GPT_B",
	[28] = "ALL_SSPM_WAKEUP_B", [29] = "CPU_IRQ_B", [30] = "CPU_WFI_AND_B", [31] = "MCUSYS_IDLE_TO_EMI_ALL_B",
};

static void __iomem *b6pm_spm, *b6pm_mbox1, *b6pm_mbox1_ctrl, *b6pm_toprgu, *b6pm_gicd, *b6pm_gpio;
static bool b6pm_pins_keep;
static u32 b6pm_pins_saved[3];	/* MODE, DIR, DOUT */
static bool b6pm_pins_parked;
static const u8 b6pm_low_pins[] = { 20, 72, 28, 87, 172, 174 };	/* test switch "low": the only pins it may drive */
static u8 b6pm_low_req, b6pm_low_done;		/* bit i = b6pm_low_pins[i] */
static bool b6pm_spi5_park, b6pm_spi5_parked;	/* test switch "spi5" */
static u32 b6pm_spi5_saved[3];			/* MODE, DIR, DOUT */
static u32 b6pm_gpio_snap[3][B6_GPIO_WORDS];	/* DIR, DOUT, DIN during the last sleep */
static u32 b6pm_susp_sec = 5400;
static bool b6pm_susp_wdt_keep, b6pm_susp_gic_off;
static unsigned int b6pm_susp_count, b6pm_susp_fail;
static int b6pm_susp_last_ret;
static int b6pm_susp_ipi[2] = { 1, 1 };
static u32 b6pm_susp_ack[2], b6pm_susp_wake_src, b6pm_susp_wdt_mode, b6pm_susp_unmasked;
static u32 b6pm_susp_wake[ARRAY_SIZE(b6pm_wake_regs)];
static u32 b6pm_gic_saved[B6_GIC_MAX_WORDS];
static unsigned int b6pm_gic_words;
static void __iomem *b6pm_gicr;

/*
 * Diagnosis: interrupts pending and enabled right before PSCI CPU_SUSPEND and right after it returns (a pending
 * enabled line lets WFI fall through: PSCI returns success without a power-down, cpu_suspend() -EOPNOTSUPP).
 * INTIDs (0-31 SGI/PPI of CPU0, 32+ SPI), up to B6_PEND_MAX each.
 */
struct b6pm_pend { unsigned int n; u16 id[B6_PEND_MAX]; };
static struct b6pm_pend b6pm_pend_before, b6pm_pend_after;

static void b6pm_pend_snap(struct b6pm_pend *p)
{
	unsigned int i, b;
	u32 w;

	p->n = 0;
	for (i = 0; i < b6pm_gic_words; i++) {
		if (i == 0)
			w = b6pm_gicr ? readl(b6pm_gicr + B6_GICR_SGI + B6_GICD_ISPENDR) &
					readl(b6pm_gicr + B6_GICR_SGI + B6_GICD_ISENABLER) : 0;
		else
			w = readl(b6pm_gicd + B6_GICD_ISPENDR + 4 * i) & readl(b6pm_gicd + B6_GICD_ISENABLER + 4 * i);
		for (b = 0; w && b < 32; b++)
			if ((w & BIT(b)) && p->n < B6_PEND_MAX)
				p->id[p->n++] = 32 * i + b;
	}
}

/* One polled IPI on the SPM_SUSPEND pin, with interrupts off (stock sspm_ipi_send_sync, IPI_OPT_POLLING) */
static int b6pm_sspm_spm(u32 cmd, u32 *ack)
{
	u64 ns = local_clock(), cnt = arch_timer_read_counter();
	u32 buf[B6_SSPM_SPM_WORDS] = { cmd, lower_32_bits(ns), upper_32_bits(ns), lower_32_bits(cnt),
				       upper_32_bits(cnt), 0, 0, 0 };
	u32 v;
	int i, ret;

	if (readl(b6pm_mbox1_ctrl + 4) & B6_SSPM_BIT_SPM)
		writel(B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl + 4);	/* stale ack */
	for (i = 0; i < B6_SSPM_SPM_WORDS; i++)
		writel(buf[i], b6pm_mbox1 + 4 * (B6_SSPM_SLOT_SPM + i));
	writel(B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl);
	ret = readl_poll_timeout_atomic(b6pm_mbox1_ctrl + 4, v, v & B6_SSPM_BIT_SPM, 10, 200000);
	if (ret)
		return ret;
	writel(B6_SSPM_BIT_SPM, b6pm_mbox1_ctrl + 4);
	*ack = readl(b6pm_mbox1 + 4 * B6_SSPM_SLOT_SPM);
	return (s32)*ack < 0 ? -EIO : 0;
}

/* GIC line (SPI number) of a Linux interrupt, or -1 */
static int b6pm_gic_spi(struct irq_data *d)
{
	while (d->parent_data)
		d = d->parent_data;
	if (!d->chip || !d->chip->name || strcmp(d->chip->name, "GICv3") || d->hwirq < 32 || d->hwirq >= 1020)
		return -1;
	return d->hwirq - 32;
}

/* stock mtk_spm_irq_backup: every SPI masked but the wake lines (count in b6pm_susp_unmasked) */
static void b6pm_gic_mask(void)
{
	u32 keep[B6_GIC_MAX_WORDS] = { };
	struct irq_desc *desc;
	unsigned int i, irq;
	int spi;

	b6pm_gic_words = min_t(unsigned int, (readl(b6pm_gicd + B6_GICD_TYPER) & 0x1f) + 1, B6_GIC_MAX_WORDS);
	keep[1 + B6_GIC_SPI_EINT / 32] |= BIT(B6_GIC_SPI_EINT % 32);
	/*
	 * Not the SPM interrupt (stock keeps it): it is active-low (stock DT) and nothing on mainline sets its sysirq
	 * polarity, so the GIC sees it pending all the time and WFI falls through (#131: INTID 213 pending before
	 * PSCI CPU_SUSPEND, which then returned without a power-down).
	 */
	for_each_irq_desc(irq, desc) {
		if (!irqd_is_wakeup_set(&desc->irq_data))
			continue;
		spi = b6pm_gic_spi(&desc->irq_data);
		if (spi >= 0 && 1 + spi / 32 < b6pm_gic_words)
			keep[1 + spi / 32] |= BIT(spi % 32);
	}
	b6pm_susp_unmasked = 0;
	for (i = 1; i < b6pm_gic_words; i++) {
		b6pm_gic_saved[i] = readl(b6pm_gicd + B6_GICD_ISENABLER + 4 * i);
		writel(b6pm_gic_saved[i] & ~keep[i], b6pm_gicd + B6_GICD_ICENABLER + 4 * i);
		writel(keep[i], b6pm_gicd + B6_GICD_ISENABLER + 4 * i);
		b6pm_susp_unmasked += hweight32(keep[i]);
	}
}

static void b6pm_gic_restore(void)
{
	unsigned int i;

	for (i = 1; i < b6pm_gic_words; i++) {
		writel(~b6pm_gic_saved[i], b6pm_gicd + B6_GICD_ICENABLER + 4 * i);
		writel(b6pm_gic_saved[i], b6pm_gicd + B6_GICD_ISENABLER + 4 * i);
	}
}

/* I2C2 multi-channel DMA mode back (stock mt_i2c_resume_noirq); clocks prepared in begin */
static const char *const b6pm_i2c_clk_names[] = { "ifr_i2c_ap", "ifr_ap_dma" };
static struct clk *b6pm_i2c_clk[ARRAY_SIZE(b6pm_i2c_clk_names)];
static bool b6pm_i2c_clk_prepared;
static unsigned long b6pm_i2c_ret = ~0ul;

static void b6pm_i2c2_restore(void)
{
	struct arm_smccc_res res;
	int i;

	if (!b6pm_i2c_clk_prepared)
		return;
	for (i = 0; i < ARRAY_SIZE(b6pm_i2c_clk); i++)
		clk_enable(b6pm_i2c_clk[i]);
	arm_smccc_smc(B6_SIP_I2C_SEC_WRITE, B6_I2C2_ID, B6_I2C_V2_OFFSET_MULTI_DMA, B6_I2C_SHADOW_REG_MODE, 0, 0, 0,
		      0, &res);
	b6pm_i2c_ret = res.a0;
	for (i = ARRAY_SIZE(b6pm_i2c_clk) - 1; i >= 0; i--)
		clk_disable(b6pm_i2c_clk[i]);
}

/* stock mt_i2c_pll_suspend (super standby): I2C0/I2C1 pins to GPIO output low */
static void b6pm_pins_park(void)
{
	b6pm_pins_parked = false;
	if (b6pm_pins_keep)
		return;
	b6pm_pins_saved[0] = readl(b6pm_gpio + B6_GPIO_MODE_81_84);
	b6pm_pins_saved[1] = readl(b6pm_gpio + B6_GPIO_DIR_64_95);
	b6pm_pins_saved[2] = readl(b6pm_gpio + B6_GPIO_DOUT_64_95);
	writel(b6pm_pins_saved[2] & ~B6_GPIO_BITS_81_84, b6pm_gpio + B6_GPIO_DOUT_64_95);
	writel(b6pm_pins_saved[1] | B6_GPIO_BITS_81_84, b6pm_gpio + B6_GPIO_DIR_64_95);
	writel(b6pm_pins_saved[0] & ~B6_GPIO_MODE_81_84_MASK, b6pm_gpio + B6_GPIO_MODE_81_84);
	b6pm_pins_parked = true;
}

/* stock mt_i2c_pll_resume: modes back (stock ORs the saved mode bits); here DIR/DOUT too */
static void b6pm_pins_restore(void)
{
	if (!b6pm_pins_parked)
		return;
	writel(b6pm_pins_saved[0], b6pm_gpio + B6_GPIO_MODE_81_84);
	writel(b6pm_pins_saved[1], b6pm_gpio + B6_GPIO_DIR_64_95);
	writel(b6pm_pins_saved[2], b6pm_gpio + B6_GPIO_DOUT_64_95);
}

/* test: listed outputs that are high go low for the sleep (after the parking, so the saved words stay valid) */
static void b6pm_low_apply(void)
{
	unsigned int i, pin;
	void __iomem *w;

	b6pm_low_done = 0;
	for (i = 0; i < ARRAY_SIZE(b6pm_low_pins); i++) {
		pin = b6pm_low_pins[i];
		w = b6pm_gpio + 0x10 * (pin / 32);
		if (!(b6pm_low_req & BIT(i)) || !(readl(w + B6_GPIO_DIR) & BIT(pin % 32)) ||
		    !(readl(w + B6_GPIO_DOUT) & BIT(pin % 32)))
			continue;
		writel(readl(w + B6_GPIO_DOUT) & ~BIT(pin % 32), w + B6_GPIO_DOUT);
		b6pm_low_done |= BIT(i);
	}
}

static void b6pm_low_restore(void)
{
	unsigned int i, pin;
	void __iomem *w;

	for (i = 0; i < ARRAY_SIZE(b6pm_low_pins); i++) {
		pin = b6pm_low_pins[i];
		w = b6pm_gpio + 0x10 * (pin / 32);
		if (b6pm_low_done & BIT(i))
			writel(readl(w + B6_GPIO_DOUT) | BIT(pin % 32), w + B6_GPIO_DOUT);
	}
	b6pm_low_done = 0;
}

/* test: the SPI5 pins LK leaves in function mode (97, 98, 101, 102; no user on the B6) as GPIO output low */
static void b6pm_spi5_apply(void)
{
	b6pm_spi5_parked = false;
	if (!b6pm_spi5_park)
		return;
	b6pm_spi5_saved[0] = readl(b6pm_gpio + B6_GPIO_MODE_96_103);
	b6pm_spi5_saved[1] = readl(b6pm_gpio + B6_GPIO_DIR_96_127);
	b6pm_spi5_saved[2] = readl(b6pm_gpio + B6_GPIO_DOUT_96_127);
	writel(b6pm_spi5_saved[2] & ~B6_GPIO_BITS_SPI5, b6pm_gpio + B6_GPIO_DOUT_96_127);
	writel(b6pm_spi5_saved[1] | B6_GPIO_BITS_SPI5, b6pm_gpio + B6_GPIO_DIR_96_127);
	writel(b6pm_spi5_saved[0] & ~B6_GPIO_MODE_SPI5_MASK, b6pm_gpio + B6_GPIO_MODE_96_103);
	b6pm_spi5_parked = true;
}

static void b6pm_spi5_restore(void)
{
	if (!b6pm_spi5_parked)
		return;
	writel(b6pm_spi5_saved[0], b6pm_gpio + B6_GPIO_MODE_96_103);
	writel(b6pm_spi5_saved[1], b6pm_gpio + B6_GPIO_DIR_96_127);
	writel(b6pm_spi5_saved[2], b6pm_gpio + B6_GPIO_DOUT_96_127);
	b6pm_spi5_parked = false;
}

static void b6pm_gpio_snapshot(void)
{
	unsigned int i;

	for (i = 0; i < B6_GPIO_WORDS; i++) {
		b6pm_gpio_snap[0][i] = readl(b6pm_gpio + B6_GPIO_DIR + 0x10 * i);
		b6pm_gpio_snap[1][i] = readl(b6pm_gpio + B6_GPIO_DOUT + 0x10 * i);
		b6pm_gpio_snap[2][i] = readl(b6pm_gpio + B6_GPIO_DIN + 0x10 * i);
	}
}

static int b6pm_spm_finisher(unsigned long arg)
{
	return psci_ops.cpu_suspend(B6_PSCI_STATE_SUSPEND, __pa_symbol(cpu_resume));
}

static int b6pm_spm_begin(suspend_state_t state)
{
	int i;

	if (!READ_ONCE(b6pm_dvfsrc_started)) {
		pr_warn("b6-pm: SPM suspend needs the SPM firmware (dvfsrc start)\n");
		return -ENODEV;
	}
	b6pm_i2c_clk_prepared = false;
	for (i = 0; i < ARRAY_SIZE(b6pm_i2c_clk); i++) {
		b6pm_i2c_clk[i] = __clk_lookup(b6pm_i2c_clk_names[i]);
		if (!b6pm_i2c_clk[i] || clk_prepare(b6pm_i2c_clk[i])) {
			while (--i >= 0)
				clk_unprepare(b6pm_i2c_clk[i]);
			pr_warn("b6-pm: SPM suspend: I2C clocks missing, I2C2 will not be restored\n");
			break;
		}
	}
	b6pm_i2c_clk_prepared = i == ARRAY_SIZE(b6pm_i2c_clk);
	WRITE_ONCE(b6pm_spm_suspending, true);
	return 0;
}

static void b6pm_spm_end(void)
{
	int i;

	if (b6pm_i2c_clk_prepared)
		for (i = 0; i < ARRAY_SIZE(b6pm_i2c_clk); i++)
			clk_unprepare(b6pm_i2c_clk[i]);
	b6pm_i2c_clk_prepared = false;
	WRITE_ONCE(b6pm_spm_suspending, false);
}

static int b6pm_spm_enter(suspend_state_t state)
{
	u32 timer = b6pm_susp_sec ? min_t(u64, (u64)b6pm_susp_sec * 32768, B6_PCM_TIMER_MAX) : B6_PCM_TIMER_MAX;
	struct arm_smccc_res res;
	unsigned int i;
	int ret;

	b6pm_susp_count++;
	b6pm_susp_ipi[0] = b6pm_susp_ipi[1] = 1;
	b6pm_susp_wake_src = b6pm_smc(B6_SIP_SPM_GET_PWR_CTRL_ARGS, B6_SPM_PWR_CTRL_SUSPEND, B6_PW_WAKE_SRC, 0, &res);
	b6pm_smc(B6_SIP_SPM_ARGS, B6_SPM_ARGS_PCM_WDT, 1, B6_PCM_WDT_SEC, &res);

	/*
	 * mtk_wdt's own suspend has already stopped the watchdog when user space holds it open (the B6 init does):
	 * MODE without EN here. "stop" makes sure it is off; "keep" switches it on for the sleep (trials: a hang
	 * resets). Afterwards the saved MODE is written back and mtk_wdt's resume restarts it.
	 */
	b6pm_susp_wdt_mode = readl(b6pm_toprgu) & 0xffffff;
	writel(B6_TOPRGU_RST_KEY, b6pm_toprgu + B6_TOPRGU_RST);
	if (b6pm_susp_wdt_keep)
		writel(b6pm_susp_wdt_mode | B6_TOPRGU_MODE_EN | B6_TOPRGU_MODE_KEY, b6pm_toprgu);
	else if (b6pm_susp_wdt_mode & B6_TOPRGU_MODE_EN)
		writel((b6pm_susp_wdt_mode & ~B6_TOPRGU_MODE_EN) | B6_TOPRGU_MODE_KEY, b6pm_toprgu);

	if (!b6pm_susp_gic_off)
		b6pm_gic_mask();
	b6pm_pins_park();
	b6pm_low_apply();
	b6pm_spi5_apply();
	b6pm_gpio_snapshot();

	b6pm_susp_ipi[0] = b6pm_sspm_spm(B6_SSPM_SPM_SUSPEND, &b6pm_susp_ack[0]);
	if (b6pm_susp_ipi[0]) {
		ret = b6pm_susp_ipi[0];		/* the SSPM did not take the suspend: do not sleep */
	} else {
		arm_smccc_smc(B6_SIP_SPM_SUSPEND_ARGS, B6_SPM_SUSPEND_FLAGS, 0, timer, 0, 0, 0, 0, &res);
		pm_set_resume_via_firmware();
		b6pm_pend_snap(&b6pm_pend_before);
		ret = cpu_suspend(0, b6pm_spm_finisher);
		b6pm_pend_snap(&b6pm_pend_after);
		for (i = 0; i < ARRAY_SIZE(b6pm_wake_regs); i++)
			b6pm_susp_wake[i] = readl(b6pm_spm + b6pm_wake_regs[i].off);
		b6pm_susp_ipi[1] = b6pm_sspm_spm(B6_SSPM_SPM_RESUME, &b6pm_susp_ack[1]);
		b6pm_i2c2_restore();
	}

	b6pm_spi5_restore();
	b6pm_low_restore();
	b6pm_pins_restore();
	if (!b6pm_susp_gic_off)
		b6pm_gic_restore();
	writel(B6_TOPRGU_RST_KEY, b6pm_toprgu + B6_TOPRGU_RST);
	writel(b6pm_susp_wdt_mode | B6_TOPRGU_MODE_KEY, b6pm_toprgu);
	b6pm_smc(B6_SIP_SPM_ARGS, B6_SPM_ARGS_PCM_WDT, 0, 0, &res);

	b6pm_susp_last_ret = ret;
	if (ret)
		b6pm_susp_fail++;
	return ret;
}

static const struct platform_suspend_ops b6pm_spm_ops = {
	.valid = suspend_valid_only_mem,
	.begin = b6pm_spm_begin,
	.enter = b6pm_spm_enter,
	.end = b6pm_spm_end,
};

static ssize_t b6pm_susp_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	char *out, low[40] = " none";
	unsigned int i;
	u32 r12;
	int n;
	ssize_t r;

	out = kzalloc(4096, GFP_KERNEL);
	if (!out)
		return -ENOMEM;
	mutex_lock(&b6pm_lock);
	for (i = 0, n = 0; i < ARRAY_SIZE(b6pm_low_pins); i++)
		if (b6pm_low_req & BIT(i))
			n += scnprintf(low + n, sizeof(low) - n, " %u", b6pm_low_pins[i]);
	n = scnprintf(out, 4096, "timer %u s wdt %s gic %s pins %s low%s spi5 %s\ncount %u failed %u last ret %d\n"
		      "ipi suspend %d ack %#x resume %d ack %#x\n"
		      "wake_src(atf) %#x wdt_mode %#x gic_unmasked %u i2c2_restore %#lx\n",
		      b6pm_susp_sec, b6pm_susp_wdt_keep ? "keep" : "stop", b6pm_susp_gic_off ? "off" : "stock",
		      b6pm_pins_keep ? "keep" : "park", low, b6pm_spi5_park ? "park" : "keep",
		      b6pm_susp_count, b6pm_susp_fail, b6pm_susp_last_ret, b6pm_susp_ipi[0], b6pm_susp_ack[0],
		      b6pm_susp_ipi[1], b6pm_susp_ack[1], b6pm_susp_wake_src, b6pm_susp_wdt_mode, b6pm_susp_unmasked,
		      b6pm_i2c_ret);
	for (i = 0; i < ARRAY_SIZE(b6pm_wake_regs); i++)
		n += scnprintf(out + n, 4096 - n, "%s %#x\n", b6pm_wake_regs[i].name, b6pm_susp_wake[i]);
	n += scnprintf(out + n, 4096 - n, "pending before");
	for (i = 0; i < b6pm_pend_before.n; i++)
		n += scnprintf(out + n, 4096 - n, " %u", b6pm_pend_before.id[i]);
	n += scnprintf(out + n, 4096 - n, "\npending after");
	for (i = 0; i < b6pm_pend_after.n; i++)
		n += scnprintf(out + n, 4096 - n, " %u", b6pm_pend_after.id[i]);
	n += scnprintf(out + n, 4096 - n, "\n");
	for (i = 0; i < 3; i++) {
		unsigned int j;

		n += scnprintf(out + n, 4096 - n, "gpio %s", i == 0 ? "dir" : i == 1 ? "dout" : "din");
		for (j = 0; j < B6_GPIO_WORDS; j++)
			n += scnprintf(out + n, 4096 - n, " %08x", b6pm_gpio_snap[i][j]);
		n += scnprintf(out + n, 4096 - n, "\n");
	}
	r12 = b6pm_susp_wake[1];
	n += scnprintf(out + n, 4096 - n, "wake by");
	for (i = 0; i < 32; i++)
		if (r12 & BIT(i))
			n += scnprintf(out + n, 4096 - n, " %s", b6pm_r12_names[i] ?: "?");
	n += scnprintf(out + n, 4096 - n, "\n");
	mutex_unlock(&b6pm_lock);
	r = simple_read_from_buffer(buf, len, ppos, out, n);
	kfree(out);
	return r;
}

static ssize_t b6pm_susp_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	char cmd[32];
	unsigned int v;
	int ret = len;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	strim(cmd);
	mutex_lock(&b6pm_lock);
	if (!strncmp(cmd, "timer ", 6) && !kstrtouint(cmd + 6, 0, &v))
		b6pm_susp_sec = v;
	else if (!strcmp(cmd, "wdt keep") || !strcmp(cmd, "wdt stop"))
		b6pm_susp_wdt_keep = cmd[4] == 'k';
	else if (!strcmp(cmd, "gic stock") || !strcmp(cmd, "gic off"))
		b6pm_susp_gic_off = cmd[4] == 'o';
	else if (!strcmp(cmd, "pins park") || !strcmp(cmd, "pins keep"))
		b6pm_pins_keep = cmd[5] == 'k';
	else if (!strcmp(cmd, "low none"))
		b6pm_low_req = 0;
	else if (!strcmp(cmd, "spi5 park") || !strcmp(cmd, "spi5 keep"))
		b6pm_spi5_park = cmd[5] == 'p';
	else if (!strncmp(cmd, "low ", 4) && !kstrtouint(cmd + 4, 10, &v)) {
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(b6pm_low_pins) && b6pm_low_pins[i] != v; i++)
			;
		if (i < ARRAY_SIZE(b6pm_low_pins))
			b6pm_low_req |= BIT(i);
		else
			ret = -EINVAL;
	} else
		ret = -EINVAL;
	mutex_unlock(&b6pm_lock);
	return ret;
}

static const struct file_operations b6pm_susp_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_susp_read,
	.write = b6pm_susp_write,
	.llseek = default_llseek,
};

static void b6pm_spm_suspend_init(void)
{
	if (!psci_ops.cpu_suspend) {
		pr_warn("b6-pm: no PSCI CPU_SUSPEND, SPM suspend off\n");
		return;
	}
	b6pm_spm = ioremap(B6_SPM_BASE, 0x1000);
	b6pm_mbox1 = ioremap(B6_SSPM_MBOX1, 0x100);
	b6pm_mbox1_ctrl = ioremap(B6_SSPM_MBOX1_CTRL, 0x8);
	b6pm_toprgu = ioremap(B6_TOPRGU_BASE, 0x100);
	b6pm_gicd = ioremap(B6_GICD_BASE, 0x1000);
	b6pm_gpio = ioremap(B6_GPIO_BASE, 0x400);
	if (!b6pm_spm || !b6pm_mbox1 || !b6pm_mbox1_ctrl || !b6pm_toprgu || !b6pm_gicd || !b6pm_gpio) {
		pr_warn("b6-pm: SPM suspend: ioremap failed\n");
		return;
	}
	b6pm_gicr = ioremap(B6_GICR_BASE, 2 * 0x10000);
	if (b6pm_gicr && readl(b6pm_gicr + B6_GICR_TYPER + 4) != 0) {	/* affinity of this frame: not CPU0 */
		iounmap(b6pm_gicr);
		b6pm_gicr = NULL;
	}
	debugfs_create_file("suspend", 0600, b6pm_dir, NULL, &b6pm_susp_fops);
	suspend_set_ops(&b6pm_spm_ops);
	pr_info("b6-pm: SPM suspend registered as \"deep\"\n");
}

/*
 * Test file "rails" (sleep-current search): what an MT6357 LDO does while SRCLKEN0 is low, i.e. during the SPM
 * sleep. The PMIC switches by itself (OP_EN bit 1 = SRCLKEN0 takes part, OP_CFG bit 1: 1 = low-power mode,
 * 0 = off; MediaTek pmic_lp_api.c), so nothing runs in the suspend path. Write "NAME off|lp|on"; only the rails
 * listed here, never a rail of the running SoC, the DRAM or the crystal. "vmodem" is the buck of the modem
 * domain, which is powered down and isolated on the B6 (MD1_PWR_CON 0x112, no modem firmware runs); MediaTek
 * leaves it in low-power mode on phones and never switches it off.
 * "bled on|off": the LCD backlight block of the MT6371 charger chip (BL_EN bit 6). LK leaves it enabled with four
 * channels; the B6 has no LEDs on it (its frontlight is the LM3630A).
 */
#define B6_MT6370_BL_EN			0x1a0
#define B6_MT6370_BL_EN_MASK		BIT(6)
#define B6_PMIC_OP_CFG			6	/* OP_CFG = OP_EN + 6 */
#define B6_PMIC_HW0			BIT(1)	/* user SRCLKEN0 (bit 0 = software) */
static const struct {
	const char *name;
	u16 op_en;
} b6pm_rails[] = {
	{ "vaux18", 0x191e }, { "vaud28", 0x1932 }, { "vio28", 0x1946 }, { "vemc", 0x198a }, { "vusb33", 0x199e },
	{ "vmodem", 0x1590 },
};

static struct regmap *b6pm_pmic(void)
{
	static struct regmap *map;
	struct device_node *np;
	struct platform_device *pd;

	if (map)
		return map;
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6765-pwrap");
	pd = np ? of_find_device_by_node(np) : NULL;
	of_node_put(np);
	if (pd) {
		map = dev_get_regmap(&pd->dev, NULL);
		put_device(&pd->dev);
	}
	return map;
}

static struct regmap *b6pm_subpmic(void)
{
	static struct regmap *map;
	struct device_node *np;
	struct i2c_client *cl;

	if (map)
		return map;
	np = of_find_compatible_node(NULL, NULL, "mediatek,mt6370");
	cl = np ? of_find_i2c_device_by_node(np) : NULL;
	of_node_put(np);
	if (cl) {
		map = dev_get_regmap(&cl->dev, NULL);
		put_device(&cl->dev);
	}
	return map;
}

static ssize_t b6pm_rails_read(struct file *f, char __user *buf, size_t len, loff_t *ppos)
{
	struct regmap *map = b6pm_pmic();
	char out[160];
	unsigned int i, en, cfg;
	int n = 0;

	if (!map)
		return -ENODEV;
	for (i = 0; i < ARRAY_SIZE(b6pm_rails); i++) {
		if (regmap_read(map, b6pm_rails[i].op_en, &en) ||
		    regmap_read(map, b6pm_rails[i].op_en + B6_PMIC_OP_CFG, &cfg))
			return -EIO;
		n += scnprintf(out + n, sizeof(out) - n, "%s %s\n", b6pm_rails[i].name,
			       !(en & B6_PMIC_HW0) ? "on" : cfg & B6_PMIC_HW0 ? "lp" : "off");
	}
	if (b6pm_subpmic() && !regmap_read(b6pm_subpmic(), B6_MT6370_BL_EN, &en))
		n += scnprintf(out + n, sizeof(out) - n, "bled %s (%#x)\n", en & B6_MT6370_BL_EN_MASK ? "on" : "off", en);
	return simple_read_from_buffer(buf, len, ppos, out, n);
}

static ssize_t b6pm_rails_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	struct regmap *map = b6pm_pmic();
	char cmd[24], *mode;
	unsigned int i;
	int ret;

	if (!map)
		return -ENODEV;
	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	mode = strchr(strim(cmd), ' ');
	if (!mode)
		return -EINVAL;
	*mode++ = 0;
	if (!strcmp(cmd, "bled")) {
		if (!b6pm_subpmic() || (strcmp(mode, "on") && strcmp(mode, "off")))
			return -EINVAL;
		ret = regmap_update_bits(b6pm_subpmic(), B6_MT6370_BL_EN, B6_MT6370_BL_EN_MASK,
					 mode[1] == 'n' ? B6_MT6370_BL_EN_MASK : 0);
		return ret ? ret : len;
	}
	for (i = 0; i < ARRAY_SIZE(b6pm_rails) && strcmp(cmd, b6pm_rails[i].name); i++)
		;
	if (i == ARRAY_SIZE(b6pm_rails))
		return -EINVAL;
	mutex_lock(&b6pm_lock);
	if (!strcmp(mode, "on")) {
		ret = regmap_update_bits(map, b6pm_rails[i].op_en, B6_PMIC_HW0, 0);
	} else if (!strcmp(mode, "lp") || !strcmp(mode, "off")) {
		ret = regmap_update_bits(map, b6pm_rails[i].op_en + B6_PMIC_OP_CFG, B6_PMIC_HW0,
					 mode[0] == 'l' ? B6_PMIC_HW0 : 0);
		if (!ret)
			ret = regmap_update_bits(map, b6pm_rails[i].op_en, B6_PMIC_HW0, B6_PMIC_HW0);
	} else {
		ret = -EINVAL;
	}
	mutex_unlock(&b6pm_lock);
	return ret ? ret : len;
}

static const struct file_operations b6pm_rails_fops = {
	.owner = THIS_MODULE,
	.read = b6pm_rails_read,
	.write = b6pm_rails_write,
	.llseek = default_llseek,
};

#define B6_CPUS_PER_CLUSTER		4

static int b6pm_cpu_dead(unsigned int cpu)
{
	unsigned int c = cpu / B6_CPUS_PER_CLUSTER, i;
	struct arm_smccc_res res;
	bool empty = true;

	b6pm_smc(B6_SIP_POWER_DOWN_CORE, cpu, 0, 0, &res);
	for (i = c * B6_CPUS_PER_CLUSTER; i < (c + 1) * B6_CPUS_PER_CLUSTER && i < nr_cpu_ids; i++)
		if (cpu_online(i))
			empty = false;
	if (empty)
		b6pm_smc(B6_SIP_POWER_DOWN_CLUSTER, c, 0, 0, &res);
	pr_debug("b6-pm: cpu %u powered down%s\n", cpu, empty ? ", cluster too" : "");
	return 0;
}

static int __init b6pm_init(void)
{
	int ret;

	ret = cpuhp_setup_state_nocalls(CPUHP_BP_PREPARE_DYN, "b6pm/cpu:dead", NULL, b6pm_cpu_dead);
	if (ret < 0)
		pr_warn("b6-pm: no hotplug power-down: %d\n", ret);
	b6pm_dir = debugfs_create_dir("b6pm", NULL);
	debugfs_create_file("spm", 0600, b6pm_dir, NULL, &b6pm_spm_fops);
	debugfs_create_file("clkoff", 0600, b6pm_dir, NULL, &b6pm_clk_fops);
	debugfs_create_file("rails", 0600, b6pm_dir, NULL, &b6pm_rails_fops);
	b6pm_mbox = ioremap(B6_MCDI_MBOX, 4 * B6_MCDI_SLOTS);
	if (b6pm_mbox) {
		b6pm_hp_ap = cpuhp_setup_state_nocalls(CPUHP_AP_ONLINE_DYN, "b6pm/mcdi:online", b6pm_hp_update,
						       b6pm_hp_nop);
		b6pm_hp_bp = cpuhp_setup_state_nocalls(CPUHP_BP_PREPARE_DYN, "b6pm/mcdi:dead", b6pm_hp_prepare,
						       b6pm_hp_update);
		debugfs_create_file("mcdi", 0600, b6pm_dir, NULL, &b6pm_mcdi_fops);
		cpu_pm_register_notifier(&b6pm_cpu_pm_nb);
	}
	b6pm_dvfsrc = ioremap(B6_DVFSRC_BASE, B6_DVFSRC_SIZE);
	if (b6pm_dvfsrc)
		debugfs_create_file("dvfsrc", 0600, b6pm_dir, NULL, &b6pm_dvfsrc_fops);
	b6pm_spm_suspend_init();
	return 0;
}
late_initcall(b6pm_init);

MODULE_DESCRIPTION("Bigme B6 MT6765 SPM/MCDI bring-up (stock ATF calls)");
MODULE_LICENSE("GPL");
