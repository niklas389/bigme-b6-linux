// SPDX-License-Identifier: GPL-2.0
/*
 * b6regdump: read-only snapshot of the MT6765 display path registers under the stock kernel (Bigme B6, M4-1).
 *
 * Purpose (docs/m4-display-safety.md M4-1): the routing (mmsys config MOUT/SEL), mutex, RDMA0, DSI0 and MIPI-TX
 * values the stock driver uses, as the reference for the mainline MT6765 display description.
 *
 * Only readl(). Nothing is written to any register, the driver, the PMIC or a GPIO.
 * Snapshot is taken inside a kprobe on write_rdma() (the stock driver sends a frame: the display path is
 * running), once, and printed to the kernel log from a work item. Before each block is read:
 *   SPM PWR_STATUS and PWR_STATUS_2ND (0x10006180/0x184) bit 3 (DIS) set, else nothing is read at all;
 *   mmsys CG_CON0 (0x14000100, 1 = gated) clear for the block's clocks (RDMA0 bit 10; DSI0 bits 17 and 28;
 *   OVL0 bit 7; RSZ0 bit 9; SMI common bit 19, larb0 bits 19+20), else that block is skipped. mmsys config, mutex and MIPI-TX need no CG bit.
 * Parameter now=1 additionally tries a snapshot at load time (same checks). Parameter at_return=1 takes the
 * snapshot when write_rdma returns (kretprobe: after the driver configured RDMA0 for the frame) instead of entry.
 * Unload with rmmod after the dump (it also stays harmless when loaded: one snapshot only).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/io.h>
#include <linux/vmalloc.h>
#include <linux/workqueue.h>
#include <linux/atomic.h>

static bool now;
module_param(now, bool, 0444);
static bool at_return;
module_param(at_return, bool, 0444);

#define SPM_BASE	0x10006000
#define SPM_PWR_STA	0x180
#define SPM_PWR_STA2	0x184
#define DIS_BIT		BIT(3)
#define MM_CG_CON0	0x100

struct blk {
	const char *name;
	phys_addr_t pa;
	u32 len;
	u32 cg_mask;	/* CG_CON0 bits that must be 0 (clock on) */
	void __iomem *va;
};

static struct blk blks[] = {
	{ "mmsys_config", 0x14000000, 0x1000, 0 },
	{ "disp_mutex", 0x14001000, 0x400, 0 },
	{ "disp_ovl0", 0x1400b000, 0x300, BIT(7) },
	{ "disp_rdma0", 0x1400d000, 0x200, BIT(10) },
	{ "dsi0", 0x14014000, 0x400, BIT(17) | BIT(28) },
	{ "disp_rsz0", 0x14015000, 0x100, BIT(9) },
	{ "mipi_tx0", 0x11c80000, 0x400, 0 },
	/* SMI: RDMA0 memory port (larb0) physical vs. M4U mode; CG bits 19 SMI_COMMON, 20 SMI_LARB0 */
	{ "smi_common", 0x14002000, 0x400, BIT(19) },
	{ "smi_larb0", 0x14003000, 0x400, BIT(19) | BIT(20) },
	{ "smi_larb0_f00", 0x14003f00, 0x100, BIT(19) | BIT(20) },
};

static void __iomem *spm;
static u32 *snap;		/* per block: len/4 words, concatenated */
static u32 snap_sta, snap_sta2, snap_cg;
static u32 snap_done_mask;	/* bit per blks[] entry */	/* blocks read */
static atomic_t taken = ATOMIC_INIT(0);
static atomic_t hits = ATOMIC_INIT(0);
static const char *snap_src;

static size_t total_words(void)
{
	size_t n = 0, i;

	for (i = 0; i < ARRAY_SIZE(blks); i++)
		n += blks[i].len / 4;
	return n;
}

/* atomic context safe: readl only */
static void take(const char *src)
{
	size_t i, w, off = 0;

	if (atomic_cmpxchg(&taken, 0, 1) != 0)
		return;
	snap_src = src;
	snap_sta = readl(spm + SPM_PWR_STA);
	snap_sta2 = readl(spm + SPM_PWR_STA2);
	snap_done_mask = 0;
	if (!(snap_sta & DIS_BIT) || !(snap_sta2 & DIS_BIT))
		return;		/* DIS domain off: read nothing in mmsys */
	snap_cg = readl(blks[0].va + MM_CG_CON0);
	for (i = 0; i < ARRAY_SIZE(blks); i++) {
		if (!(snap_cg & blks[i].cg_mask)) {
			for (w = 0; w < blks[i].len / 4; w++)
				snap[off + w] = readl(blks[i].va + w * 4);
			snap_done_mask |= BIT(i);
		}
		off += blks[i].len / 4;
	}
}

static void print_fn(struct work_struct *w)
{
	size_t i, r, off = 0;

	pr_info("b6regdump: snapshot (%s): PWR_STATUS %08x PWR_STATUS_2ND %08x (DIS bit 3)\n",
		snap_src, snap_sta, snap_sta2);
	if (!(snap_sta & DIS_BIT) || !(snap_sta2 & DIS_BIT)) {
		pr_info("b6regdump: DIS domain off: nothing read\n");
		return;
	}
	pr_info("b6regdump: MMSYS_CG_CON0 %08x (1 = gated)\n", snap_cg);
	for (i = 0; i < ARRAY_SIZE(blks); i++) {
		const u32 *v = snap + off;

		off += blks[i].len / 4;
		if (!(snap_done_mask & BIT(i))) {
			pr_info("b6regdump: %s %pa skipped (clock gated)\n", blks[i].name, &blks[i].pa);
			continue;
		}
		pr_info("b6regdump: %s %pa len %x\n", blks[i].name, &blks[i].pa, blks[i].len);
		for (r = 0; r < blks[i].len / 4; r += 8) {
			if (!(v[r] | v[r + 1] | v[r + 2] | v[r + 3] | v[r + 4] | v[r + 5] | v[r + 6] | v[r + 7]))
				continue;	/* all-zero rows omitted */
			pr_info("b6regdump: %s +%03zx: %08x %08x %08x %08x %08x %08x %08x %08x\n", blks[i].name,
				r * 4, v[r], v[r + 1], v[r + 2], v[r + 3], v[r + 4], v[r + 5], v[r + 6], v[r + 7]);
		}
	}
	pr_info("b6regdump: done\n");
}
static DECLARE_WORK(print_work, print_fn);

static int pre_write_rdma(struct kprobe *p, struct pt_regs *regs)
{
	atomic_inc(&hits);
	if (atomic_read(&taken) == 0) {
		take("write_rdma");
		schedule_work(&print_work);
	}
	return 0;
}

static struct kprobe kp = { .symbol_name = "write_rdma", .pre_handler = pre_write_rdma };

static int ret_write_rdma(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	atomic_inc(&hits);
	if (atomic_read(&taken) == 0) {
		take("write_rdma return");
		schedule_work(&print_work);
	}
	return 0;
}

static struct kretprobe krp = { .kp.symbol_name = "write_rdma", .handler = ret_write_rdma, .maxactive = 4 };

static void unmap_all(void)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(blks); i++)
		if (blks[i].va)
			iounmap(blks[i].va);
	if (spm)
		iounmap(spm);
}

static int __init b6regdump_init(void)
{
	size_t i;
	int ret;

	snap = vzalloc(total_words() * 4);
	spm = ioremap(SPM_BASE, 0x1000);
	if (!snap || !spm)
		goto nomem;
	for (i = 0; i < ARRAY_SIZE(blks); i++) {
		blks[i].va = ioremap(blks[i].pa, blks[i].len);
		if (!blks[i].va)
			goto nomem;
	}
	ret = at_return ? register_kretprobe(&krp) : register_kprobe(&kp);
	if (ret) {
		pr_err("b6regdump: kprobe write_rdma: %d\n", ret);
		unmap_all();
		vfree(snap);
		return ret;
	}
	pr_info("b6regdump: armed (write_rdma %s); PWR_STATUS %08x %08x\n", at_return ? "return" : "entry", readl(spm + SPM_PWR_STA),
		readl(spm + SPM_PWR_STA2));
	if (now) {
		take("load");
		schedule_work(&print_work);
	}
	return 0;
nomem:
	unmap_all();
	vfree(snap);
	return -ENOMEM;
}

static void __exit b6regdump_exit(void)
{
	if (at_return)
		unregister_kretprobe(&krp);
	else
		unregister_kprobe(&kp);
	flush_work(&print_work);
	pr_info("b6regdump: unloaded (%d write_rdma hits)\n", atomic_read(&hits));
	unmap_all();
	vfree(snap);
}

module_init(b6regdump_init);
module_exit(b6regdump_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("B6 read-only MT6765 display register snapshot");
