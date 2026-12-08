// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 e-ink engine, step E0 (docs/eink-engine.md, docs/m4-display-safety.md "E0 review and plan"):
 * waveform frames generated in the kernel with the portable core (eink_core.c) and streamed through the
 * mediatek-drm scanout hook into RDMA0, one per vblank.
 *
 * This spike contains NO panel power path: it never references the TPS65185 driver; the panel rails stay as
 * they are (STANDBY). Its only purpose is to verify, with the rails off, that the kernel produces the same frames
 * as tools/eink_frames.py and puts them on the scanout in time.
 *
 * debugfs b6eink/
 *   run     write "MODE NAME": MODE rt (one frame per vblank) or verify (each frame read back from the scanout
 *           buffer after it was scanned); NAME init_rN (INIT, white -> white), gc16_up_rN (GC16, white ->
 *           ramp16), gc16_down_rN (GC16, ramp16 -> white), N = temperature range 0..13. Blocks until done.
 *   result  text report of the last run (see eink_report)
 * The CRTC must be enabled (a KMS client holds a mode, e.g. b6e0). Waveform: firmware b6/waveform.bin.
 */
#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/kthread.h>
#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#include <drm/drm_crtc.h>
#include <drm/drm_device.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_print.h>
#include <drm/drm_vblank.h>

#include "mtk_crtc.h"
#include "mtk_plane.h"
#include "eink_core.h"

#define EINK_FW_NAME	"b6/waveform.bin"
#define RING		3		/* scanout ring; buffer RING = the all-zero idle frame */
#define MAX_FRAMES	128
#define WAIT_MS		500		/* per wait for the IRQ; a vblank is 12.13 ms */
#define PIXELS		((size_t)EINK_LW * EINK_LH)

enum { RUN_IDLE, RUN_ACTIVE, RUN_DONE, RUN_ABORT };
static const char *const run_state[] = { "idle", "active", "done", "abort" };

struct mtk_eink {
	struct drm_device *drm;
	struct drm_crtc *crtc;
	struct dentry *dir;
	struct mutex lock;		/* one run at a time; result */
	const struct firmware *fw;
	struct eink_wf wf;
	u8 *ctrl;			/* control template */
	char result[768];

	/* run, process context */
	char name[32];
	bool verify;
	int n;				/* waveform frames */
	u8 *frames;			/* n x EINK_FRAME_SIZE */
	u64 fnv_all;
	u64 fnv[MAX_FRAMES];
	void *buf[RING + 1];
	dma_addr_t dma[RING + 1];
	s64 gen_us_max, copy_us_max;
	int readback, mismatch;
	int err;
	struct completion done;

	/* shared with the vblank IRQ, under irq_lock */
	spinlock_t irq_lock;
	int state;
	bool crtc_off;			/* the CRTC was disabled under the run */
	int filled[RING];		/* frame number held by ring buffer i, -1 = none */
	int release;			/* highest frame the IRQ may latch (n = idle frame) */
	int latched;			/* frames latched so far; n + 1 = idle latched */
	u64 vblanks;
	int underruns;
	ktime_t t_last;
	s64 iv_min, iv_max;		/* latch intervals in rt mode, us */
	wait_queue_head_t wq;
};

static struct mtk_eink *the_eink;

/* vblank IRQ (under the CRTC's config_lock): pick the next buffer for layer 0 */
static bool eink_vblank(void *ctx, struct mtk_plane_state *st)
{
	struct mtk_eink *e = ctx;
	ktime_t now = ktime_get();
	dma_addr_t a = 0;
	bool write = false;
	int k;

	spin_lock(&e->irq_lock);
	e->vblanks++;
	if (e->state != RUN_ACTIVE)
		goto out;
	k = e->latched;
	if (k > e->n) {				/* idle frame is being scanned: done */
		e->state = RUN_DONE;
		goto out;
	}
	if (k > e->release)			/* verify mode: hold the current frame */
		goto out;
	if (k == e->n) {
		a = e->dma[RING];
	} else if (e->filled[k % RING] == k) {
		a = e->dma[k % RING];
	} else {				/* frame not ready: underrun */
		e->underruns++;
		if (e->verify)
			goto out;
		a = e->dma[RING];		/* rt: abort to the idle frame */
		e->state = RUN_ABORT;
		write = true;
		goto set;
	}
	if (k > 0 && !e->verify) {
		s64 iv = ktime_us_delta(now, e->t_last);

		if (iv < e->iv_min)
			e->iv_min = iv;
		if (iv > e->iv_max)
			e->iv_max = iv;
	}
	e->t_last = now;
	e->latched = k + 1;
	write = true;
set:
	st->pending.enable = true;
	st->pending.addr = a;
	st->pending.pitch = EINK_FW * 3;
	st->pending.format = DRM_FORMAT_BGR888;
	st->pending.width = EINK_FW;
	st->pending.height = EINK_FH;
out:
	spin_unlock(&e->irq_lock);
	wake_up(&e->wq);
	return write;
}

static void eink_disabled(void *ctx)
{
	struct mtk_eink *e = ctx;
	unsigned long flags;

	spin_lock_irqsave(&e->irq_lock, flags);
	if (e->state == RUN_ACTIVE)
		e->state = RUN_ABORT;
	e->crtc_off = true;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	wake_up(&e->wq);
}

static const struct mtk_crtc_scanout_hook eink_hook = {
	.vblank = eink_vblank,
	.disabled = eink_disabled,
};

static int eink_get(struct mtk_eink *e, int *field)
{
	unsigned long flags;
	int v;

	spin_lock_irqsave(&e->irq_lock, flags);
	v = *field;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return v;
}

static u64 eink_vblanks(struct mtk_eink *e)
{
	unsigned long flags;
	u64 v;

	spin_lock_irqsave(&e->irq_lock, flags);
	v = e->vblanks;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return v;
}

/* wait until cond or the run left RUN_ACTIVE; -ETIMEDOUT / -ECANCELED */
#define eink_wait(e, cond) ({							\
	long __r = wait_event_timeout((e)->wq,					\
		(cond) || eink_get(e, &(e)->state) != RUN_ACTIVE,		\
		msecs_to_jiffies(WAIT_MS));					\
	!__r ? -ETIMEDOUT : eink_get(e, &(e)->state) != RUN_ACTIVE ? -ECANCELED : 0; })

/* write-only copy of frame f into ring buffer b (the scanout buffers are write-combined: never read in rt) */
static void eink_fill(struct mtk_eink *e, int f)
{
	ktime_t t0 = ktime_get();
	unsigned long flags;
	s64 us;

	memcpy(e->buf[f % RING], e->frames + (size_t)f * EINK_FRAME_SIZE, EINK_FRAME_SIZE);
	wmb();
	us = ktime_us_delta(ktime_get(), t0);
	if (us > e->copy_us_max)
		e->copy_us_max = us;
	spin_lock_irqsave(&e->irq_lock, flags);
	e->filled[f % RING] = f;
	spin_unlock_irqrestore(&e->irq_lock, flags);
}

static void eink_set_release(struct mtk_eink *e, int r)
{
	unsigned long flags;

	spin_lock_irqsave(&e->irq_lock, flags);
	e->release = r;
	spin_unlock_irqrestore(&e->irq_lock, flags);
}

static int eink_stream(struct mtk_eink *e)
{
	unsigned long flags;
	int f, r = 0, pre = e->verify ? 1 : min(e->n, RING);

	spin_lock_irqsave(&e->irq_lock, flags);
	for (f = 0; f < RING; f++)
		e->filled[f] = -1;
	e->latched = 0;
	e->underruns = 0;
	e->iv_min = S64_MAX;
	e->iv_max = 0;
	e->release = e->verify ? 0 : e->n;
	e->state = RUN_IDLE;
	e->crtc_off = false;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	for (f = 0; f < pre; f++)
		eink_fill(e, f);

	/*
	 * Keep the vblank IRQ on for the whole run: DRM switches it off vblankoffdelay (5 s) after the last
	 * reference (E0 trial 1: runs stalled ~5 s after the modeset).
	 */
	r = drm_crtc_vblank_get(e->crtc);
	if (r)
		return r;
	spin_lock_irqsave(&e->irq_lock, flags);
	e->state = RUN_ACTIVE;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	r = mtk_crtc_set_scanout_hook(e->crtc, &eink_hook, e);
	if (r) {
		spin_lock_irqsave(&e->irq_lock, flags);
		e->state = RUN_IDLE;
		spin_unlock_irqrestore(&e->irq_lock, flags);
		drm_crtc_vblank_put(e->crtc);
		return r;
	}

	if (!e->verify) {
		/* ring buffer of frame f last held frame f - RING; free once frame f - 1 is latched */
		for (f = RING; f < e->n && !r; f++) {
			r = eink_wait(e, eink_get(e, &e->latched) >= f);
			if (!r)
				eink_fill(e, f);
		}
	} else {
		for (f = 0; f < e->n && !r; f++) {
			u64 v0;

			if (f)
				eink_fill(e, f);	/* frame f - 1 latched, so buffer of f - RING is free */
			eink_set_release(e, f);
			r = eink_wait(e, eink_get(e, &e->latched) > f);
			if (r)
				break;
			v0 = eink_vblanks(e);	/* frame f scanned completely at least once */
			r = eink_wait(e, eink_vblanks(e) >= v0 + 2);
			if (r)
				break;
			e->readback++;
			if (eink_fnv64(e->buf[f % RING], EINK_FRAME_SIZE) != e->fnv[f])
				e->mismatch++;
		}
		if (!r)
			eink_set_release(e, e->n);
	}
	if (!r)
		r = eink_wait(e, false) == -ECANCELED ? 0 : -ETIMEDOUT;	/* until done or abort */

	mtk_crtc_clear_scanout_hook(e->crtc);
	/*
	 * The user's plane is rewritten at the next vblank; after one more no ring buffer is scanned any more.
	 * A disabled CRTC (hardware stopped, hook removed by atomic_disable) has no vblanks to wait for.
	 */
	if (!e->crtc_off) {
		drm_crtc_wait_one_vblank(e->crtc);
		drm_crtc_wait_one_vblank(e->crtc);
	}
	drm_crtc_vblank_put(e->crtc);
	return r;
}

static int eink_worker(void *arg)
{
	struct mtk_eink *e = arg;

	e->err = eink_stream(e);
	complete(&e->done);
	return 0;
}

/* layer images */
static void eink_image(u8 *img, bool ramp)
{
	if (!ramp) {
		memset(img, 0xff, PIXELS);
		return;
	}
	/* 16 bands across the portrait screen, black at the left (eink_frames.named_image("ramp16")) */
	for (int y = 0; y < EINK_LH; y++)
		memset(img + (size_t)y * EINK_LW, ((EINK_LH - 1 - y) * 16 / EINK_LH) * 17, EINK_LW);
}

static void eink_free_run(struct mtk_eink *e)
{
	struct device *dev = mtk_crtc_dma_dev_get(e->crtc);

	for (int i = 0; i <= RING; i++)
		if (e->buf[i]) {
			dma_free_wc(dev, EINK_FRAME_SIZE, e->buf[i], e->dma[i]);
			e->buf[i] = NULL;
		}
	vfree(e->frames);
	e->frames = NULL;
}

static int eink_prepare(struct mtk_eink *e, int slot, int ti, bool old_ramp, bool new_ramp)
{
	struct device *dev = mtk_crtc_dma_dev_get(e->crtc);
	const u8 *tab;
	u8 *old = NULL, *img = NULL;
	u16 *idx = NULL;
	int r, n;

	if (!e->fw) {
		r = request_firmware(&e->fw, EINK_FW_NAME, e->drm->dev);
		if (r)
			return r;
		r = eink_wf_parse(&e->wf, e->fw->data, e->fw->size);
		if (r) {
			release_firmware(e->fw);
			e->fw = NULL;
			return r;
		}
	}
	r = eink_wf_table(&e->wf, slot, ti, &tab, &n);
	if (r)
		return r;
	if (n > MAX_FRAMES)
		return -E2BIG;
	e->n = n;

	old = vmalloc(PIXELS);
	img = vmalloc(PIXELS);
	idx = vmalloc(PIXELS * sizeof(*idx));
	e->frames = vmalloc((size_t)n * EINK_FRAME_SIZE);
	r = -ENOMEM;
	if (!old || !img || !idx || !e->frames)
		goto out;
	eink_image(old, old_ramp);
	eink_image(img, new_ramp);
	for (size_t i = 0; i < PIXELS; i++)
		old[i] &= 0xf0;			/* "last" keeps 16 levels */
	eink_index(idx, old, img, NULL);
	e->fnv_all = EINK_FNV_INIT;
	for (int f = 0; f < n; f++) {
		u8 *out = e->frames + (size_t)f * EINK_FRAME_SIZE;
		ktime_t t0 = ktime_get();
		s64 us;

		eink_frame(out, e->ctrl, tab + (size_t)f * EINK_TAB, idx, NULL);
		us = ktime_us_delta(ktime_get(), t0);
		if (us > e->gen_us_max)
			e->gen_us_max = us;
		e->fnv[f] = eink_fnv64(out, EINK_FRAME_SIZE);
		e->fnv_all = eink_fnv64_add(e->fnv_all, out, EINK_FRAME_SIZE);
		cond_resched();
	}
	for (int i = 0; i <= RING; i++) {
		e->buf[i] = dma_alloc_wc(dev, EINK_FRAME_SIZE, &e->dma[i], GFP_KERNEL);
		if (!e->buf[i])
			goto out;
		if (upper_32_bits(e->dma[i] + EINK_FRAME_SIZE - 1)) {	/* RDMA takes a 32-bit address */
			r = -ERANGE;
			goto out;
		}
	}
	memset(e->buf[RING], 0, EINK_FRAME_SIZE);
	wmb();
	r = 0;
out:
	vfree(old);
	vfree(img);
	vfree(idx);
	return r;
}

static void eink_report(struct mtk_eink *e, int r)
{
	bool ok = !r && e->state == RUN_DONE && e->latched == e->n + 1 && !e->underruns &&
		  (!e->verify || (e->readback == e->n && !e->mismatch));

	scnprintf(e->result, sizeof(e->result),
		  "name %s mode %s\nframes %d fnv %016llx\ngen_us_max %lld copy_us_max %lld\n"
		  "latched %d underruns %d state %s\ninterval_us %lld %lld\nreadback %d mismatch %d\n"
		  "error %d\nstatus %s\n",
		  e->name, e->verify ? "verify" : "rt", e->n, e->fnv_all, e->gen_us_max, e->copy_us_max,
		  e->latched, e->underruns, run_state[e->state],
		  e->iv_max ? e->iv_min : 0, e->iv_max, e->readback, e->mismatch, r, ok ? "ok" : "fail");
}

static int eink_run(struct mtk_eink *e, const char *cmd)
{
	char mode[8], name[32];
	struct task_struct *t;
	int slot, ti, r;
	bool old_ramp = false, new_ramp = false;

	if (sscanf(cmd, "%7s %31s", mode, name) != 2)
		return -EINVAL;
	if (strcmp(mode, "rt") && strcmp(mode, "verify"))
		return -EINVAL;
	if (sscanf(name, "init_r%d", &ti) == 1) {
		slot = EINK_INIT;
	} else if (sscanf(name, "gc16_up_r%d", &ti) == 1) {
		slot = EINK_GC16;
		new_ramp = true;
	} else if (sscanf(name, "gc16_down_r%d", &ti) == 1) {
		slot = EINK_GC16;
		old_ramp = true;
	} else {
		return -EINVAL;
	}
	if (ti < 0 || ti > 13)
		return -EINVAL;

	strscpy(e->name, name, sizeof(e->name));
	e->verify = !strcmp(mode, "verify");
	e->n = 0;
	e->fnv_all = 0;
	e->gen_us_max = e->copy_us_max = 0;
	e->readback = e->mismatch = 0;
	e->latched = e->underruns = 0;
	e->iv_min = e->iv_max = 0;
	e->state = RUN_IDLE;

	r = eink_prepare(e, slot, ti, old_ramp, new_ramp);
	if (!r) {
		reinit_completion(&e->done);
		t = kthread_run(eink_worker, e, "b6eink");
		if (IS_ERR(t)) {
			r = PTR_ERR(t);
		} else {
			sched_set_fifo(t);
			wait_for_completion(&e->done);
			r = e->err;
		}
	}
	eink_free_run(e);
	eink_report(e, r);
	drm_info(e->drm, "b6eink: %s %s: %d frames, fnv %016llx, latched %d, underruns %d, %s (%d)\n",
		 mode, name, e->n, e->fnv_all, e->latched, e->underruns, run_state[e->state], r);
	return r;
}

static ssize_t eink_run_write(struct file *file, const char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	char cmd[48];
	int r;

	if (len >= sizeof(cmd))
		return -EINVAL;
	if (copy_from_user(cmd, ubuf, len))
		return -EFAULT;
	cmd[len] = 0;
	r = mutex_lock_interruptible(&e->lock);
	if (r)
		return r;
	r = eink_run(e, cmd);
	mutex_unlock(&e->lock);
	return r ? r : len;
}

static ssize_t eink_result_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	ssize_t r;

	mutex_lock(&e->lock);
	r = simple_read_from_buffer(ubuf, len, pos, e->result, strlen(e->result));
	mutex_unlock(&e->lock);
	return r;
}

static const struct file_operations eink_run_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = eink_run_write,
};

static const struct file_operations eink_result_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = eink_result_read,
};

int mtk_eink_init(struct drm_device *drm)
{
	struct mtk_eink *e;
	struct drm_crtc *crtc;

	crtc = list_first_entry_or_null(&drm->mode_config.crtc_list, struct drm_crtc, head);
	if (!crtc)
		return -ENODEV;
	e = kzalloc(sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->ctrl = vmalloc(EINK_FW * EINK_FH);
	if (!e->ctrl) {
		kfree(e);
		return -ENOMEM;
	}
	eink_template(&eink_b6_timing, e->ctrl);
	e->drm = drm;
	e->crtc = crtc;
	mutex_init(&e->lock);
	spin_lock_init(&e->irq_lock);
	init_waitqueue_head(&e->wq);
	init_completion(&e->done);
	strscpy(e->result, "no run\n", sizeof(e->result));
	e->dir = debugfs_create_dir("b6eink", NULL);
	debugfs_create_file("run", 0200, e->dir, e, &eink_run_fops);
	debugfs_create_file("result", 0400, e->dir, e, &eink_result_fops);
	the_eink = e;
	drm_info(drm, "b6eink: e-ink engine spike on CRTC %d (no panel power path)\n", drm_crtc_index(crtc));
	return 0;
}

void mtk_eink_fini(struct drm_device *drm)
{
	struct mtk_eink *e = the_eink;

	if (!e || e->drm != drm)
		return;
	debugfs_remove_recursive(e->dir);
	mutex_lock(&e->lock);		/* no run in progress */
	mutex_unlock(&e->lock);
	release_firmware(e->fw);
	vfree(e->ctrl);
	kfree(e);
	the_eink = NULL;
}
