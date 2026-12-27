// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 (MT6765) CPU DVFS through the SSPM, as the stock kernel's "hybrid" cpufreq (cpuhvfs) does
 * (docs/power-mainline.md "cpufreq"): the kernel writes the OPP table into CSRAM, starts the SSPM's DVFS task by
 * IPI and posts one OPP index per cluster; the SSPM firmware switches ARMPLL/CCIPLL, VPROC and VSRAM_PROC (one
 * shared VPROC for both clusters and the CCI) in the stock order. Nothing here touches a PLL or a regulator.
 *
 * Stock references (4.19 Image + Motorola 4.14 source cpufreq_v2/src/mtk_cpufreq_hybrid.c, sspm/mt6765):
 * - CSRAM 0x110c00 (DT dvfsp reg[1]): words 0-3 guard; OPP rows from word 4 (0x10), per cluster 16 x
 *   (pmic_step << 16 | MHz), 16 x (clk_div << 16 | post_div), 0xffffffff, 3 words gap (L 4, LL 40, CCI 76);
 *   0x2a0 guard; 0x2bc sched-assist disable; 0x320 PPM limit (limit_idx << 16 | base_idx) per cluster;
 *   0x32c current VPROC/VSRAM (10 uV); 0x354 current OPP index per cluster; 0x37c requested OPP index per
 *   cluster (cpuhvfs_set_dvfs, stock Image); log from 0x3d0.
 * - IPI: SSPM mailbox 0 (0x10450000), pin CPU_DVFS = slot 3, 4 words (cmd, arg0-2), IN_IRQ bit 1, polled ack in
 *   OUT_IRQ bit 1, ack value in slot 3 (stock: sspm_ipi_send_sync_new(1, polling, buf, 4, &ack, 1)). Commands
 *   (stock Image): 0 INIT_PTBL, 1 INIT, 2 CLUSTER_ON_OFF(cluster, state). V1 read-back: slot 3 = 0 (ack), slots
 *   4/5 = 1/1 (work/device/sspm-mbox-v1.txt).
 * - The SSPM reports log positions on mailbox 2 (receive pin CPU_DVFS, OUT_IRQ bit 1, no ack); the stock ISR
 *   clears OUT_IRQ, so does this driver (count in debugfs).
 * - Order as stock: debug repo init + table + INIT_PTBL (fs_initcall), INIT + sched-assist off (cpufreq probe),
 *   CLUSTER_ON per policy, CLUSTER_OFF when a cluster's last CPU goes offline.
 *
 * Voltages: the stock signoff table of this bin (stock Image offset 0x1828da8). EEM is not ported; instead user
 * space may load per-chip voltages before start (debugfs b6cpufreq/volt "L s0..s15" / "LL s0..s15", PMIC steps,
 * from V1's EEM results plus a margin, b6-pm): each step must be <= signoff + 10 steps (stock EEM's cap,
 * MARGIN_ADD_OFF: V1 runs the lowest OPPs above signoff), <= B6CF_PMIC_MAX and >= B6CF_PMIC_MIN, and
 * non-increasing with the OPP index, else the line is refused. The CCI keeps the signoff voltages (as stock EEM).
 * The table is that of one speed bin: eFuse word 30 = 0x24, which the stock kernel maps to "level 10" whatever the
 * other words say (_mt_cpufreq_get_cpu_level, disassembled 2026-12-27; no other code gives level 10). Any other code:
 * neither DVFS nor voltage tracking starts, the CPU keeps the boot loader's clocks and voltage.
 * Not started at probe: debugfs b6cpufreq/start "start [TOP]" (TOP = highest allowed OPP index, default 8:
 * L 1750 MHz / LL 1050 MHz at 850 mV signoff; until thermal limits exist), then the cpufreq driver registers.
 * debugfs b6cpufreq/state: requests, SSPM's current OPPs and voltages, IPI results, mailbox 2 notices.
 */
#include <linux/bitops.h>
#include <linux/cpu.h>
#include <linux/cpufreq.h>
#include <linux/energy_model.h>
#include <linux/cpumask.h>
#include <linux/debugfs.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kernel.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/nvmem-consumer.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/uaccess.h>

#include "b6-cpufreq.h"

#define B6CF_NR_OPP		16
#define B6CF_SPEED_BIN		0x24	/* eFuse word 30 of the bin b6cf_tbl belongs to */
#define B6CF_PMIC_UV(s)		(518750 + 6250 * (s))	/* MT6357 VPROC step -> uV */
#define B6CF_PMIC_MAX		0x6d	/* 1200 mV: highest signoff step */
#define B6CF_PMIC_EEM_CAP	10	/* stock mtk_eem.c MARGIN_ADD_OFF: signoff + 62.5 mV */
#define B6CF_PMIC_MIN		13	/* 600 mV = stock EEM VMIN (0x10 EEM steps from 500 mV) */
#define B6CF_CLUSTERS		2	/* L = cpu0-3 (cluster 0), LL = cpu4-7 (cluster 1) */
#define B6CF_DOMAINS		3	/* + CCI */
#define B6CF_CPUS_PER_CLUSTER	4
#define B6CF_TOP_DEFAULT	8

/* CSRAM byte offsets (stock mtk_cpufreq_hybrid.c) */
#define CS_TBL_S		0x0010
#define CS_TBL_E		0x0250
#define CS_DATA_S		0x02a0
#define CS_SIZE			0x1400
#define CS_SCHED_DIS		0x02bc
#define CS_PPM_LIMIT		0x0320
#define CS_CUR_VPROC		0x032c	/* + 4: VSRAM */
#define CS_CUR_FREQ		0x0354
#define CS_EEM			0x0300	/* + 4 * cluster: 1 = the table's voltages changed (stock OFFS_EEM_S) */
#define CS_REQ			0x037c
#define CS_GUARD0		0x55aa55aa
#define CS_GUARD1		0xaa55aa55
#define CS_DOMAIN_WORDS		36	/* 16 + 16 + terminator + 3 */

/* SSPM mailbox */
#define MBOX_IN_IRQ		0x0
#define MBOX_OUT_IRQ		0x4
#define MBOX_SLOT_DVFS		3
#define MBOX_BIT_DVFS		BIT(1)

enum { IPI_INIT_PTBL = 0, IPI_INIT = 1, IPI_CLUSTER_ON_OFF = 2 };

struct b6cf_opp {
	u16 mhz;
	u8 pmic;	/* MT6357 VPROC step: 518.75 mV + 6.25 mV * step */
	u8 postdiv;
	u8 clkdiv;
};

/* Stock 4.19 Image 0x1828da8 (this bin: L 2.2 GHz, LL 1.6 GHz); index 0 = fastest */
static const struct b6cf_opp b6cf_tbl[B6CF_DOMAINS][B6CF_NR_OPP] = {
	{	/* L: cpu0-3 */
		{ 2200, 0x6d, 1, 1 }, { 2130, 0x65, 1, 1 }, { 2068, 0x5d, 1, 1 }, { 2015, 0x56, 1, 1 },
		{ 1962, 0x50, 1, 1 }, { 1909, 0x49, 1, 1 }, { 1856, 0x43, 1, 1 }, { 1803, 0x3c, 1, 1 },
		{ 1750, 0x35, 1, 1 }, { 1617, 0x2f, 1, 1 }, { 1484, 0x2d, 2, 1 }, { 1351, 0x23, 2, 1 },
		{ 1218, 0x1c, 2, 1 }, { 1085, 0x16, 2, 1 }, {  979, 0x11, 2, 1 }, {  900, 0x0d, 2, 1 },
	}, {	/* LL: cpu4-7 */
		{ 1600, 0x6d, 1, 1 }, { 1515, 0x65, 1, 1 }, { 1439, 0x5d, 2, 1 }, { 1374, 0x56, 2, 1 },
		{ 1309, 0x50, 2, 1 }, { 1244, 0x49, 2, 1 }, { 1179, 0x43, 2, 1 }, { 1114, 0x3c, 2, 1 },
		{ 1050, 0x35, 2, 1 }, {  948, 0x2f, 2, 1 }, {  846, 0x2d, 2, 1 }, {  745, 0x23, 4, 1 },
		{  643, 0x1c, 4, 1 }, {  542, 0x16, 4, 1 }, {  501, 0x14, 4, 1 }, {  400, 0x0d, 4, 2 },
	}, {	/* CCI */
		{ 1048, 0x6d, 2, 1 }, {  997, 0x65, 2, 1 }, {  953, 0x5d, 2, 1 }, {  915, 0x57, 2, 1 },
		{  877, 0x50, 2, 1 }, {  839, 0x49, 2, 1 }, {  801, 0x43, 2, 1 }, {  763, 0x3c, 2, 1 },
		{  724, 0x35, 4, 1 }, {  658, 0x2f, 4, 1 }, {  592, 0x2d, 4, 1 }, {  525, 0x23, 4, 1 },
		{  459, 0x1c, 4, 2 }, {  392, 0x16, 4, 2 }, {  339, 0x11, 4, 2 }, {  300, 0x0d, 4, 2 },
	},
};

struct b6cf {
	struct device *dev;
	void __iomem *csram, *mbox0, *mbox0_ctrl, *mbox2_ctrl;
	struct mutex lock;		/* IPI and start */
	bool started, registered;
	unsigned int top;
	int req[B6CF_CLUSTERS];
	int ipi_last_cmd, ipi_last_ret;
	u32 ipi_last_ack;
	unsigned int ipi_count, ipi_errors;
	atomic_t notices;
	struct cpufreq_frequency_table ftbl[B6CF_CLUSTERS][B6CF_NR_OPP + 1];
	u8 pmic[B6CF_CLUSTERS][B6CF_NR_OPP];	/* VPROC steps in use (signoff or loaded per-chip values) */
	bool volt_loaded[B6CF_CLUSTERS];
	unsigned int volt_live[B6CF_CLUSTERS];	/* updates from b6-eem */
	struct dentry *dir;
};

static struct b6cf *b6cf;

static irqreturn_t b6cf_mbox2_irq(int irq, void *data)
{
	struct b6cf *c = data;
	u32 v = readl(c->mbox2_ctrl + MBOX_OUT_IRQ);

	if (!v)
		return IRQ_NONE;
	writel(v, c->mbox2_ctrl + MBOX_OUT_IRQ);	/* write 1 to clear, as the stock sspm_mbox_irq_handler */
	atomic_inc(&c->notices);
	return IRQ_HANDLED;
}

/* One polled IPI on pin CPU_DVFS; returns the ack value (>= 0 ok) or -errno. Caller holds c->lock. */
static int b6cf_ipi(struct b6cf *c, u32 cmd, u32 a0, u32 a1, u32 a2)
{
	u32 buf[4] = { cmd, a0, a1, a2 }, v;
	int i, ret;

	c->ipi_last_cmd = cmd;
	c->ipi_count++;
	if (readl(c->mbox0_ctrl + MBOX_OUT_IRQ) & MBOX_BIT_DVFS) {
		ret = -EBUSY;	/* stock: "out_irq is not clear", not sent */
		goto out;
	}
	for (i = 0; i < 4; i++)
		writel(buf[i], c->mbox0 + 4 * (MBOX_SLOT_DVFS + i));
	writel(MBOX_BIT_DVFS, c->mbox0_ctrl + MBOX_IN_IRQ);
	ret = readl_poll_timeout(c->mbox0_ctrl + MBOX_OUT_IRQ, v, v & MBOX_BIT_DVFS, 10, 200000);
	if (ret)
		goto out;
	writel(MBOX_BIT_DVFS, c->mbox0_ctrl + MBOX_OUT_IRQ);
	c->ipi_last_ack = readl(c->mbox0 + 4 * MBOX_SLOT_DVFS);
	ret = (s32)c->ipi_last_ack < 0 ? -EIO : 0;
out:
	c->ipi_last_ret = ret;
	if (ret) {
		c->ipi_errors++;
		dev_err(c->dev, "IPI cmd %u (%u %u %u) failed: %d (ack %#x)\n", cmd, a0, a1, a2, ret, c->ipi_last_ack);
	}
	return ret;
}

static void b6cf_csram_init(struct b6cf *c)
{
	unsigned int d, i, w;

	/* stock init_cpuhvfs_debug_repo */
	writel(CS_GUARD0, c->csram + 0x0);
	writel(CS_GUARD1, c->csram + 0x4);
	writel(CS_GUARD0, c->csram + 0x8);
	writel(CS_GUARD1, c->csram + 0xc);
	for (i = CS_DATA_S; i < CS_SIZE; i += 4)
		writel(0, c->csram + i);
	writel(CS_GUARD0, c->csram + CS_DATA_S);
	/* PPM limits: limit = top (also enforced by the SSPM), base = slowest; stock: 0 / 15 */
	for (d = 0; d < B6CF_CLUSTERS; d++)
		writel(c->top << 16 | (B6CF_NR_OPP - 1), c->csram + CS_PPM_LIMIT + 4 * d);
	/* Requests before INIT: the current LK speed region (L 1484 MHz, LL 948 MHz), not the zeroed index 0 */
	c->req[0] = 10;
	c->req[1] = 9;
	for (d = 0; d < B6CF_CLUSTERS; d++)
		writel(c->req[d], c->csram + CS_REQ + 4 * d);

	/* stock cpuhvfs_pvt_tbl_create */
	for (i = CS_TBL_S; i < CS_TBL_E; i += 4)
		writel(0, c->csram + i);
	for (d = 0; d < B6CF_DOMAINS; d++) {
		w = CS_TBL_S / 4 + d * CS_DOMAIN_WORDS;
		for (i = 0; i < B6CF_NR_OPP; i++) {
			const struct b6cf_opp *o = &b6cf_tbl[d][i];

			u32 pmic = d < B6CF_CLUSTERS ? c->pmic[d][i] : o->pmic;

			writel(pmic << 16 | o->mhz, c->csram + 4 * (w + i));
			writel((u32)o->clkdiv << 16 | o->postdiv, c->csram + 4 * (w + B6CF_NR_OPP + i));
		}
		writel(0xffffffff, c->csram + 4 * (w + 2 * B6CF_NR_OPP));
	}
	mb();	/* SRAM written before the IPI */
}

static int b6cf_cluster(unsigned int cpu)
{
	return cpu / B6CF_CPUS_PER_CLUSTER;
}

static int b6cf_cpu_init(struct cpufreq_policy *policy)
{
	struct b6cf *c = b6cf;
	int cl = b6cf_cluster(policy->cpu), first = cl * B6CF_CPUS_PER_CLUSTER, i, ret;

	if (cl >= B6CF_CLUSTERS)
		return -ENODEV;
	for (i = first; i < first + B6CF_CPUS_PER_CLUSTER; i++)
		cpumask_set_cpu(i, policy->cpus);
	policy->freq_table = c->ftbl[cl];
	policy->cpuinfo.transition_latency = 1000 * NSEC_PER_USEC;	/* stock DT dvfsp rise time 1000 us */
	policy->driver_data = (void *)(long)cl;
	mutex_lock(&c->lock);
	ret = b6cf_ipi(c, IPI_CLUSTER_ON_OFF, cl, 1, 0);
	mutex_unlock(&c->lock);
	return ret;
}

static int b6cf_cluster_state(struct cpufreq_policy *policy, u32 on)
{
	struct b6cf *c = b6cf;
	int ret;

	mutex_lock(&c->lock);
	ret = b6cf_ipi(c, IPI_CLUSTER_ON_OFF, (long)policy->driver_data, on, 0);
	mutex_unlock(&c->lock);
	return ret;
}

static int b6cf_cpu_online(struct cpufreq_policy *policy)
{
	return b6cf_cluster_state(policy, 1);
}

static int b6cf_cpu_offline(struct cpufreq_policy *policy)
{
	return b6cf_cluster_state(policy, 0);	/* stock: CPUFREQ_CPU_DOWN_PREPARE of the cluster's last CPU */
}

static void b6cf_cpu_exit(struct cpufreq_policy *policy)
{
	b6cf_cluster_state(policy, 0);
}

static int b6cf_target_index(struct cpufreq_policy *policy, unsigned int index)
{
	struct b6cf *c = b6cf;
	int cl = (long)policy->driver_data;
	unsigned int opp;

	/* compact table: entry i = OPP top + i (driver_data); OPPs above top never appear */
	if (index >= B6CF_NR_OPP - c->top)
		return -EINVAL;
	opp = c->ftbl[cl][index].driver_data;
	if (opp < c->top || opp >= B6CF_NR_OPP)
		return -EINVAL;
	WRITE_ONCE(c->req[cl], opp);
	writel(opp, c->csram + CS_REQ + 4 * cl);	/* stock cpuhvfs_set_dvfs */
	return 0;
}

static unsigned int b6cf_get(unsigned int cpu)
{
	struct b6cf *c = b6cf;
	int cl = b6cf_cluster(cpu);

	if (!c || cl >= B6CF_CLUSTERS)
		return 0;
	return b6cf_tbl[cl][READ_ONCE(c->req[cl])].mhz * 1000;
}

/*
 * Energy model for the scheduler (energy-aware placement, as stock's EAS): active power per OPP by the
 * kernel's usual formula P = C * V^2 * f, with stock's dynamic-power-coefficient of the cluster (DT: 275 for
 * cpu0-3, 85 for cpu4-7) and the VPROC voltages in use (signoff, or the per-chip table loaded before the
 * start). Both clusters share VPROC: the rail follows the higher request, which a per-cluster model cannot
 * express; the model is a little optimistic for the cluster that asks for less.
 */
static int b6cf_active_power(struct device *dev, unsigned long *uw, unsigned long *khz)
{
	struct b6cf *c = b6cf;
	int cl = b6cf_cluster(dev->id), i;
	u32 coeff = 0, mv;
	u64 p;

	if (cl >= B6CF_CLUSTERS || of_property_read_u32(dev->of_node, "dynamic-power-coefficient", &coeff) || !coeff)
		return -EINVAL;
	for (i = B6CF_NR_OPP - 1; i > (int)c->top; i--)		/* slowest allowed OPP that reaches *khz */
		if (b6cf_tbl[cl][i].mhz * 1000UL >= *khz)
			break;
	mv = (518750 + 6250 * c->pmic[cl][i]) / 1000;
	p = (u64)coeff * mv * mv * b6cf_tbl[cl][i].mhz;	/* mW * 1e9 */
	*uw = div_u64(p, 1000000);
	*khz = b6cf_tbl[cl][i].mhz * 1000UL;
	return 0;
}

static void b6cf_register_em(struct cpufreq_policy *policy)
{
	struct em_data_callback cb = EM_DATA_CB(b6cf_active_power);
	struct device *dev = get_cpu_device(policy->cpu);
	int ret;

	if (!dev)
		return;
	ret = em_dev_register_perf_domain(dev, B6CF_NR_OPP - b6cf->top, &cb, policy->cpus, true);
	if (ret && ret != -EEXIST)
		dev_warn(b6cf->dev, "energy model for cpu%u: %d\n", policy->cpu, ret);
}

static struct cpufreq_driver b6cf_driver = {
	.name		= "b6-cpufreq",
	.flags		= CPUFREQ_NEED_INITIAL_FREQ_CHECK | CPUFREQ_IS_COOLING_DEV,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= b6cf_target_index,
	.get		= b6cf_get,
	.init		= b6cf_cpu_init,
	.exit		= b6cf_cpu_exit,
	.online		= b6cf_cpu_online,
	.offline	= b6cf_cpu_offline,
	.register_em	= b6cf_register_em,
};

/* 0 when this chip is of the bin the table was made for */
int b6cf_check_bin(void)
{
	u32 bin;
	int ret;

	if (!b6cf)
		return -ENODEV;
	ret = nvmem_cell_read_u32(b6cf->dev, "speed-bin", &bin);
	if (ret) {
		dev_err(b6cf->dev, "speed bin not readable (%d): not started\n", ret);
		return ret;
	}
	if (bin != B6CF_SPEED_BIN) {
		dev_err(b6cf->dev, "speed bin 0x%x has no table here: not started\n", bin);
		return -ENODEV;
	}
	return 0;
}

static int b6cf_start(struct b6cf *c, unsigned int top)
{
	unsigned int cl, i;
	int ret;

	ret = b6cf_check_bin();
	if (ret)
		return ret;
	mutex_lock(&c->lock);
	if (c->started) {
		mutex_unlock(&c->lock);
		return -EALREADY;
	}
	c->top = top;
	for (cl = 0; cl < B6CF_CLUSTERS; cl++) {
		/*
		 * Only the allowed OPPs, fastest first, no CPUFREQ_ENTRY_INVALID: cpufreq_cooling indexes the
		 * table by cooling state (#120: invalid leading entries made every cooling state a no-op).
		 */
		for (i = 0; i < B6CF_NR_OPP - top; i++) {
			c->ftbl[cl][i].driver_data = top + i;
			c->ftbl[cl][i].frequency = b6cf_tbl[cl][top + i].mhz * 1000;
		}
		c->ftbl[cl][i].frequency = CPUFREQ_TABLE_END;
	}
	b6cf_csram_init(c);
	ret = b6cf_ipi(c, IPI_INIT_PTBL, 0, 0, 0);
	if (!ret)
		ret = b6cf_ipi(c, IPI_INIT, 0, 0, 0);
	if (!ret) {
		writel(1, c->csram + CS_SCHED_DIS);	/* stock: cpuhvfs_set_sched_dvfs_disable(1) */
		c->started = true;
	}
	mutex_unlock(&c->lock);
	if (ret)
		return ret;
	dev_info(c->dev, "SSPM DVFS started, top OPP %u (L %u MHz, LL %u MHz)\n", top, b6cf_tbl[0][top].mhz,
		 b6cf_tbl[1][top].mhz);
	ret = cpufreq_register_driver(&b6cf_driver);
	if (ret)
		dev_err(c->dev, "cpufreq_register_driver: %d\n", ret);
	else
		c->registered = true;
	return ret;
}

static ssize_t b6cf_start_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	char buf[32];
	unsigned int top = B6CF_TOP_DEFAULT;
	int ret;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	ret = sscanf(buf, "start %u", &top);
	if (ret < 0 || (ret == 0 && strncmp(buf, "start", 5)))
		return -EINVAL;
	if (top >= B6CF_NR_OPP)
		return -EINVAL;
	ret = b6cf_start(b6cf, top);
	return ret ? ret : len;
}

/* the rules for every voltage table: first refused OPP, or -1 */
static int b6cf_volt_bad(unsigned int cl, const unsigned int *v)
{
	int i;

	for (i = 0; i < B6CF_NR_OPP; i++)
		if (v[i] > b6cf_tbl[cl][i].pmic + B6CF_PMIC_EEM_CAP || v[i] > B6CF_PMIC_MAX || v[i] < B6CF_PMIC_MIN ||
		    (i && v[i] > v[i - 1]))
			return i;
	return -1;
}

bool b6cf_started(void)
{
	return b6cf && b6cf->started;
}

unsigned int b6cf_signoff_step(unsigned int cluster, unsigned int opp)
{
	return b6cf_tbl[cluster][opp].pmic;
}

unsigned int b6cf_opp_mhz(unsigned int cluster, unsigned int opp)
{
	return b6cf_tbl[cluster][opp].mhz;
}

/*
 * Voltage tracking (b6-eem.c), stock cpuhvfs_update_volt: the VPROC step of every OPP in the CSRAM table, then
 * the cluster's flag; the SSPM takes the table from there. Before the start only stored (written with the table).
 */
int b6cf_update_volt(unsigned int cluster, const u8 *steps)
{
	struct b6cf *c = b6cf;
	unsigned int v[B6CF_NR_OPP], i, w;

	if (!c || cluster >= B6CF_CLUSTERS)
		return -ENODEV;
	for (i = 0; i < B6CF_NR_OPP; i++)
		v[i] = steps[i];
	if (b6cf_volt_bad(cluster, v) >= 0)
		return -ERANGE;
	mutex_lock(&c->lock);
	for (i = 0; i < B6CF_NR_OPP; i++)
		c->pmic[cluster][i] = v[i];
	c->volt_live[cluster]++;
	if (c->started) {
		w = CS_TBL_S / 4 + cluster * CS_DOMAIN_WORDS;
		for (i = 0; i < B6CF_NR_OPP; i++)
			writel(v[i] << 16 | (readl(c->csram + 4 * (w + i)) & 0xffff), c->csram + 4 * (w + i));
		writel(1, c->csram + CS_EEM + 4 * cluster);
	}
	mutex_unlock(&c->lock);
	return 0;
}

/* "L s0 .. s15" or "LL s0 .. s15": per-chip VPROC steps for one cluster, only before start */
static ssize_t b6cf_volt_write(struct file *f, const char __user *ubuf, size_t len, loff_t *ppos)
{
	struct b6cf *c = b6cf;
	unsigned int v[B6CF_NR_OPP];
	char buf[160], name[4];
	int cl, n, i, ret = len;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	n = sscanf(buf, "%3s %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u", name, &v[0], &v[1], &v[2], &v[3],
		   &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10], &v[11], &v[12], &v[13], &v[14], &v[15]);
	if (n != 1 + B6CF_NR_OPP)
		return -EINVAL;
	if (!strcmp(name, "L"))
		cl = 0;
	else if (!strcmp(name, "LL"))
		cl = 1;
	else
		return -EINVAL;
	i = b6cf_volt_bad(cl, v);
	if (i >= 0) {
		dev_err(c->dev, "volt %s: OPP %u step %u refused (signoff %u + %u, range %u-%u)\n", name, i,
			v[i], b6cf_tbl[cl][i].pmic, B6CF_PMIC_EEM_CAP, B6CF_PMIC_MIN, B6CF_PMIC_MAX);
		return -ERANGE;
	}
	mutex_lock(&c->lock);
	if (c->started) {
		ret = -EBUSY;
	} else {
		for (i = 0; i < B6CF_NR_OPP; i++)
			c->pmic[cl][i] = v[i];
		c->volt_loaded[cl] = true;
		dev_info(c->dev, "volt %s: per-chip table loaded (OPP 0 %u mV, OPP 15 %u mV; signoff %u/%u mV)\n",
			 name, B6CF_PMIC_UV(v[0]) / 1000, B6CF_PMIC_UV(v[15]) / 1000,
			 B6CF_PMIC_UV(b6cf_tbl[cl][0].pmic) / 1000, B6CF_PMIC_UV(b6cf_tbl[cl][15].pmic) / 1000);
	}
	mutex_unlock(&c->lock);
	return ret;
}

static ssize_t b6cf_volt_read(struct file *f, char __user *ubuf, size_t len, loff_t *ppos)
{
	struct b6cf *c = b6cf;
	char out[512];
	int n = 0, cl, i;

	for (cl = 0; cl < B6CF_CLUSTERS; cl++) {
		n += scnprintf(out + n, sizeof(out) - n, "%s %s", cl ? "LL" : "L",
			       c->volt_live[cl] ? "eem" : c->volt_loaded[cl] ? "per-chip" : "signoff");
		for (i = 0; i < B6CF_NR_OPP; i++)
			n += scnprintf(out + n, sizeof(out) - n, " %u", c->pmic[cl][i]);
		n += scnprintf(out + n, sizeof(out) - n, "\n");
	}
	return simple_read_from_buffer(ubuf, len, ppos, out, n);
}

static const struct file_operations b6cf_volt_fops = {
	.owner = THIS_MODULE,
	.read = b6cf_volt_read,
	.write = b6cf_volt_write,
	.llseek = default_llseek,
};

static const struct file_operations b6cf_start_fops = {
	.owner = THIS_MODULE,
	.write = b6cf_start_write,
	.llseek = noop_llseek,
};

static ssize_t b6cf_state_read(struct file *f, char __user *ubuf, size_t len, loff_t *ppos)
{
	struct b6cf *c = b6cf;
	char out[768];
	int n = 0, d;
	u32 v;

	n += scnprintf(out + n, sizeof(out) - n, "started %d registered %d top %u\n", c->started, c->registered,
		       c->top);
	for (d = 0; d < B6CF_DOMAINS; d++) {
		v = readl(c->csram + CS_CUR_FREQ + 4 * d);
		n += scnprintf(out + n, sizeof(out) - n, "domain %d: req %d sspm_cur %u (%u MHz) ppm %08x\n", d,
			       d < B6CF_CLUSTERS ? c->req[d] : -1, v, v < B6CF_NR_OPP ? b6cf_tbl[d][v].mhz : 0,
			       d < B6CF_CLUSTERS ? readl(c->csram + CS_PPM_LIMIT + 4 * d) : 0);
	}
	n += scnprintf(out + n, sizeof(out) - n, "sspm vproc %u0 uV vsram %u0 uV\n",
		       readl(c->csram + CS_CUR_VPROC), readl(c->csram + CS_CUR_VPROC + 4));
	n += scnprintf(out + n, sizeof(out) - n, "ipi count %u errors %u last cmd %d ret %d ack %#x\n",
		       c->ipi_count, c->ipi_errors, c->ipi_last_cmd, c->ipi_last_ret, c->ipi_last_ack);
	n += scnprintf(out + n, sizeof(out) - n, "mbox0 out_irq %#x mbox2 out_irq %#x notices %d\n",
		       readl(c->mbox0_ctrl + MBOX_OUT_IRQ), readl(c->mbox2_ctrl + MBOX_OUT_IRQ),
		       atomic_read(&c->notices));
	return simple_read_from_buffer(ubuf, len, ppos, out, n);
}

static const struct file_operations b6cf_state_fops = {
	.owner = THIS_MODULE,
	.read = b6cf_state_read,
	.llseek = default_llseek,
};

/* Read-only CSRAM dump (binary, 0x1400 bytes): table, requests, SSPM state and log */
static ssize_t b6cf_csram_read(struct file *f, char __user *ubuf, size_t len, loff_t *ppos)
{
	struct b6cf *c = b6cf;
	u32 v;
	size_t done = 0;

	while (done < len && *ppos + 4 <= CS_SIZE) {
		v = readl(c->csram + (*ppos & ~3));
		if (copy_to_user(ubuf + done, &v, 4))
			return -EFAULT;
		*ppos += 4;
		done += 4;
		if (len - done < 4)
			break;
	}
	return done;
}

static const struct file_operations b6cf_csram_fops = {
	.owner = THIS_MODULE,
	.read = b6cf_csram_read,
	.llseek = default_llseek,
};

static int b6cf_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct b6cf *c;
	int irq, ret, i, j;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->dev = dev;
	mutex_init(&c->lock);
	atomic_set(&c->notices, 0);
	c->csram = devm_platform_ioremap_resource_byname(pdev, "csram");
	c->mbox0 = devm_platform_ioremap_resource_byname(pdev, "mbox0");
	c->mbox0_ctrl = devm_platform_ioremap_resource_byname(pdev, "mbox0_ctrl");
	c->mbox2_ctrl = devm_platform_ioremap_resource_byname(pdev, "mbox2_ctrl");
	if (IS_ERR(c->csram) || IS_ERR(c->mbox0) || IS_ERR(c->mbox0_ctrl) || IS_ERR(c->mbox2_ctrl))
		return -ENOMEM;
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	ret = devm_request_irq(dev, irq, b6cf_mbox2_irq, 0, "b6-cpufreq-mbox2", c);
	if (ret)
		return ret;
	for (i = 0; i < B6CF_CLUSTERS; i++)
		for (j = 0; j < B6CF_NR_OPP; j++)
			c->pmic[i][j] = b6cf_tbl[i][j].pmic;
	b6cf = c;
	c->dir = debugfs_create_dir("b6cpufreq", NULL);
	debugfs_create_file("volt", 0600, c->dir, NULL, &b6cf_volt_fops);
	debugfs_create_file("start", 0200, c->dir, NULL, &b6cf_start_fops);
	debugfs_create_file("state", 0400, c->dir, NULL, &b6cf_state_fops);
	debugfs_create_file("csram", 0400, c->dir, NULL, &b6cf_csram_fops);
	dev_info(dev, "ready (not started), mbox0 out_irq %#x mbox2 out_irq %#x\n",
		 readl(c->mbox0_ctrl + MBOX_OUT_IRQ), readl(c->mbox2_ctrl + MBOX_OUT_IRQ));
	return 0;
}

static const struct of_device_id b6cf_of_match[] = {
	{ .compatible = "b6,mt6765-sspm-dvfs" },
	{ }
};

static struct platform_driver b6cf_platform_driver = {
	.probe = b6cf_probe,
	.driver = {
		.name = "b6-cpufreq",
		.of_match_table = b6cf_of_match,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(b6cf_platform_driver);
