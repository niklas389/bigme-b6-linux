// SPDX-License-Identifier: GPL-2.0
/*
 * b6mcdi: read-only snapshot of the MT6765 low-power controller state under the stock kernel (Bigme B6,
 * docs/power-mainline.md): the reference for the mainline MCDI/SPM bring-up.
 *
 * Only readl() on always-on blocks. Nothing is written to any register; no SMC, no mailbox write.
 * debugfs b6mcdi/snap: every read takes a new snapshot of
 *   SSPM mailbox 3 (MCDI, 0x10480000, slots 0-17: stock mcdi/mt6765/mtk_mcdi_reg.h),
 *   SPM 0x10006000 0x000-0x7ff (power status, SPMC/PCM registers),
 *   MCUCFG 0x10200000 0x000-0xbff (CPU subsystem config, DCM),
 *   DVFSRC 0x10012000 0x000-0x6ff (the stock dvfsrc driver's init table and state),
 *   SSPM mailbox 0 (0x10450000, slots 0-31: send pins, CPU DVFS at slot 3) and its IN/OUT_IRQ (0x10451000),
 *   SSPM mailbox 2 (0x10470000, slots 0-31: receive pins) and its IN/OUT_IRQ (0x10471000)
 *   (stock sspm/mt6765 sspm_ipi_mbox_layout.h, sspm_define.h; cpufreq hybrid DVFS, docs/power-mainline.md).
 * debugfs b6mcdi/stat: N=2000 samples of mailbox slots 8 (CPU/cluster power status) and 9 (action state),
 * 50 us apart, as a value histogram (the MCDI controller changes them while cores idle).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

struct blk {
	const char *name;
	phys_addr_t pa;
	u32 len;
	void __iomem *va;
};

static struct blk blks[] = {
	{ "sspm_mbox3", 0x10480000, 18 * 4 },
	{ "spm", 0x10006000, 0x800 },
	{ "mcucfg", 0x10200000, 0xc00 },
	{ "dvfsrc", 0x10012000, 0x700 },
	{ "sspm_mbox0", 0x10450000, 32 * 4 },
	{ "sspm_mbox0_ctrl", 0x10451000, 8 },
	{ "sspm_mbox2", 0x10470000, 32 * 4 },
	{ "sspm_mbox2_ctrl", 0x10471000, 8 },
};

static struct dentry *dir;

static ssize_t snap_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	size_t sz = 64 * 1024, n = 0;
	char *b;
	ssize_t r;
	int i;
	u32 o;

	/* regenerated for every chunk (cat reads 4 KiB at a time): values of later chunks are a few us newer */
	b = kmalloc(sz, GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(blks); i++)
		for (o = 0; o < blks[i].len; o += 4)
			n += scnprintf(b + n, sz - n, "%08llx: %08x\n", (unsigned long long)blks[i].pa + o,
				       readl(blks[i].va + o));
	r = simple_read_from_buffer(ubuf, len, pos, b, n);
	kfree(b);
	return r;
}

#define NSAMP 2000
#define NVAL 16

static ssize_t stat_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	u32 val[2][NVAL] = { { 0 } }, cnt[2][NVAL] = { { 0 } };
	int used[2] = { 0, 0 }, other[2] = { 0, 0 };
	char b[1024];
	size_t n = 0;
	int s, k, j;

	if (*pos)
		return 0;
	for (s = 0; s < NSAMP; s++) {
		for (k = 0; k < 2; k++) {
			u32 v = readl(blks[0].va + 4 * (8 + k));

			for (j = 0; j < used[k] && val[k][j] != v; j++)
				;
			if (j < used[k])
				cnt[k][j]++;
			else if (used[k] < NVAL) {
				val[k][used[k]] = v;
				cnt[k][used[k]++] = 1;
			} else
				other[k]++;
		}
		udelay(50);
	}
	for (k = 0; k < 2; k++) {
		n += scnprintf(b + n, sizeof(b) - n, "slot %d:", 8 + k);
		for (j = 0; j < used[k]; j++)
			n += scnprintf(b + n, sizeof(b) - n, " %x=%u", val[k][j], cnt[k][j]);
		n += scnprintf(b + n, sizeof(b) - n, " other=%d\n", other[k]);
	}
	return simple_read_from_buffer(ubuf, len, pos, b, n);
}

static const struct file_operations snap_fops = { .owner = THIS_MODULE, .read = snap_read };
static const struct file_operations stat_fops = { .owner = THIS_MODULE, .read = stat_read };

static int __init b6mcdi_init(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(blks); i++) {
		blks[i].va = ioremap(blks[i].pa, blks[i].len);
		if (!blks[i].va)
			goto fail;
	}
	dir = debugfs_create_dir("b6mcdi", NULL);
	debugfs_create_file("snap", 0400, dir, NULL, &snap_fops);
	debugfs_create_file("stat", 0400, dir, NULL, &stat_fops);
	return 0;
fail:
	while (i--)
		iounmap(blks[i].va);
	return -ENOMEM;
}

static void __exit b6mcdi_exit(void)
{
	int i;

	debugfs_remove_recursive(dir);
	for (i = 0; i < ARRAY_SIZE(blks); i++)
		iounmap(blks[i].va);
}

module_init(b6mcdi_init);
module_exit(b6mcdi_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("B6 read-only MCDI/SPM/MCUCFG snapshot");
