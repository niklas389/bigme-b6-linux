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
 * SMC IDs: MediaTek mtk_secure_api.h, SMC64 (0xC2000xxx).
 */
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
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

static int __init b6pm_init(void)
{
	b6pm_dir = debugfs_create_dir("b6pm", NULL);
	debugfs_create_file("spm", 0600, b6pm_dir, NULL, &b6pm_spm_fops);
	debugfs_create_file("clkoff", 0600, b6pm_dir, NULL, &b6pm_clk_fops);
	return 0;
}
late_initcall(b6pm_init);

MODULE_DESCRIPTION("Bigme B6 MT6765 SPM/MCDI bring-up (stock ATF calls)");
MODULE_LICENSE("GPL");
