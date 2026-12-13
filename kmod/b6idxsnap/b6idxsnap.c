// SPDX-License-Identifier: GPL-2.0
/*
 * b6idxsnap: read-only per-pass snapshot of the stock e-ink driver's pixel state (stock kernel 4.19, V1), the
 * oracle for the per-pixel models in tools/eink_stock.py (docs/eink-driver.md "Stock mode pipeline").
 *
 * kretprobe on sw_calc_index(drv, job): at its return the pass's index is complete. While armed, the handler
 * copies from the driver's own buffers (offsets from the decompiled driver):
 *   drv+0x320/0x328 index buffers (current one: byte drv+0x35c; size u32 drv+0x360)
 *   drv+0x388 last image (Y8), job+0x18 -> +0x10 new image (Y8), drv+0x3d0 int16 clean state,
 *   drv+0x3d8 4-byte clean state (pixel count u32 drv+0x3a0)
 * plus the job's mode (job+0xc), clean flag (job+0x10), anti-flicker (job+0x18 -> +0x7b), area (job+0x88..0x97).
 * Every pointer is checked (vmalloc or linear map) and every size bounded before a copy; nothing is written to
 * the driver. Parts are chosen by the module parameter parts (bit 0 index, 1 last, 2 new, 3 state16, 4 state4).
 *
 * debugfs b6idxsnap/ctl: "arm N" (next N passes, N <= max_snaps), "disarm", "clear"; read = state.
 * debugfs b6idxsnap/snaps: per pass a 68-byte header (magic "B6IX", u32 pass, mode, clean, af, cur, x0, y0, x1,
 * y1, w, h, then u32 sizes of the 5 parts) followed by the parts present.
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/debugfs.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <linux/uaccess.h>
#include <linux/string.h>

static unsigned int max_snaps = 10;
module_param(max_snaps, uint, 0444);
static unsigned int parts = 0x1f;
module_param(parts, uint, 0444);

#define MAX_PIX (1448u * 1072u)
#define NPART 5
static const unsigned int part_max[NPART] = { MAX_PIX * 2, MAX_PIX, MAX_PIX, MAX_PIX * 2, MAX_PIX * 4 };
#define SNAP_MAX (sizeof(struct hdr) + MAX_PIX * 10)

struct hdr {
	char magic[4];
	u32 pass, mode, clean, af, cur, x0, y0, x1, y1, w, h;
	u32 size[NPART];
};

static u8 *buf;
static size_t used;
static unsigned int n_snap, want, passes;
static DEFINE_MUTEX(lock);

static bool ok_ptr(const void *p)
{
	return p && (is_vmalloc_addr(p) || virt_addr_valid(p));
}

struct ctx { void *drv, *job; };

static int entry(struct kretprobe_instance *ri, struct pt_regs *r)
{
	struct ctx *c = (struct ctx *)ri->data;

	c->drv = (void *)r->regs[0];
	c->job = (void *)r->regs[1];
	return 0;
}

static int ret(struct kretprobe_instance *ri, struct pt_regs *r)
{
	struct ctx *c = (struct ctx *)ri->data;
	u8 *drv = c->drv, *job = c->job, *jd;
	const void *src[NPART];
	struct hdr h;
	unsigned int pix, i;
	u8 cur;
	size_t need;

	passes++;
	if (n_snap >= want || !ok_ptr(drv) || !ok_ptr(job))
		return 0;
	jd = *(u8 **)(job + 0x18);
	if (!ok_ptr(jd))
		return 0;
	memset(&h, 0, sizeof(h));
	memcpy(h.magic, "B6IX", 4);
	h.pass = passes;
	h.mode = job[0xc];
	h.clean = job[0x10];
	h.af = jd[0x7b];
	cur = drv[0x35c] & 1;
	h.cur = cur;
	memcpy(&h.x0, job + 0x88, 16);
	h.w = *(u32 *)(drv + 0x74);
	h.h = *(u32 *)(drv + 0x78);
	pix = *(u32 *)(drv + 0x3a0);
	if (pix > MAX_PIX)
		return 0;
	src[0] = *(void **)(drv + 0x320 + cur * 8);
	h.size[0] = *(u32 *)(drv + 0x360);
	src[1] = *(void **)(drv + 0x388);
	h.size[1] = pix;
	src[2] = *(void **)(jd + 0x10);
	h.size[2] = pix;
	src[3] = *(void **)(drv + 0x3d0);
	h.size[3] = pix * 2;
	src[4] = *(void **)(drv + 0x3d8);
	h.size[4] = pix * 4;
	need = sizeof(h);
	for (i = 0; i < NPART; i++) {
		if (!(parts & BIT(i)) || !ok_ptr(src[i]) || h.size[i] > part_max[i])
			h.size[i] = 0;
		need += h.size[i];
	}
	if (used + need > (size_t)max_snaps * SNAP_MAX)
		return 0;
	memcpy(buf + used, &h, sizeof(h));
	used += sizeof(h);
	for (i = 0; i < NPART; i++) {
		memcpy(buf + used, src[i], h.size[i]);
		used += h.size[i];
	}
	n_snap++;
	return 0;
}

static struct kretprobe krp = {
	.kp.symbol_name = "sw_calc_index",
	.entry_handler = entry,
	.handler = ret,
	.data_size = sizeof(struct ctx),
	.maxactive = 4,
};

static ssize_t snaps_read(struct file *f, char __user *u, size_t n, loff_t *o)
{
	ssize_t r;

	mutex_lock(&lock);
	r = simple_read_from_buffer(u, n, o, buf, used);
	mutex_unlock(&lock);
	return r;
}
static const struct file_operations snaps_fops = { .read = snaps_read, .llseek = default_llseek };

static ssize_t ctl_write(struct file *f, const char __user *u, size_t n, loff_t *o)
{
	char s[32];
	unsigned int v;

	if (n >= sizeof(s) || copy_from_user(s, u, n))
		return -EINVAL;
	s[n] = 0;
	mutex_lock(&lock);
	if (sscanf(s, "arm %u", &v) == 1 && v <= max_snaps) {
		used = 0;
		n_snap = 0;
		want = v;
	} else if (!strncmp(s, "disarm", 6)) {
		want = 0;
	} else if (!strncmp(s, "clear", 5)) {
		want = 0;
		used = 0;
		n_snap = 0;
	} else {
		mutex_unlock(&lock);
		return -EINVAL;
	}
	mutex_unlock(&lock);
	return n;
}

static ssize_t ctl_read(struct file *f, char __user *u, size_t n, loff_t *o)
{
	char s[96];
	int l = scnprintf(s, sizeof(s), "snaps %u/%u bytes %zu passes %u parts %#x\n", n_snap, want, used, passes,
			  parts);

	return simple_read_from_buffer(u, n, o, s, l);
}
static const struct file_operations ctl_fops = { .write = ctl_write, .read = ctl_read };

static struct dentry *dir;

static int __init snap_init(void)
{
	int e;

	if (!max_snaps || max_snaps > 16)
		return -EINVAL;
	buf = vmalloc((size_t)max_snaps * SNAP_MAX);
	if (!buf)
		return -ENOMEM;
	e = register_kretprobe(&krp);
	if (e) {
		vfree(buf);
		return e;
	}
	dir = debugfs_create_dir("b6idxsnap", NULL);
	debugfs_create_file("snaps", 0400, dir, NULL, &snaps_fops);
	debugfs_create_file("ctl", 0600, dir, NULL, &ctl_fops);
	return 0;
}

static void __exit snap_exit(void)
{
	unregister_kretprobe(&krp);
	debugfs_remove_recursive(dir);
	vfree(buf);
}

module_init(snap_init);
module_exit(snap_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("read-only per-pass snapshot of the stock e-ink driver's pixel state");
