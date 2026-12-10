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
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>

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
		    !atomic_read(&b6pm_cl_busy[c])) {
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
	return 0;
}
late_initcall(b6pm_init);

MODULE_DESCRIPTION("Bigme B6 MT6765 SPM/MCDI bring-up (stock ATF calls)");
MODULE_LICENSE("GPL");
