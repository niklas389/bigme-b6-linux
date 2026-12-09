// SPDX-License-Identifier: GPL-2.0
/*
 * b6wlanregs: read-only snapshot of the WiFi MAC queue registers under the stock kernel (Bigme B6, W4b).
 *
 * Purpose (docs/wifi-mainline.md W4b): on mainline the arbiter never starts the WMM-0 AC queues (TQSW0 = 0);
 * the same blocks read on V1 while connected show the state the stock driver/firmware reaches.
 * Only readl() of the WiFi block (0x18000000, 1 MB, as the stock DT): PLE, ARB, DMA scheduler, PSE, AGG, TMAC,
 * WTBL-on control (bus offsets as gen4m HAL_MCR_RD and mt76's MT7663 map; unimplemented
 * addresses read 0xdeadbeef). The WTBL entries (0x30000) are deliberately not read: they hold the keys. Nothing is written.
 * The reads happen inside a kprobe on gen4m's nicTxMsduQueueMthread, which hif_thread calls with driver own
 * held (wlanAcquirePowerControl): the chip is awake, the bus does not stall. `count` snapshots, at least
 * 500 ms apart; printed from a work item. Unload with rmmod afterwards.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/io.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/slab.h>

static char *sym = "nicTxMsduQueueMthread";
module_param(sym, charp, 0444);
static int count = 3;
module_param(count, int, 0444);

#define WIFI_BASE	0x18000000
#define WIFI_LEN	0x100000

static const struct { const char *name; u32 off, len; } blk[] = {
	{ "ple", 0x8000, 0x400 },
	{ "arb", 0x20c00, 0x200 },
	{ "dmashdl", 0x6000, 0x100 },
	{ "pse", 0xc000, 0x400 },
	{ "agg", 0x22000, 0x200 },
	{ "tmac", 0x24000, 0x200 },
	{ "wtblon", 0x29000, 0x100 },
	{ "cfg", 0x20000, 0x100 },	/* LMAC config (mt76 MT7663 map MT_CFG_BASE) */
	{ "rmac", 0x25000, 0x200 },	/* RX MAC: RX filter (RFCR), MIB */
	{ "wfdma", 0x27000, 0x100 },	/* WF DMA: DCR0 (max RX length, de-A-MSDU, header translation), RCFR0 */
};
#define NWORDS		((0x400 + 0x200 + 0x100 + 0x400 + 0x200 + 0x200 + 0x100 + 0x100 + 0x200 + 0x100) / 4)
#define MAXSNAP		8

static void __iomem *base;
static u32 (*snap)[NWORDS];
static unsigned long snap_t[MAXSNAP];
static int nsnap;
static unsigned long next_ok;
static DEFINE_SPINLOCK(lock);

static void print_work_fn(struct work_struct *w);
static DECLARE_WORK(print_work, print_work_fn);

static int pre(struct kprobe *p, struct pt_regs *regs)
{
	unsigned long flags;
	int b, i, k = 0;

	spin_lock_irqsave(&lock, flags);
	if (nsnap >= count || time_before(jiffies, next_ok)) {
		spin_unlock_irqrestore(&lock, flags);
		return 0;
	}
	for (b = 0; b < ARRAY_SIZE(blk); b++)
		for (i = 0; i < blk[b].len; i += 4)
			snap[nsnap][k++] = readl(base + blk[b].off + i);
	snap_t[nsnap] = jiffies;
	nsnap++;
	next_ok = jiffies + msecs_to_jiffies(500);
	spin_unlock_irqrestore(&lock, flags);
	if (nsnap == count)
		schedule_work(&print_work);
	return 0;
}

static struct kprobe kp = { .pre_handler = pre };

static void print_work_fn(struct work_struct *w)
{
	int s, b, i, k;

	for (s = 0; s < nsnap; s++) {
		k = 0;
		for (b = 0; b < ARRAY_SIZE(blk); b++)
			for (i = 0; i < blk[b].len; i += 32, k += 8)
				pr_info("b6wlanregs %d %s %05x: %08x %08x %08x %08x %08x %08x %08x %08x\n", s, blk[b].name,
					blk[b].off + i, snap[s][k], snap[s][k + 1], snap[s][k + 2], snap[s][k + 3],
					snap[s][k + 4], snap[s][k + 5], snap[s][k + 6], snap[s][k + 7]);
	}
	pr_info("b6wlanregs: %d snapshots done\n", nsnap);
}

static int __init b6wlanregs_init(void)
{
	int ret;

	if (count < 1 || count > MAXSNAP)
		return -EINVAL;
	snap = kcalloc(MAXSNAP, sizeof(*snap), GFP_KERNEL);
	if (!snap)
		return -ENOMEM;
	base = ioremap(WIFI_BASE, WIFI_LEN);
	if (!base) {
		kfree(snap);
		return -ENOMEM;
	}
	kp.symbol_name = sym;
	ret = register_kprobe(&kp);
	if (ret) {
		pr_err("b6wlanregs: kprobe %s: %d\n", sym, ret);
		iounmap(base);
		kfree(snap);
		return ret;
	}
	pr_info("b6wlanregs: waiting in %s for %d snapshots\n", sym, count);
	return 0;
}

static void __exit b6wlanregs_exit(void)
{
	unregister_kprobe(&kp);
	cancel_work_sync(&print_work);
	iounmap(base);
	kfree(snap);
}

module_init(b6wlanregs_init);
module_exit(b6wlanregs_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Bigme B6: read-only WiFi MAC queue register snapshot (stock kernel)");
