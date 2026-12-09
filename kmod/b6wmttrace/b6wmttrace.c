// SPDX-License-Identifier: GPL-2.0
/*
 * b6wmttrace: read-only trace of the stock CONNSYS (WiFi/BT) bring-up on the Bigme B6 (stock kernel 4.19.191).
 *
 * Purpose (docs/wifi-mainline.md, step W2): record what MediaTek's WMT driver really does when WiFi is switched
 * on, so that the mainline driver (route B) sends only what is needed:
 *   TX    mtk_wcn_btif_write(id, buf, len)          bytes to the CONNSYS MCU over BTIF (STP frames)
 *   RX    mtk_wcn_stp_parser_data(buf, len)         bytes from the CONNSYS MCU (wmt_drv)
 *   XO    clk_buf_ctrl(id, on)                      26 MHz clock buffer
 *   CPMIC connectivity_export_pmic_config_interface(reg, val, mask, shift)
 *   CPSET connectivity_export_pmic_set_register_value(flag, val)
 * and, only while armed and only with a caller inside a registered module range (they are called by every
 * driver; ranges = the WMT/WLAN modules, written to ctl from /proc/modules):
 *   RW    regmap_write(map, reg, val), RMW regmap_update_bits_base(map, reg, mask, val)  (PMIC and others)
 *   REGEN / REGDIS regulator_enable/disable(reg),  REGV regulator_set_voltage(reg, min, max)
 *   CLK / CLKOFF clk_prepare/clk_unprepare(clk)   (clock name)
 * Every event carries the caller chain (frame pointers, up to 6 return addresses).
 *
 * It only observes: kprobe pre-handlers that copy arguments and up to 96 bytes of a buffer with
 * probe_kernel_read. Nothing is written to any device.
 *
 * debugfs /sys/kernel/debug/b6wmttrace/
 *   events  text, one line per event: "<ns> <TYPE> <args> [| hex bytes] <- caller <- caller ..."
 *           (events with a "*" in ctl filter only: kept if a caller is in wmt_* or wlan_* modules)
 *   ctl     "arm" (record the filtered probes too), "disarm", "clear", "range ADDR SIZE" (hex, up to 4);
 *           read = state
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
#include <linux/kallsyms.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>

#define NEV	16384
#define NDATA	96
#define NFR	6

enum { E_TX, E_RX, E_XO, E_CPMIC, E_CPSET, E_RW, E_RMW, E_REGEN, E_REGDIS, E_REGV, E_CLK, E_CLKOFF, E_NOTE };
static const char *const ev_name[] = { "TX", "RX", "XO", "CPMIC", "CPSET", "RW", "RMW", "REGEN", "REGDIS", "REGV",
				       "CLK", "CLKOFF", "NOTE" };

struct ev {
	u64 ns;
	u32 type, len;
	u64 a, b, c, d;
	unsigned long fr[NFR];
	char s[24];
	u8 data[NDATA];
};

static struct ev *evs;
static unsigned int ev_n;
static DEFINE_SPINLOCK(ev_lock);
static bool armed;
#define NRANGE 4
static unsigned long rng_a[NRANGE], rng_n[NRANGE];
static unsigned int nrange;

static void chain(struct pt_regs *regs, unsigned long *fr)
{
	unsigned long fp = regs->regs[29], rec[2];
	int i;

	fr[0] = regs->regs[30];
	for (i = 1; i < NFR; i++) {
		if (!fp || probe_kernel_read(rec, (void *)fp, sizeof(rec)))
			break;
		fr[i] = rec[1];
		fp = rec[0];
	}
}

static bool in_ranges(const unsigned long *fr)
{
	unsigned int i, j, n = READ_ONCE(nrange);

	for (i = 0; i < NFR && fr[i]; i++)
		for (j = 0; j < n; j++)
			if (fr[i] - rng_a[j] < rng_n[j])
				return true;
	return false;
}

static void log_ev(struct pt_regs *regs, u32 type, u64 a, u64 b, u64 c, u64 d, const void *buf, u32 len,
		   const char *s)
{
	unsigned long fl;
	struct ev *e;

	spin_lock_irqsave(&ev_lock, fl);
	e = &evs[ev_n % NEV];
	memset(e, 0, sizeof(*e));
	e->ns = ktime_get_ns();
	e->type = type;
	e->a = a;
	e->b = b;
	e->c = c;
	e->d = d;
	e->len = len;
	if (buf && len && probe_kernel_read(e->data, buf, min_t(u32, len, NDATA)))
		e->len = 0x80000000u;
	if (s)
		strlcpy(e->s, s, sizeof(e->s));
	if (regs)
		chain(regs, e->fr);
	if (type > E_CPSET && type != E_NOTE && !in_ranges(e->fr)) {
		spin_unlock_irqrestore(&ev_lock, fl);
		return;		/* slot is reused: ev_n not advanced */
	}
	ev_n++;
	spin_unlock_irqrestore(&ev_lock, fl);
}

#define X(n) (regs->regs[n])
static int h_tx(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(regs, E_TX, X(0), 0, 0, 0, (void *)X(1), (u32)X(2), NULL);
	return 0;
}
static int h_rx(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(regs, E_RX, 0, 0, 0, 0, (void *)X(0), (u32)X(1), NULL);
	return 0;
}
static int h_xo(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(regs, E_XO, X(0), X(1), 0, 0, NULL, 0, NULL);
	return 0;
}
static int h_cpmic(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(regs, E_CPMIC, X(0), X(1), X(2), X(3), NULL, 0, NULL);
	return 0;
}
static int h_cpset(struct kprobe *p, struct pt_regs *regs)
{
	log_ev(regs, E_CPSET, X(0), X(1), 0, 0, NULL, 0, NULL);
	return 0;
}
static int h_rw(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed))
		log_ev(regs, E_RW, X(0), X(1), X(2), 0, NULL, 0, NULL);
	return 0;
}
static int h_rmw(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed))
		log_ev(regs, E_RMW, X(0), X(1), X(2), X(3), NULL, 0, NULL);
	return 0;
}
static int h_regen(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed))
		log_ev(regs, E_REGEN, X(0), 0, 0, 0, NULL, 0, NULL);
	return 0;
}
static int h_regdis(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed))
		log_ev(regs, E_REGDIS, X(0), 0, 0, 0, NULL, 0, NULL);
	return 0;
}
static int h_regv(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed))
		log_ev(regs, E_REGV, X(0), X(1), X(2), 0, NULL, 0, NULL);
	return 0;
}
static int h_clk(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed) && X(0))
		log_ev(regs, E_CLK, 0, 0, 0, 0, NULL, 0, __clk_get_name((struct clk *)X(0)));
	return 0;
}
static int h_clkoff(struct kprobe *p, struct pt_regs *regs)
{
	if (READ_ONCE(armed) && X(0))
		log_ev(regs, E_CLKOFF, 0, 0, 0, 0, NULL, 0, __clk_get_name((struct clk *)X(0)));
	return 0;
}

static struct kprobe kps[] = {
	{ .symbol_name = "mtk_wcn_btif_write", .pre_handler = h_tx },
	{ .symbol_name = "mtk_wcn_stp_parser_data", .pre_handler = h_rx },
	{ .symbol_name = "clk_buf_ctrl", .pre_handler = h_xo },
	{ .symbol_name = "connectivity_export_pmic_config_interface", .pre_handler = h_cpmic },
	{ .symbol_name = "connectivity_export_pmic_set_register_value", .pre_handler = h_cpset },
	{ .symbol_name = "regmap_write", .pre_handler = h_rw },
	{ .symbol_name = "regmap_update_bits_base", .pre_handler = h_rmw },
	{ .symbol_name = "regulator_enable", .pre_handler = h_regen },
	{ .symbol_name = "regulator_disable", .pre_handler = h_regdis },
	{ .symbol_name = "regulator_set_voltage", .pre_handler = h_regv },
	{ .symbol_name = "clk_prepare", .pre_handler = h_clk },
	{ .symbol_name = "clk_unprepare", .pre_handler = h_clkoff },
};
static bool kp_ok[ARRAY_SIZE(kps)];

/* filtered types are kept only with a caller in a WMT/WLAN module */
static bool keep(const struct ev *e, char (*sym)[KSYM_SYMBOL_LEN])
{
	bool conn = e->type <= E_CPSET || e->type == E_NOTE;
	int i;

	for (i = 0; i < NFR && e->fr[i]; i++) {
		sprint_symbol(sym[i], e->fr[i]);
		if (strstr(sym[i], "[wmt_") || strstr(sym[i], "[wlan_"))
			conn = true;
	}
	for (; i < NFR; i++)
		sym[i][0] = 0;
	return conn;
}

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
	static char sym[NFR][KSYM_SYMBOL_LEN];
	unsigned int idx = (uintptr_t)v - 1;
	struct ev e;
	u32 i, n;

	spin_lock_irq(&ev_lock);
	e = evs[idx % NEV];
	spin_unlock_irq(&ev_lock);
	if (!keep(&e, sym))
		return 0;
	seq_printf(m, "%llu %s", e.ns, ev_name[e.type]);
	switch (e.type) {
	case E_TX:
		seq_printf(m, " id %llu len %u", e.a, e.len);
		break;
	case E_RX:
		seq_printf(m, " len %u", e.len);
		break;
	case E_XO:
		seq_printf(m, " id %llu on %llu", e.a, e.b);
		break;
	case E_CPMIC:
		seq_printf(m, " reg 0x%llx val 0x%llx mask 0x%llx shift %llu", e.a, e.b, e.c, e.d);
		break;
	case E_RW:
		seq_printf(m, " map %px reg 0x%llx val 0x%llx", (void *)e.a, e.b, e.c);
		break;
	case E_RMW:
		seq_printf(m, " map %px reg 0x%llx mask 0x%llx val 0x%llx", (void *)e.a, e.b, e.c, e.d);
		break;
	case E_CPSET:
		seq_printf(m, " flag %llu val 0x%llx", e.a, e.b);
		break;
	case E_REGEN: case E_REGDIS:
		seq_printf(m, " reg %px", (void *)e.a);
		break;
	case E_REGV:
		seq_printf(m, " reg %px min %llu max %llu", (void *)e.a, e.b, e.c);
		break;
	default:
		seq_printf(m, " %s", e.s);
	}
	if (e.type <= E_RX && e.len) {
		if (e.len & 0x80000000u) {
			seq_puts(m, " | unreadable");
		} else {
			seq_puts(m, " |");
			for (i = 0, n = min_t(u32, e.len, NDATA); i < n; i++)
				seq_printf(m, " %02x", e.data[i]);
		}
	}
	for (i = 0; i < NFR && sym[i][0]; i++)
		seq_printf(m, " <- %s", sym[i]);
	seq_putc(m, '\n');
	return 0;
}

static const struct seq_operations ev_sops = { .start = ev_start, .next = ev_next, .stop = ev_stop,
					       .show = ev_show };
static DEFINE_MUTEX(read_lock);		/* ev_show uses a static symbol buffer */
static int ev_open(struct inode *i, struct file *f)
{
	return seq_open(f, &ev_sops);
}
static ssize_t ev_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	ssize_t r;

	mutex_lock(&read_lock);
	r = seq_read(f, ub, len, pos);
	mutex_unlock(&read_lock);
	return r;
}

static ssize_t ctl_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	char t[256];
	int i, n;

	n = scnprintf(t, sizeof(t), "armed %d ranges %u events %u probes", armed, nrange, ev_n);
	for (i = 0; i < ARRAY_SIZE(kps); i++)
		n += scnprintf(t + n, sizeof(t) - n, " %s%s", kp_ok[i] ? "" : "!", ev_name[i]);
	n += scnprintf(t + n, sizeof(t) - n, "\n");
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static ssize_t ctl_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	char t[48];
	unsigned long a, n;
	size_t l = min(len, sizeof(t) - 1);

	if (copy_from_user(t, ub, l))
		return -EFAULT;
	t[l] = 0;
	if (!strncmp(t, "arm", 3)) {
		WRITE_ONCE(armed, true);
		log_ev(NULL, E_NOTE, 0, 0, 0, 0, NULL, 0, "armed");
	} else if (!strncmp(t, "disarm", 6)) {
		WRITE_ONCE(armed, false);
		log_ev(NULL, E_NOTE, 0, 0, 0, 0, NULL, 0, "disarmed");
	} else if (sscanf(t, "range %lx %lx", &a, &n) == 2) {
		if (nrange >= NRANGE)
			return -ENOSPC;
		rng_a[nrange] = a;
		rng_n[nrange] = n;
		smp_wmb();
		WRITE_ONCE(nrange, nrange + 1);
	} else if (!strncmp(t, "clear", 5)) {
		spin_lock_irq(&ev_lock);
		ev_n = 0;
		spin_unlock_irq(&ev_lock);
	} else {
		return -EINVAL;
	}
	return len;
}

static const struct file_operations ev_fops = { .owner = THIS_MODULE, .open = ev_open, .read = ev_read,
						.llseek = seq_lseek, .release = seq_release };
static const struct file_operations ctl_fops = { .owner = THIS_MODULE, .read = ctl_read, .write = ctl_write };
static struct dentry *dir;

static int __init b6wmttrace_init(void)
{
	int i;

	evs = vzalloc(sizeof(*evs) * NEV);
	if (!evs)
		return -ENOMEM;
	dir = debugfs_create_dir("b6wmttrace", NULL);
	debugfs_create_file("events", 0400, dir, NULL, &ev_fops);
	debugfs_create_file("ctl", 0600, dir, NULL, &ctl_fops);
	for (i = 0; i < ARRAY_SIZE(kps); i++) {
		kp_ok[i] = register_kprobe(&kps[i]) == 0;
		if (!kp_ok[i])
			pr_warn("b6wmttrace: no probe %s\n", kps[i].symbol_name);
	}
	pr_info("b6wmttrace: loaded\n");
	return 0;
}

static void __exit b6wmttrace_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(kps); i++)
		if (kp_ok[i])
			unregister_kprobe(&kps[i]);
	debugfs_remove_recursive(dir);
	vfree(evs);
	pr_info("b6wmttrace: unloaded\n");
}

module_init(b6wmttrace_init);
module_exit(b6wmttrace_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only trace of the B6 stock CONNSYS/WMT bring-up");
