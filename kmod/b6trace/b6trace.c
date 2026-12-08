// SPDX-License-Identifier: GPL-2.0
/*
 * b6trace: read-only trace of the stock e-ink driver on the Bigme B6 (stock kernel 4.19.191).
 *
 * Purpose (docs/eink-driver.md, docs/porting-options.md "reverse engineering"): compare the written description
 * of the stock driver with what it really does during an update, before any own code drives the panel.
 *
 * It only observes. kprobes on:
 *   papyrus_hw_setreg(sess, reg, val)       TPS65185 register writes             -> "SET reg val"
 *   papyrus_hw_getreg(sess, reg, *val)      TPS65185 register reads (kretprobe) -> "GET reg val"
 *   papyrus_hw_power_req(sess, on)          power request                        -> "PWRREQ on"
 *   pinctrl_select_state(p, state)          GPIO pin states (all devices)        -> "PIN name"
 *   set_eink_power_state(x0, x1)            e-ink power on/off                   -> "EPOWER x0 x1"
 *   write_rdma(mgr, frame)                  a frame goes to the display engine   -> "FRAME n buf"  (+ copy)
 *   write_rdma_idle_frame()                 idle frame                           -> "IDLE"         (+ copy)
 * Frame buffers are copied (memcpy from the driver's own kernel mapping, after disp_eink_get_buf_vaddr) only while
 * armed. Nothing is written to the driver, the PMIC, the display engine or any GPIO.
 *
 * debugfs /sys/kernel/debug/b6trace/
 *   events   text, one line per event: "<ns> <EVENT> <args>"
 *   frames   binary: per captured frame a 32-byte header (magic "B6FR", u32 kind 0=frame 1=idle, u32 frame,
 *            u32 buffer, u64 ns, u32 bytes, u32 0) followed by `bytes` bytes of the buffer
 *   ctl      write "arm N" (capture the next N frames, N <= max_frames), "disarm", "clear"; read = state
 * Parameters: max_frames (default 64), frame_bytes (default 432*1089*3 = one RGB888 frame of the DSI mode).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/debugfs.h>
#include <linux/vmalloc.h>
#include <linux/uaccess.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/string.h>

static unsigned int max_frames = 64;
module_param(max_frames, uint, 0444);
static unsigned int frame_bytes = 432 * 1089 * 3;
module_param(frame_bytes, uint, 0444);

#define NEV 8192
struct ev {
	u64 ns;
	u32 type;
	u32 a, b;
	char s[24];
};
enum { E_SET, E_GET, E_PWRREQ, E_PIN, E_EPOWER, E_FRAME, E_IDLE, E_NOTE };
static const char *const ev_name[] = { "SET", "GET", "PWRREQ", "PIN", "EPOWER", "FRAME", "IDLE", "NOTE" };

static struct ev *evs;
static unsigned int ev_n;		/* total logged; ring index = ev_n % NEV */
static DEFINE_SPINLOCK(ev_lock);

struct fhdr {
	char magic[4];
	u32 kind, frame, buf;
	u64 ns;
	u32 bytes, pad;
};
static u8 *cap;				/* max_frames * (sizeof(fhdr) + frame_bytes) */
static unsigned int cap_n, cap_want;
static DEFINE_SPINLOCK(cap_lock);

typedef void *(*vaddr_fn)(unsigned int);
static vaddr_fn get_vaddr;
typedef unsigned int (*size_fn)(void);
static size_fn get_size;

static void log_ev(u32 type, u32 a, u32 b, const char *s)
{
	unsigned long fl;
	struct ev *e;

	spin_lock_irqsave(&ev_lock, fl);
	e = &evs[ev_n % NEV];
	e->ns = ktime_get_ns();
	e->type = type;
	e->a = a;
	e->b = b;
	e->s[0] = 0;
	if (s)
		strlcpy(e->s, s, sizeof(e->s));
	ev_n++;
	spin_unlock_irqrestore(&ev_lock, fl);
}

static void capture(u32 kind, u32 frame, u32 buf)
{
	unsigned long fl;
	struct fhdr *h;
	void *src;
	unsigned int n, size;

	if (!get_vaddr || !cap)
		return;
	spin_lock_irqsave(&cap_lock, fl);
	if (cap_n >= cap_want) {
		spin_unlock_irqrestore(&cap_lock, fl);
		return;
	}
	n = cap_n++;
	spin_unlock_irqrestore(&cap_lock, fl);
	src = get_vaddr(buf);
	size = get_size ? get_size() : frame_bytes;
	if (!src || size == 0)
		return;
	if (size > frame_bytes)
		size = frame_bytes;
	h = (struct fhdr *)(cap + (size_t)n * (sizeof(*h) + frame_bytes));
	memcpy(h->magic, "B6FR", 4);
	h->kind = kind;
	h->frame = frame;
	h->buf = buf;
	h->ns = ktime_get_ns();
	h->bytes = size;
	h->pad = 0;
	memcpy(h + 1, src, size);
}

/* ---- probes ---- */
static int pre_setreg(struct kprobe *p, struct pt_regs *r)
{
	log_ev(E_SET, r->regs[1] & 0xff, r->regs[2] & 0xff, NULL);
	return 0;
}

struct getreg_data { u8 *val; u32 reg; };
static int ent_getreg(struct kretprobe_instance *ri, struct pt_regs *r)
{
	struct getreg_data *d = (void *)ri->data;

	d->val = (u8 *)r->regs[2];
	d->reg = r->regs[1] & 0xff;
	return 0;
}
static int ret_getreg(struct kretprobe_instance *ri, struct pt_regs *r)
{
	struct getreg_data *d = (void *)ri->data;
	u8 v = 0;

	if (d->val && probe_kernel_read(&v, d->val, 1))
		v = 0xff;
	log_ev(E_GET, d->reg, v | ((u32)(r->regs[0] & 0xffff) << 8), NULL);
	return 0;
}

static int pre_pwrreq(struct kprobe *p, struct pt_regs *r)
{
	log_ev(E_PWRREQ, r->regs[1], 0, NULL);
	return 0;
}

static int pre_pin(struct kprobe *p, struct pt_regs *r)
{
	char name[24] = "?";
	const char *np = NULL;
	/* struct pinctrl_state (4.19 drivers/pinctrl/core.h): list_head node; const char *name; ... */
	if (r->regs[1] && !probe_kernel_read(&np, (void *)(r->regs[1] + 16), sizeof(np)) && np) {
		if (probe_kernel_read(name, np, sizeof(name) - 1))
			strcpy(name, "?");
		name[sizeof(name) - 1] = 0;
	}
	log_ev(E_PIN, 0, 0, name);
	return 0;
}

static int pre_epower(struct kprobe *p, struct pt_regs *r)
{
	log_ev(E_EPOWER, (u32)r->regs[0], (u32)r->regs[1], NULL);
	return 0;
}

static int pre_frame(struct kprobe *p, struct pt_regs *r)
{
	u32 frame = r->regs[1], buf = frame % 10;	/* write_rdma: buffer = frame % 10 */

	log_ev(E_FRAME, frame, buf, NULL);
	capture(0, frame, buf);
	return 0;
}

static int pre_idle(struct kprobe *p, struct pt_regs *r)
{
	log_ev(E_IDLE, 0, 11, NULL);
	capture(1, 0, 11);
	return 0;
}

static struct kprobe kps[] = {
	{ .symbol_name = "papyrus_hw_setreg", .pre_handler = pre_setreg },
	{ .symbol_name = "papyrus_hw_power_req", .pre_handler = pre_pwrreq },
	{ .symbol_name = "pinctrl_select_state", .pre_handler = pre_pin },
	{ .symbol_name = "set_eink_power_state", .pre_handler = pre_epower },
	{ .symbol_name = "write_rdma", .pre_handler = pre_frame },
	{ .symbol_name = "write_rdma_idle_frame", .pre_handler = pre_idle },
};
static bool kp_ok[ARRAY_SIZE(kps)];
static struct kretprobe krp_get = {
	.kp.symbol_name = "papyrus_hw_getreg",
	.entry_handler = ent_getreg,
	.handler = ret_getreg,
	.data_size = sizeof(struct getreg_data),
	.maxactive = 8,
};
static bool krp_ok;

/* address of a kernel function by name, through the kprobe lookup (kallsyms_lookup_name is not exported) */
static void *lookup(const char *name)
{
	struct kprobe kp = { .symbol_name = name };
	void *a;

	if (register_kprobe(&kp))
		return NULL;
	a = kp.addr;
	unregister_kprobe(&kp);
	return a;
}

/*
 * papyrus_hw_setreg/getreg/power_req exist twice in kallsyms (static copies in two PMIC drivers); a probe by
 * name lands on the first copy, which the TPS65185 path does not call (trace 2026-12-08: no events). The
 * TPS65185 copies sit at fixed offsets below the unique tps65185_module_power_on (stock Image); the first two
 * instruction words are checked before a probe is placed there.
 */
struct anchored { const char *what; unsigned long delta; u32 code[2]; };
static const struct anchored tps_fn[] = {
	{ "papyrus_hw_setreg", 0x1cc, { 0xd10143ff, 0xa9027bfd } },
	{ "papyrus_hw_power_req", 0x12ac, { 0xd10203ff, 0xa9037bfd } },
	{ "papyrus_hw_getreg", 0x104, { 0xd10183ff, 0xa9037bfd } },
};

static void *tps_addr(int i, void *anchor)
{
	u32 w[2];
	void *a;

	if (!anchor)
		return NULL;
	a = (char *)anchor - tps_fn[i].delta;
	if (probe_kernel_read(w, a, sizeof(w)) || w[0] != tps_fn[i].code[0] || w[1] != tps_fn[i].code[1]) {
		pr_warn("b6trace: %s: code mismatch at anchor-%#lx, not probed\n", tps_fn[i].what, tps_fn[i].delta);
		return NULL;
	}
	return a;
}

/* ---- debugfs ---- */
static struct dentry *dir;

static ssize_t events_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	unsigned int first, i, n;
	size_t sz = (size_t)NEV * 80, o = 0;
	char *t;
	ssize_t ret;

	t = vmalloc(sz);
	if (!t)
		return -ENOMEM;
	spin_lock_irq(&ev_lock);
	n = ev_n;
	spin_unlock_irq(&ev_lock);
	first = n > NEV ? n - NEV : 0;
	for (i = first; i < n && o < sz - 80; i++) {
		struct ev *e = &evs[i % NEV];

		if (e->type == E_PIN || e->type == E_NOTE)
			o += scnprintf(t + o, sz - o, "%llu %s %s\n", e->ns, ev_name[e->type], e->s);
		else if (e->type == E_GET)
			o += scnprintf(t + o, sz - o, "%llu GET 0x%02x 0x%02x ret=%d\n", e->ns, e->a, e->b & 0xff,
				       (s16)(e->b >> 8));
		else if (e->type == E_SET)
			o += scnprintf(t + o, sz - o, "%llu SET 0x%02x 0x%02x\n", e->ns, e->a, e->b);
		else
			o += scnprintf(t + o, sz - o, "%llu %s %u %u\n", e->ns, ev_name[e->type], e->a, e->b);
	}
	ret = simple_read_from_buffer(ub, len, pos, t, o);
	vfree(t);
	return ret;
}

static ssize_t frames_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	size_t total;

	if (!cap)
		return 0;
	spin_lock_irq(&cap_lock);
	total = (size_t)cap_n * (sizeof(struct fhdr) + frame_bytes);
	spin_unlock_irq(&cap_lock);
	return simple_read_from_buffer(ub, len, pos, cap, total);
}

static ssize_t ctl_read(struct file *f, char __user *ub, size_t len, loff_t *pos)
{
	char t[160];
	int i, n, ok = 0;

	for (i = 0; i < ARRAY_SIZE(kps); i++)
		ok += kp_ok[i];
	n = scnprintf(t, sizeof(t), "probes %d/%zu getreg %d vaddr %d captured %u/%u events %u frame_bytes %u\n",
		      ok, ARRAY_SIZE(kps), krp_ok, get_vaddr != NULL, cap_n, cap_want, ev_n, frame_bytes);
	return simple_read_from_buffer(ub, len, pos, t, n);
}

static ssize_t ctl_write(struct file *f, const char __user *ub, size_t len, loff_t *pos)
{
	char t[32];
	unsigned int n;
	size_t l = min(len, sizeof(t) - 1);

	if (copy_from_user(t, ub, l))
		return -EFAULT;
	t[l] = 0;
	if (sscanf(t, "arm %u", &n) == 1) {
		if (n > max_frames)
			n = max_frames;
		spin_lock_irq(&cap_lock);
		cap_n = 0;
		cap_want = n;
		spin_unlock_irq(&cap_lock);
		log_ev(E_NOTE, 0, 0, "armed");
	} else if (!strncmp(t, "disarm", 6)) {
		spin_lock_irq(&cap_lock);
		cap_want = cap_n;
		spin_unlock_irq(&cap_lock);
	} else if (!strncmp(t, "clear", 5)) {
		spin_lock_irq(&ev_lock);
		ev_n = 0;
		spin_unlock_irq(&ev_lock);
	} else {
		return -EINVAL;
	}
	return len;
}

static const struct file_operations events_fops = { .owner = THIS_MODULE, .read = events_read };
static const struct file_operations frames_fops = { .owner = THIS_MODULE, .read = frames_read };
static const struct file_operations ctl_fops = { .owner = THIS_MODULE, .read = ctl_read, .write = ctl_write };

static int __init b6trace_init(void)
{
	void *anchor;
	int i;

	evs = vzalloc(sizeof(*evs) * NEV);
	if (!evs)
		return -ENOMEM;
	if (max_frames) {
		cap = vzalloc((size_t)max_frames * (sizeof(struct fhdr) + frame_bytes));
		if (!cap)
			pr_warn("b6trace: no memory for %u frames, events only\n", max_frames);
	}
	get_vaddr = lookup("disp_eink_get_buf_vaddr");
	get_size = lookup("disp_eink_get_buf_size");
	dir = debugfs_create_dir("b6trace", NULL);
	debugfs_create_file("events", 0400, dir, NULL, &events_fops);
	debugfs_create_file("frames", 0400, dir, NULL, &frames_fops);
	debugfs_create_file("ctl", 0600, dir, NULL, &ctl_fops);
	anchor = lookup("tps65185_module_power_on");
	for (i = 0; i < 2; i++) {		/* kps[0] setreg, kps[1] power_req */
		kps[i].addr = tps_addr(i, anchor);
		kps[i].symbol_name = NULL;
	}
	krp_get.kp.addr = tps_addr(2, anchor);
	krp_get.kp.symbol_name = NULL;
	for (i = 0; i < ARRAY_SIZE(kps); i++) {
		kp_ok[i] = kps[i].addr || kps[i].symbol_name ? register_kprobe(&kps[i]) == 0 : false;
		if (!kp_ok[i])
			pr_warn("b6trace: no probe %d\n", i);
	}
	krp_ok = krp_get.kp.addr ? register_kretprobe(&krp_get) == 0 : false;
	pr_info("b6trace: loaded (vaddr %d, size %d, setreg %d, power_req %d, getreg %d)\n", get_vaddr != NULL,
		get_size != NULL, kp_ok[0], kp_ok[1], krp_ok);
	return 0;
}

static void __exit b6trace_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(kps); i++)
		if (kp_ok[i])
			unregister_kprobe(&kps[i]);
	if (krp_ok)
		unregister_kretprobe(&krp_get);
	debugfs_remove_recursive(dir);
	vfree(cap);
	vfree(evs);
	pr_info("b6trace: unloaded\n");
}

module_init(b6trace_init);
module_exit(b6trace_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Read-only trace of the B6 stock e-ink driver");
