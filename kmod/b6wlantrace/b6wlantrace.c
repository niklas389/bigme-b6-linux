// SPDX-License-Identifier: GPL-2.0
/*
 * b6wlantrace: read-only trace of the commands the stock WiFi driver (gen4m, wlan_drv_gen4m.ko) sends to the
 * MT6765 WiFi firmware on the Bigme B6 (stock kernel 4.19.191).
 *
 * Purpose (docs/wifi-mainline.md, W4b step 2): record the exact command bytes of a connect (channel privilege,
 * BSS activation, BSS info, station record, keys) so that the mainline mt76 variant copies stock values instead
 * of deriving them from MediaTek's connection logic.
 *
 * Probes (kprobe pre-handlers at function entry, arm64 calling convention):
 *   CMD  wlanSendSetQueryCmd(ad, cid, set, need, oid, done, timeout, len, buf [stack], ...)
 *   EXT  wlanSendSetQueryExtCmd(ad, cid, ext, set, need, oid, done, timeout, len [stack], buf [stack+8], ...)
 *   SND  kalEnqueueCommand(glue, cmd_info): every queued command packet incl. its TX header, also those built
 *        without the two helpers above (keys: wlanoidSetAddKey). CMD_INFO offsets of the stock module (stores
 *        in wlanSendSetQueryCmd):
 *        u2InfoBufLen +20, pucInfoBuffer +24, ucCID +73, fgSetQuery +74, fgNeedResp +75.
 * Each event: command id, ext id, set/need-response flags, payload length, the caller and up to NDATA payload
 * bytes (probe_kernel_read). Nothing is written to any device.
 *
 * Secrets are blanked before storage (the log may still be copied around): CMD 0x07 ADD_REMOVE_KEY key material
 * (payload bytes 16..47; in SND packets the 64-byte CMD_802_11_KEY is the tail, so bytes len-48..len-17),
 * CMD 0x3d GTK_REKEY_DATA, CMD 0xc2 PMKID and EXT 0x10 SECURITY_ADDREMOVE_KEY (whole payload; in SND packets
 * everything but the first 4 bytes).
 *
 * debugfs /sys/kernel/debug/b6wlantrace/
 *   events  one line per command: "<ns> CMD|EXT cid 0x.. ext 0x.. set n need n len n | hex <- caller"
 *   ctl     "clear"; read = event count and probe state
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

#define NEV	2048
#define NDATA	512

/* secret-carrying commands (gen4m wsys_cmd_handler_fw.h / nic_cmd_event.h) */
#define CID_ADD_REMOVE_KEY	0x07
#define CID_GTK_REKEY_DATA	0x3d
#define CID_PMKID		0xc2
#define CID_EXT			0xed
#define EXT_SECURITY_KEY	0x10
#define KEY_MAT_OFS		16	/* CMD_802_11_KEY.aucKeyMaterial */
#define KEY_MAT_LEN		32
#define KEY_CMD_LEN		64	/* sizeof(CMD_802_11_KEY) */
#define CI_LEN			20	/* CMD_INFO offsets, stock wlan_drv_gen4m.ko */
#define CI_BUF			24
#define CI_CID			73
#define CI_SET			74
#define CI_NEED			75
enum { K_CMD, K_EXT, K_SND };

struct ev {
	u64 ns;
	u8 kind, cid, ext, set, need;
	u32 len;
	unsigned long caller;
	u8 data[NDATA];
};

static struct ev *evs;
static unsigned int ev_n;
static DEFINE_SPINLOCK(ev_lock);

/* returns the number of recorded bytes that must be blanked from offset *ofs (0 = none) */
static u32 secret(int kind, u8 cid, u8 ext, u32 len, u32 *ofs)
{
	*ofs = 0;
	if (cid == CID_ADD_REMOVE_KEY) {
		if (kind == K_SND) {
			if (len < KEY_CMD_LEN)
				return len;	/* unexpected layout: blank all */
			*ofs = len - KEY_CMD_LEN + KEY_MAT_OFS;
		} else {
			*ofs = KEY_MAT_OFS;
		}
		return KEY_MAT_LEN;
	}
	if (cid == CID_GTK_REKEY_DATA || cid == CID_PMKID || (cid == CID_EXT && kind != K_SND && ext == EXT_SECURITY_KEY)) {
		*ofs = kind == K_SND ? 4 : 0;
		return len;
	}
	if (kind == K_SND && cid == CID_EXT) {	/* ext id lies in the TX header: blank the payload of every EXT */
		*ofs = 4;
		return len;
	}
	return 0;
}

static void log_cmd(struct pt_regs *regs, int kind, u8 cid, u8 ext, u8 set, u8 need, u32 len,
		    const void *buf)
{
	unsigned long fl;
	u32 ofs, n;
	struct ev *e;

	spin_lock_irqsave(&ev_lock, fl);
	e = &evs[ev_n % NEV];
	memset(e, 0, sizeof(*e));
	e->ns = ktime_get_ns();
	e->kind = kind;
	e->cid = cid;
	e->ext = ext;
	e->set = set;
	e->need = need;
	e->len = len;
	e->caller = regs->regs[30];
	if (buf && len && probe_kernel_read(e->data, buf, min_t(u32, len, NDATA)))
		e->len |= 0x80000000u;
	n = secret(kind, cid, ext, len, &ofs);
	if (n && ofs < NDATA)
		memset(e->data + ofs, 0, min_t(u32, n, NDATA - ofs));
	ev_n++;
	spin_unlock_irqrestore(&ev_lock, fl);
}

#define X(n) (regs->regs[n])
static unsigned long stack_arg(struct pt_regs *regs, int i)
{
	unsigned long v = 0;

	probe_kernel_read(&v, (void *)(regs->sp + 8 * i), sizeof(v));
	return v;
}

static int h_cmd(struct kprobe *p, struct pt_regs *regs)
{
	log_cmd(regs, K_CMD, X(1), 0, X(2), X(3), (u32)X(7), (void *)stack_arg(regs, 0));
	return 0;
}

static int h_ext(struct kprobe *p, struct pt_regs *regs)
{
	log_cmd(regs, K_EXT, X(1), X(2), X(3), X(4), (u32)stack_arg(regs, 0), (void *)stack_arg(regs, 1));
	return 0;
}

static int h_snd(struct kprobe *p, struct pt_regs *regs)
{
	const u8 *ci = (const u8 *)X(1);
	u8 f[4] = { 0 };
	u16 len = 0;
	unsigned long buf = 0;

	if (!ci || probe_kernel_read(&len, ci + CI_LEN, sizeof(len)) ||
	    probe_kernel_read(&buf, ci + CI_BUF, sizeof(buf)) || probe_kernel_read(f, ci + CI_CID, 3))
		return 0;
	log_cmd(regs, K_SND, f[0], 0, f[1], f[2], len, (void *)buf);
	return 0;
}

static struct kprobe kps[] = {
	{ .symbol_name = "wlanSendSetQueryCmd", .pre_handler = h_cmd },
	{ .symbol_name = "wlanSendSetQueryExtCmd", .pre_handler = h_ext },
	{ .symbol_name = "kalEnqueueCommand", .pre_handler = h_snd },
};
static const char *const kind_name[] = { "CMD", "EXT", "SND" };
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
	static struct ev e;	/* serialised by read_lock */
	unsigned int idx = (uintptr_t)v - 1;
	u32 i, n;

	spin_lock_irq(&ev_lock);
	e = evs[idx % NEV];
	spin_unlock_irq(&ev_lock);
	seq_printf(m, "%llu %s cid 0x%02x ext 0x%02x set %u need %u len %u", e.ns, kind_name[e.kind],
		   e.cid, e.ext, e.set, e.need, e.len & 0x7fffffffu);
	if (e.len & 0x80000000u) {
		seq_puts(m, " | unreadable");
	} else if (e.len) {
		seq_puts(m, " |");
		for (i = 0, n = min_t(u32, e.len, NDATA); i < n; i++)
			seq_printf(m, " %02x", e.data[i]);
	}
	seq_printf(m, " <- %pS\n", (void *)e.caller);
	return 0;
}

static const struct seq_operations ev_sops = { .start = ev_start, .next = ev_next, .stop = ev_stop,
					       .show = ev_show };
static DEFINE_MUTEX(read_lock);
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
	char t[128];
	int n;

	n = scnprintf(t, sizeof(t), "events %u probes %sCMD %sEXT %sSND\n", ev_n, kp_ok[0] ? "" : "!",
		      kp_ok[1] ? "" : "!", kp_ok[2] ? "" : "!");
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static ssize_t ctl_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	char t[16];
	size_t l = min(len, sizeof(t) - 1);

	if (copy_from_user(t, ub, l))
		return -EFAULT;
	t[l] = 0;
	if (strncmp(t, "clear", 5))
		return -EINVAL;
	spin_lock_irq(&ev_lock);
	ev_n = 0;
	spin_unlock_irq(&ev_lock);
	return len;
}

static const struct file_operations ev_fops = { .owner = THIS_MODULE, .open = ev_open, .read = ev_read,
						.llseek = seq_lseek, .release = seq_release };
static const struct file_operations ctl_fops = { .owner = THIS_MODULE, .read = ctl_read, .write = ctl_write };
static struct dentry *dir;

static int __init b6wlantrace_init(void)
{
	int i;

	evs = vzalloc(sizeof(*evs) * NEV);
	if (!evs)
		return -ENOMEM;
	dir = debugfs_create_dir("b6wlantrace", NULL);
	debugfs_create_file("events", 0400, dir, NULL, &ev_fops);
	debugfs_create_file("ctl", 0600, dir, NULL, &ctl_fops);
	for (i = 0; i < ARRAY_SIZE(kps); i++) {
		kp_ok[i] = register_kprobe(&kps[i]) == 0;
		if (!kp_ok[i])
			pr_warn("b6wlantrace: no probe %s\n", kps[i].symbol_name);
	}
	pr_info("b6wlantrace: loaded\n");
	return 0;
}

static void __exit b6wlantrace_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(kps); i++)
		if (kp_ok[i])
			unregister_kprobe(&kps[i]);
	debugfs_remove_recursive(dir);
	vfree(evs);
	pr_info("b6wlantrace: unloaded\n");
}

module_init(b6wlantrace_init);
module_exit(b6wlantrace_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only trace of the B6 stock WiFi driver's firmware commands");
