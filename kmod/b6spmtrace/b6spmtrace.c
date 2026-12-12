// SPDX-License-Identifier: GPL-2.0
/*
 * b6spmtrace: read-only trace of the stock SPM suspend on the Bigme B6 (stock kernel 4.19.191, V1).
 *
 * Purpose (docs/power-mainline.md "SPM suspend"): record exactly what the stock kernel passes to the ATF and the
 * SSPM for one system sleep, so the mainline driver sends the same:
 *   IPI   sspm_ipi_send_sync(mid, opts, buf, len, retbuf, retlen) for mid 6 (IPI_ID_SPM_SUSPEND): 8 words
 *   NOTE  spm_go_to_sleep (window opens), mtk_spm_irq_backup, mtk_enter_idle_state(mode),
 *         arm_cpuidle_suspend(index), psci_cpu_suspend_enter(index), __spm_get_wakeup_status (window closes)
 *   WDT   TOPRGU 0x10007000, 16 words, read at mtk_spm_irq_backup (after the watchdog's SPM-WDT setup) and at
 *         __spm_get_wakeup_status (after the wake)
 *
 * No probe on __arm_smccc_smc: 4.19 arm64 kprobes single-step in hardware, and the PSCI CPU_SUSPEND SMC runs
 * inside cpu_suspend() with debug exceptions masked (the step would never fire). The SPM SiP arguments are known
 * from the source and V1's "[SPM]" kernel log; the PSCI power_state is the DT idle state "suspend" (0x01010005).
 *
 * It only observes: kprobe pre-handlers copy arguments (probe_kernel_read for buffers) and read TOPRGU through a
 * read-only ioremap. Nothing is written to any device.
 *
 * debugfs /sys/kernel/debug/b6spmtrace/
 *   events  one line per event: "<ns> <TYPE> ..."
 *   ctl     "clear"; read = event count and probe state ("!" = probe not registered)
 *   regs    TOPRGU words 0-15 now (baseline for the WDT events), then
 *           SSPM mailbox 1 (0x10460000, slots 0-15) and its IRQ registers (0x10461000 IN, +4 OUT), read only:
 *           the SPM_SUSPEND pin's slots keep the last command and the SSPM's ack
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/vmalloc.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/io.h>

#define NEV	4096
#define NDATA	64
#define TOPRGU_BASE	0x10007000
#define TOPRGU_WORDS	16

enum { E_IPI, E_NOTE, E_WDT };
static const char *const ev_name[] = { "IPI", "NOTE", "WDT" };

struct ev {
	u64 ns;
	u32 type, len, cpu;
	u64 a[6];
	char s[32];
	u8 data[NDATA];
};

static struct ev *evs;
static unsigned int ev_n;
static DEFINE_SPINLOCK(ev_lock);
static bool window;
static void __iomem *toprgu, *mbox1, *mbox1_ctrl;

static void log_ev(u32 type, const u64 *a, int na, const void *buf, u32 len, bool kbuf, const char *s)
{
	unsigned long fl;
	struct ev *e;
	int i;

	spin_lock_irqsave(&ev_lock, fl);
	e = &evs[ev_n % NEV];
	memset(e, 0, sizeof(*e));
	e->ns = ktime_get_mono_fast_ns();	/* safe while timekeeping is suspended */
	e->type = type;
	e->cpu = raw_smp_processor_id();
	for (i = 0; i < na && i < 6; i++)
		e->a[i] = a[i];
	e->len = len;
	if (buf && len) {
		len = min_t(u32, len, NDATA);
		if (!kbuf)
			memcpy(e->data, buf, len);
		else if (probe_kernel_read(e->data, buf, len))
			e->len = 0x80000000u;
	}
	if (s)
		strlcpy(e->s, s, sizeof(e->s));
	ev_n++;
	spin_unlock_irqrestore(&ev_lock, fl);
}

#define X(n) (regs->regs[n])

static int h_ipi(struct kprobe *p, struct pt_regs *regs)
{
	u64 a[4] = { X(0), X(1), X(3), X(5) };	/* mid, opts, len (words), retlen */

	if (X(0) == 6)
		log_ev(E_IPI, a, 4, (void *)X(2), min_t(u64, X(3), 16) * 4, true, NULL);
	return 0;
}

static void wdt_snap(const char *why)
{
	u32 w[TOPRGU_WORDS];
	int i;

	if (!toprgu)
		return;
	for (i = 0; i < TOPRGU_WORDS; i++)
		w[i] = readl(toprgu + 4 * i);
	log_ev(E_WDT, NULL, 0, w, sizeof(w), false, why);
}

static int h_sleep(struct kprobe *p, struct pt_regs *regs)
{
	WRITE_ONCE(window, true);
	log_ev(E_NOTE, NULL, 0, NULL, 0, false, "spm_go_to_sleep");
	return 0;
}

static int h_irqbk(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(E_NOTE, NULL, 0, NULL, 0, false, "mtk_spm_irq_backup");
	wdt_snap("before sleep");
	return 0;
}

static int h_idle(struct kprobe *p, struct pt_regs *regs)
{
	u64 a[1] = { X(0) };

	if (READ_ONCE(window))
		log_ev(E_NOTE, a, 1, NULL, 0, false, "mtk_enter_idle_state");
	return 0;
}

static int h_cpuidle(struct kprobe *p, struct pt_regs *regs)
{
	u64 a[1] = { X(0) };

	if (READ_ONCE(window))
		log_ev(E_NOTE, a, 1, NULL, 0, false, "arm_cpuidle_suspend");
	return 0;
}

static int h_psci(struct kprobe *p, struct pt_regs *regs)
{
	u64 a[1] = { X(0) };

	if (READ_ONCE(window))
		log_ev(E_NOTE, a, 1, NULL, 0, false, "psci_cpu_suspend_enter");
	return 0;
}

static int h_wake(struct kprobe *p, struct pt_regs *regs)
{
	if (!READ_ONCE(window))
		return 0;
	wdt_snap("after wake");
	log_ev(E_NOTE, NULL, 0, NULL, 0, false, "__spm_get_wakeup_status");
	WRITE_ONCE(window, false);
	return 0;
}

static struct kprobe kps[] = {
	{ .symbol_name = "sspm_ipi_send_sync", .pre_handler = h_ipi },
	{ .symbol_name = "spm_go_to_sleep", .pre_handler = h_sleep },
	{ .symbol_name = "mtk_spm_irq_backup", .pre_handler = h_irqbk },
	{ .symbol_name = "mtk_enter_idle_state", .pre_handler = h_idle },
	{ .symbol_name = "arm_cpuidle_suspend", .pre_handler = h_cpuidle },
	{ .symbol_name = "psci_cpu_suspend_enter", .pre_handler = h_psci },
	{ .symbol_name = "__spm_get_wakeup_status", .pre_handler = h_wake },
};
static bool kp_ok[ARRAY_SIZE(kps)];

static void *ev_start(struct seq_file *m, loff_t *pos)
{
	unsigned int n = READ_ONCE(ev_n), first = n > NEV ? n - NEV : 0;

	return first + *pos < n ? (void *)(uintptr_t)(first + *pos + 1) : NULL;
}
static void *ev_next(struct seq_file *m, void *v, loff_t *pos)
{
	++*pos;
	return ev_start(m, pos);
}
static void ev_stop(struct seq_file *m, void *v) {}

static int ev_show(struct seq_file *m, void *v)
{
	unsigned int idx = (uintptr_t)v - 1;
	struct ev e;
	u32 i, n;

	spin_lock_irq(&ev_lock);
	e = evs[idx % NEV];
	spin_unlock_irq(&ev_lock);
	seq_printf(m, "%llu cpu%u %s", e.ns, e.cpu, ev_name[e.type]);
	switch (e.type) {
	case E_IPI:
		seq_printf(m, " mid %llu opts 0x%llx len %llu retlen %llu |", e.a[0], e.a[1], e.a[2], e.a[3]);
		break;
	case E_NOTE:
		seq_printf(m, " %s 0x%llx", e.s, e.a[0]);
		break;
	case E_WDT:
		seq_printf(m, " %s |", e.s);
		break;
	}
	if (e.len & 0x80000000u) {
		seq_puts(m, " unreadable");
	} else if (e.type == E_IPI || e.type == E_WDT) {
		for (i = 0, n = min_t(u32, e.len, NDATA); i + 4 <= n; i += 4)
			seq_printf(m, " %08x", *(u32 *)(e.data + i));
	}
	seq_putc(m, '\n');
	return 0;
}

static const struct seq_operations ev_sops = { .start = ev_start, .next = ev_next, .stop = ev_stop,
					       .show = ev_show };
static int ev_open(struct inode *i, struct file *f)
{
	return seq_open(f, &ev_sops);
}
static const struct file_operations ev_fops = { .owner = THIS_MODULE, .open = ev_open, .read = seq_read,
						.llseek = seq_lseek, .release = seq_release };

static ssize_t ctl_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	char t[256];
	int i, n;

	n = scnprintf(t, sizeof(t), "events %u window %d toprgu %d probes", ev_n, window, toprgu != NULL);
	for (i = 0; i < ARRAY_SIZE(kps); i++)
		n += scnprintf(t + n, sizeof(t) - n, " %s%s", kp_ok[i] ? "" : "!", kps[i].symbol_name);
	n += scnprintf(t + n, sizeof(t) - n, "\n");
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static ssize_t ctl_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	char t[16] = { };

	if (copy_from_user(t, ub, min(len, sizeof(t) - 1)))
		return -EFAULT;
	if (!strncmp(t, "clear", 5)) {
		spin_lock_irq(&ev_lock);
		ev_n = 0;
		spin_unlock_irq(&ev_lock);
		return len;
	}
	return -EINVAL;
}
static const struct file_operations ctl_fops = { .owner = THIS_MODULE, .read = ctl_read, .write = ctl_write };

static int regs_show(struct seq_file *m, void *v)
{
	int i;

	if (!mbox1 || !mbox1_ctrl)
		return -ENOMEM;
	for (i = 0; i < 16; i++)
		seq_printf(m, "%2d %08x\n", i, readl(mbox1 + 4 * i));
	seq_printf(m, "in %08x out %08x\n", readl(mbox1_ctrl), readl(mbox1_ctrl + 4));
	if (toprgu)
		for (i = 0; i < TOPRGU_WORDS; i++)
			seq_printf(m, "toprgu %02x %08x\n", 4 * i, readl(toprgu + 4 * i));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(regs);

static struct dentry *dir;

static int __init b6spmtrace_init(void)
{
	int i, ok = 0;

	evs = vzalloc(sizeof(*evs) * NEV);
	if (!evs)
		return -ENOMEM;
	toprgu = ioremap(TOPRGU_BASE, 4 * TOPRGU_WORDS);
	mbox1 = ioremap(0x10460000, 0x40);
	mbox1_ctrl = ioremap(0x10461000, 0x8);
	for (i = 0; i < ARRAY_SIZE(kps); i++) {
		kp_ok[i] = !register_kprobe(&kps[i]);
		ok += kp_ok[i];
	}
	dir = debugfs_create_dir("b6spmtrace", NULL);
	debugfs_create_file("events", 0400, dir, NULL, &ev_fops);
	debugfs_create_file("ctl", 0600, dir, NULL, &ctl_fops);
	debugfs_create_file("regs", 0400, dir, NULL, &regs_fops);
	pr_info("b6spmtrace: %d of %zu probes\n", ok, ARRAY_SIZE(kps));
	return 0;
}

static void __exit b6spmtrace_exit(void)
{
	int i;

	debugfs_remove_recursive(dir);
	for (i = 0; i < ARRAY_SIZE(kps); i++)
		if (kp_ok[i])
			unregister_kprobe(&kps[i]);
	if (toprgu)
		iounmap(toprgu);
	if (mbox1)
		iounmap(mbox1);
	if (mbox1_ctrl)
		iounmap(mbox1_ctrl);
	vfree(evs);
}

module_init(b6spmtrace_init);
module_exit(b6spmtrace_exit);
MODULE_DESCRIPTION("Read-only trace of the stock SPM suspend (Bigme B6)");
MODULE_LICENSE("GPL");
