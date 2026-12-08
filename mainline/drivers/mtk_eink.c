// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 e-ink engine (docs/eink-engine.md; safety review docs/m4-display-safety.md "E2 review and plan").
 *
 * CRTC 0 of mediatek-drm is the e-ink CRTC (patch 0015): user space sees the panel (1072 x 1448 portrait, mode
 * from panel-b6-eink) and a primary plane in R8 or XRGB8888 that is never scanned out. Each commit's damage
 * (FB_DAMAGE_CLIPS, else the whole plane) is copied into the engine's screen image (rotated to the driver layer,
 * 1448 x 1072); a worker thread turns pending damage into one update at a time:
 *   mode (plane property "eink waveform": auto, gc16, du, init, gl16, glr16; "eink full refresh"), temperature
 *   range, per-pixel index / last (eink_core), all frames generated before power on (3 threads, fast path),
 *   power on (b6-epd-pmic, window = frames x 12.13 ms + 150 ms), frames streamed one per vblank through the
 *   CRTC's vblank IRQ (ring of 3 + the all-zero idle frame), idle frame latched, power off.
 * Rules (review E2): the first update after boot is INIT, full screen, range 13 (as LK); an aborted or refused
 * update marks its area unknown and the next update over it is GC16; no latch for 25 ms (engine watchdog) or a
 * frame not ready (underrun) aborts: idle frame, power off. The vblank IRQ is held on while the CRTC is enabled.
 * Disabling the CRTC waits for the running update (bounded by the watchdog) and powers off before the hardware
 * stops. Without CONFIG_B6_EPD_PMIC_POWER the power calls are a logging stub (rails stay off: test builds E2a).
 *
 * debugfs b6eink/: last (report of the last update), state, hash (0/1: FNV of every update's frames),
 * fault (CONFIG_DRM_MEDIATEK_EINK_FAULTS only: "skip_copy K", "stall_ms N", "none").
 */
#include <linux/atomic.h>
#include <linux/b6-eink.h>
#include <linux/completion.h>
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

#include <drm/drm_atomic.h>
#include <drm/drm_crtc.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_device.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_plane.h>
#include <drm/drm_print.h>
#include <drm/drm_property.h>
#include <drm/drm_rect.h>
#include <drm/drm_vblank.h>

#include "mtk_crtc.h"
#include "mtk_plane.h"
#include "eink_core.h"


#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS) && IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
#error "e-ink fault injection must never be in a build that can power the panel"
#endif

#define EINK_FW_NAME	"b6/waveform.bin"
#define SW		EINK_LH		/* screen (portrait) width = layer height */
#define SH		EINK_LW		/* screen height = layer width */
#define PIXELS		((size_t)EINK_LW * EINK_LH)
#define RING		3		/* scanout ring; buffer RING = the all-zero idle frame */
#define MAX_FRAMES	64
#define GEN_THREADS	3
#define FRAME_US	12130
#define WDOG_MS		25		/* engine watchdog: no latch for two frame periods */
#define WINDOW_MARGIN_MS 150
#define WINDOW_MAX_MS	2000
#define INIT_RANGE	13		/* LK's INIT: "temp=48" on every boot */
#define TEMP_MIN	0
#define TEMP_MAX	50
#define TEMP_TOL	2		/* power-on reading may differ this much from the one the frames used */

enum { WF_AUTO, WF_GC16, WF_DU, WF_INIT, WF_GL16, WF_GLR16, WF_N };
static const struct drm_prop_enum_list wf_names[] = {
	{ WF_AUTO, "auto" }, { WF_GC16, "gc16" }, { WF_DU, "du" },
	{ WF_INIT, "init" }, { WF_GL16, "gl16" }, { WF_GLR16, "glr16" },
};
static const int wf_slot[WF_N] = { -1, EINK_GC16, EINK_DU, EINK_INIT, EINK_GL16, EINK_GLR16 };
static const int wf_rank[WF_N] = { 0, 4, 1, 5, 2, 3 };	/* merging pending requests: the stronger wins */

enum { S_IDLE, S_ACTIVE, S_DONE, S_ABORT };
static const char *const state_name[] = { "idle", "active", "done", "abort" };

struct mtk_eink {
	struct drm_device *drm;
	struct drm_crtc *crtc;
	struct drm_plane *plane;
	struct device *dma_dev;
	struct dentry *dir;
	struct drm_display_mode hw;
	const struct firmware *fw;
	struct eink_wf wf;
	u8 *ctrl;

	/* screen state, img_lock */
	struct mutex img_lock;
	u8 *cur;			/* screen content in layer coordinates (8 bit) */
	u8 *last;			/* driver's last image (16 levels), changed only by the worker */
	u16 *idx;
	bool known;			/* panel content known (first INIT done) */
	bool pend, pend_full;
	struct eink_rect pend_area;
	int pend_wf;
	u32 pend_commits;
	bool unk_valid;
	struct eink_rect unk;		/* area of an aborted/refused update: next update over it is GC16 */
	u8 *row;			/* one screen row read from the frame buffer */
	s64 copy_us_max;

	/* frames: generated before power on, each initialised from the template once */
	u8 *frames[MAX_FRAMES];
	void *buf[RING + 1];
	dma_addr_t dma[RING + 1];

	/* generation threads */
	struct task_struct *gen[GEN_THREADS];
	wait_queue_head_t gen_wq;
	struct completion gen_done;
	const u8 *job_tabs;
	struct eink_rect job_area;
	int job_n;
	atomic_t job_next, job_left;
	unsigned int job_seq;

	/* worker */
	struct task_struct *worker;
	wait_queue_head_t work_wq;
	struct mutex run_lock;		/* held for one update; disable() waits on it */
	bool enabled, stopping, vbl_ref;
	bool hw_ok;			/* the CRTC runs the 432 x 1089 hardware timing (H10), checked at enable */

	/* shared with the vblank IRQ, irq_lock */
	spinlock_t irq_lock;
	int state, n, latched, underruns, shown;
	int filled[RING];
	u64 vblanks;
	ktime_t t_last;
	s64 iv_min, iv_max;
	wait_queue_head_t wq;
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	int fault_skip, fault_stall_ms;
	ktime_t stall_until;
#endif

	/* reports, rep_lock */
	struct mutex rep_lock;
	char report[1024];
	u32 seq;
	bool busy;
	bool hash;
	int power_ons, power_offs;
};

static struct mtk_eink *the_eink;

/* ------------------------------------------------------------------ power (real or stub) */

/* *temp: the temperature read by the power on (stub: unchanged) */
static int eink_power_on(struct mtk_eink *e, u32 window_ms, int *temp)
{
	e->power_ons++;
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	return b6_epd_power_on(window_ms, temp);
#else
	drm_dbg_driver(e->drm, "b6eink: power on (stub, rails stay off), window %u ms, %d C\n", window_ms, *temp);
	return 0;
#endif
}

static void eink_power_off(struct mtk_eink *e)
{
	e->power_offs++;
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	b6_epd_power_off();
#endif
}

/* ------------------------------------------------------------------ vblank IRQ */

static void eink_set_buf(struct mtk_plane_state *st, dma_addr_t a)
{
	st->pending.enable = true;
	st->pending.addr = a;
	st->pending.pitch = EINK_FW * 3;
	st->pending.format = DRM_FORMAT_BGR888;
	st->pending.width = EINK_FW;
	st->pending.height = EINK_FH;
}

/* IRQ context, under the CRTC's config_lock */
static bool eink_vblank(void *ctx, struct mtk_plane_state *st)
{
	struct mtk_eink *e = ctx;
	ktime_t now = ktime_get();
	bool write = false;
	int k, b = RING;

	spin_lock(&e->irq_lock);
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	if (ktime_before(now, e->stall_until)) {	/* injected: this vblank is not handled */
		spin_unlock(&e->irq_lock);
		return false;
	}
#endif
	e->vblanks++;
	if (e->state == S_ACTIVE) {
		k = e->latched;
		if (k > e->n) {				/* idle frame scanned once: done */
			e->state = S_DONE;
		} else if (k == e->n || e->filled[k % RING] == k) {
			b = k == e->n ? RING : k % RING;
			if (k > 0) {
				s64 iv = ktime_us_delta(now, e->t_last);

				e->iv_min = min(e->iv_min, iv);
				e->iv_max = max(e->iv_max, iv);
			}
			e->t_last = now;
			e->latched = k + 1;
			write = true;
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
			if (e->fault_stall_ms && k == 3) {
				e->stall_until = ktime_add_ms(now, e->fault_stall_ms);
				e->fault_stall_ms = 0;
			}
#endif
		} else {				/* frame not ready: abort to the idle frame */
			e->underruns++;
			e->state = S_ABORT;
			write = true;
		}
	} else if (e->shown != RING) {			/* not streaming: idle frame */
		write = true;
	}
	if (write) {
		eink_set_buf(st, e->dma[b]);
		e->shown = b;
	}
	spin_unlock(&e->irq_lock);
	wake_up(&e->wq);
	return write;
}

/* CRTC hardware init: layer 0 configured disabled (as upstream: no layer before the CRTC is enabled); the first
 * vblank IRQ enables it with the idle frame */
static void eink_scanout(void *ctx, struct mtk_plane_state *st)
{
	struct mtk_eink *e = ctx;
	unsigned long flags;

	spin_lock_irqsave(&e->irq_lock, flags);
	eink_set_buf(st, e->dma[RING]);
	st->pending.enable = false;
	e->shown = -1;
	e->state = S_IDLE;
	spin_unlock_irqrestore(&e->irq_lock, flags);
}

/* ------------------------------------------------------------------ KMS callbacks */

static bool eink_mode_fixup(void *ctx, const struct drm_display_mode *mode, struct drm_display_mode *adj)
{
	struct mtk_eink *e = ctx;

	if (mode->hdisplay != SW || mode->vdisplay != SH)
		return false;
	drm_mode_copy(adj, &e->hw);
	drm_mode_set_crtcinfo(adj, 0);		/* crtc_* timing: vblank timestamps (trial E2a run 1: dotclock = 0) */
	return true;
}

static int eink_plane_check(void *ctx, struct mtk_plane_state *ms)
{
	struct drm_plane_state *s = &ms->base;
	struct drm_gem_dma_object *obj;

	if (!s->fb)
		return 0;
	if (s->crtc_x || s->crtc_y || s->crtc_w != SW || s->crtc_h != SH || s->src_x || s->src_y ||
	    s->src_w != SW << 16 || s->src_h != SH << 16)
		return -EINVAL;			/* one full-screen plane, no offsets, no scaling */
	obj = drm_fb_dma_get_gem_obj(s->fb, 0);
	if (!obj || !obj->vaddr)
		return -EINVAL;			/* the engine reads the buffer with the CPU */
	if (ms->eink_waveform >= WF_N)
		return -EINVAL;
	return 0;
}

static void eink_enable(void *ctx)
{
	struct mtk_eink *e = ctx;
	const struct drm_display_mode *adj = &e->crtc->state->adjusted_mode;

	/* H10: the pipeline must run the hardware timing, never the user-visible mode */
	e->hw_ok = adj->hdisplay == EINK_FW && adj->vdisplay == EINK_FH && adj->clock == e->hw.clock;
	if (!e->hw_ok)
		drm_err(e->drm, "b6eink: CRTC runs %dx%d %d kHz, not the hardware timing: updates refused\n",
			adj->hdisplay, adj->vdisplay, adj->clock);
	/* the vblank IRQ stays on while the CRTC is enabled (E0: DRM's off-delay stalled the hook) */
	e->vbl_ref = !drm_crtc_vblank_get(e->crtc);
	if (!e->vbl_ref)
		drm_err(e->drm, "b6eink: no vblank reference: updates will time out and abort\n");
	mutex_lock(&e->img_lock);
	e->enabled = true;
	e->stopping = false;
	mutex_unlock(&e->img_lock);
	wake_up(&e->work_wq);
}

static void eink_update(struct mtk_eink *e);

static void eink_disable(void *ctx)
{
	struct mtk_eink *e = ctx;
	ktime_t t0 = ktime_get();

	/*
	 * Drain (E3): wait for a running update (its waits are bounded by the engine watchdog), then run the
	 * pending one here as well, so the last image a client committed before switching the display off
	 * (sleep screen) is shown; no commit can arrive meanwhile (DRM orders commits on this CRTC). At most
	 * two updates, each bounded by its PMIC window. Then rails off for sure.
	 */
	mutex_lock(&e->run_lock);
	eink_update(e);
	mutex_lock(&e->img_lock);
	e->stopping = true;
	mutex_unlock(&e->img_lock);
	eink_power_off(e);
	e->enabled = false;
	mutex_unlock(&e->run_lock);
	if (e->vbl_ref)
		drm_crtc_vblank_put(e->crtc);
	e->vbl_ref = false;
	drm_info(e->drm, "b6eink: CRTC disabled after %lld ms, power off\n", ktime_ms_delta(ktime_get(), t0));
}

static struct eink_rect rect_union(struct eink_rect a, struct eink_rect b)
{
	return (struct eink_rect){ min(a.l, b.l), min(a.t, b.t), max(a.r, b.r), max(a.b, b.b) };
}

static bool rect_overlap(struct eink_rect a, struct eink_rect b)
{
	return a.l <= b.r && b.l <= a.r && a.t <= b.b && b.t <= a.b;
}

static void mark_unknown(struct mtk_eink *e, struct eink_rect a)
{
	e->unk = e->unk_valid ? rect_union(e->unk, a) : a;
	e->unk_valid = true;
}

/* screen damage (exclusive x2/y2) -> layer rectangle, as eink_screen_rect_to_layer */
static struct eink_rect screen_to_layer(const struct drm_rect *c)
{
	return eink_screen_rect_to_layer((struct eink_rect){ c->x1, c->y1, c->x2 - 1, c->y2 - 1 });
}

/* copy one damage rectangle of the frame buffer into cur (img_lock held); layer (cy, LH-1-cx) = screen (cx, cy) */
static void eink_copy(struct mtk_eink *e, struct drm_framebuffer *fb, const struct drm_rect *c)
{
	struct drm_gem_dma_object *obj = drm_fb_dma_get_gem_obj(fb, 0);
	const u8 *src = (const u8 *)obj->vaddr + fb->offsets[0];
	int cpp = fb->format->cpp[0], w = c->x2 - c->x1;

	for (int cy = c->y1; cy < c->y2; cy++) {
		/* one sequential read of the (write-combined) buffer row, then convert and rotate from cache */
		memcpy(e->row, src + (size_t)cy * fb->pitches[0] + (size_t)c->x1 * cpp, (size_t)w * cpp);
		for (int i = 0; i < w; i++) {
			int cx = c->x1 + i;
			u8 v;

			if (cpp == 1) {
				v = e->row[i];
			} else {	/* XRGB8888 little endian: B G R X; Y = (76 R + 150 G + 29 B) / 256 */
				const u8 *p = e->row + i * 4;

				v = (u8)((76 * p[2] + 150 * p[1] + 29 * p[0]) >> 8);
			}
			e->cur[(size_t)(EINK_LH - 1 - cx) * EINK_LW + cy] = v;
		}
	}
}

static void eink_commit(void *ctx, struct drm_atomic_commit *state)
{
	struct mtk_eink *e = ctx;
	struct drm_plane_state *os = drm_atomic_get_old_plane_state(state, e->plane);
	struct drm_plane_state *ns = drm_atomic_get_new_plane_state(state, e->plane);
	struct drm_atomic_helper_damage_iter iter;
	struct drm_rect clip, full = DRM_RECT_INIT(0, 0, SW, SH);
	struct eink_rect area = { 0 };
	bool any = false, fullref;
	ktime_t t0 = ktime_get();
	int wf;

	if (!ns || !os || !ns->fb || !ns->visible)
		return;
	fullref = to_mtk_plane_state(ns)->eink_full;
	wf = (int)to_mtk_plane_state(ns)->eink_waveform;

	mutex_lock(&e->img_lock);
	if (fullref) {
		eink_copy(e, ns->fb, &full);
		area = screen_to_layer(&full);
		any = true;
	} else {
		drm_atomic_helper_damage_iter_init(&iter, os, ns);
		drm_atomic_for_each_plane_damage(&iter, &clip) {
			struct eink_rect r;

			if (!drm_rect_intersect(&clip, &full))
				continue;
			eink_copy(e, ns->fb, &clip);
			r = screen_to_layer(&clip);
			area = any ? rect_union(area, r) : r;
			any = true;
		}
	}
	if (any) {
		e->pend_area = e->pend ? rect_union(e->pend_area, area) : area;
		e->pend_wf = e->pend && wf_rank[e->pend_wf] > wf_rank[wf] ? e->pend_wf : wf;
		e->pend_full |= fullref;
		e->pend_commits++;
		e->pend = true;
		e->copy_us_max = max_t(s64, e->copy_us_max, ktime_us_delta(ktime_get(), t0));
	}
	mutex_unlock(&e->img_lock);
	if (any)
		wake_up(&e->work_wq);
}

static const struct mtk_crtc_eink_ops eink_ops = {
	.vblank = eink_vblank,
	.scanout = eink_scanout,
	.mode_fixup = eink_mode_fixup,
	.plane_check = eink_plane_check,
	.enable = eink_enable,
	.disable = eink_disable,
	.commit = eink_commit,
};

/* ------------------------------------------------------------------ generation */

static int eink_gen_thread(void *arg)
{
	struct mtk_eink *e = arg;
	unsigned int seen = 0;
	int f;

	while (!kthread_should_stop()) {
		wait_event_interruptible(e->gen_wq, kthread_should_stop() || READ_ONCE(e->job_seq) != seen);
		if (kthread_should_stop())
			break;
		seen = READ_ONCE(e->job_seq);
		smp_rmb();
		while ((f = atomic_inc_return(&e->job_next) - 1) < e->job_n)
			eink_frame_rows(e->frames[f], e->job_tabs + (size_t)f * EINK_TAB, e->idx, &e->job_area,
					0, EINK_LH);
		if (atomic_dec_and_test(&e->job_left))
			complete(&e->gen_done);
	}
	return 0;
}

/* all n frames of table tabs for area into e->frames; 0, -ENOMEM or -ETIMEDOUT */
static int eink_generate(struct mtk_eink *e, const u8 *tabs, int n, struct eink_rect area)
{
	for (int f = 0; f < n; f++) {
		if (e->frames[f])
			continue;
		e->frames[f] = vmalloc(EINK_FRAME_SIZE);
		if (!e->frames[f])
			return -ENOMEM;
		eink_frame_init(e->frames[f], e->ctrl);
	}
	e->job_tabs = tabs;
	e->job_n = n;
	e->job_area = area;
	atomic_set(&e->job_next, 0);
	atomic_set(&e->job_left, GEN_THREADS);
	reinit_completion(&e->gen_done);
	smp_wmb();
	WRITE_ONCE(e->job_seq, e->job_seq + 1);
	wake_up_all(&e->gen_wq);
	return wait_for_completion_timeout(&e->gen_done, msecs_to_jiffies(2000)) ? 0 : -ETIMEDOUT;
}

/* ------------------------------------------------------------------ streaming */

static int irq_get(struct mtk_eink *e, int *field)
{
	unsigned long flags;
	int v;

	spin_lock_irqsave(&e->irq_lock, flags);
	v = *field;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return v;
}

static u64 irq_vblanks(struct mtk_eink *e)
{
	unsigned long flags;
	u64 v;

	spin_lock_irqsave(&e->irq_lock, flags);
	v = e->vblanks;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return v;
}

/*
 * Wait for cond. Engine watchdog: -ETIMEDOUT when no vblank was handled for WDOG_MS (the timeout restarts on
 * every vblank: one wait may span several frames, trial E2a run 1); -ECANCELED when the run left S_ACTIVE.
 */
#define eink_wait(e, cond) ({									\
	int __r;										\
	for (;;) {										\
		u64 __v = irq_vblanks(e);							\
		long __t = wait_event_timeout((e)->wq, (cond) ||				\
					      irq_get(e, &(e)->state) != S_ACTIVE ||		\
					      irq_vblanks(e) != __v, msecs_to_jiffies(WDOG_MS));	\
		if (irq_get(e, &(e)->state) != S_ACTIVE) {					\
			__r = -ECANCELED;							\
			break;									\
		}										\
		if (cond) {									\
			__r = 0;								\
			break;									\
		}										\
		if (!__t && irq_vblanks(e) == __v) {						\
			__r = -ETIMEDOUT;							\
			break;									\
		}										\
	}											\
	__r; })

static void eink_fill(struct mtk_eink *e, int f, s64 *copy_max)
{
	ktime_t t0 = ktime_get();
	unsigned long flags;

#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	if (e->fault_skip == f + 1) {			/* injected: frame never copied -> underrun */
		e->fault_skip = 0;
		return;
	}
#endif
	memcpy(e->buf[f % RING], e->frames[f], EINK_FRAME_SIZE);	/* write only, never read back */
	wmb();
	*copy_max = max_t(s64, *copy_max, ktime_us_delta(ktime_get(), t0));
	spin_lock_irqsave(&e->irq_lock, flags);
	e->filled[f % RING] = f;
	spin_unlock_irqrestore(&e->irq_lock, flags);
}

/* stream n frames + idle; returns 0 (done), -ECANCELED (underrun abort), -ETIMEDOUT (watchdog) */
static int eink_stream(struct mtk_eink *e, int n, s64 *copy_max)
{
	unsigned long flags;
	int f, r = 0;

	spin_lock_irqsave(&e->irq_lock, flags);
	for (f = 0; f < RING; f++)
		e->filled[f] = -1;
	e->n = n;
	e->latched = 0;
	e->underruns = 0;
	e->iv_min = S64_MAX;
	e->iv_max = 0;
	e->state = S_IDLE;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	for (f = 0; f < min(n, RING); f++)
		eink_fill(e, f, copy_max);
	spin_lock_irqsave(&e->irq_lock, flags);
	e->state = S_ACTIVE;
	spin_unlock_irqrestore(&e->irq_lock, flags);

	/*
	 * ring buffer of frame f last held frame f - RING; free once frame f - 1 is latched (E0 rule: the register
	 * write for a latch takes effect at the next frame start, so f - RING + 1 latched is not enough)
	 */
	for (f = RING; f < n && !r; f++) {
		r = eink_wait(e, irq_get(e, &e->latched) >= f);
		if (!r)
			eink_fill(e, f, copy_max);
	}
	/* until the idle frame was latched and scanned once (state done), or abort, or watchdog */
	while (!r)
		r = eink_wait(e, false);
	if (r == -ECANCELED && irq_get(e, &e->state) == S_DONE)
		r = 0;
	spin_lock_irqsave(&e->irq_lock, flags);
	if (e->state == S_ACTIVE)
		e->state = S_ABORT;			/* watchdog: the IRQ shows the idle frame when it runs again */
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return r;
}

/* ------------------------------------------------------------------ one update */

static bool area_bw(struct mtk_eink *e, struct eink_rect a)
{
	a = eink_align(a);
	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			size_t i = (size_t)y * EINK_LW + x;
			u8 n = e->cur[i], l = e->last[i];

			if ((n >= 0x10 && n < 0xf0) || (l != 0x00 && l != 0xf0))
				return false;
		}
	return true;
}

static void eink_update(struct mtk_eink *e)
{
	struct eink_rect area;
	int wf, slot = -1, ti = 0, temp = 0, n = 0, r, latched, underruns, st, retemp = 0;
	const u8 *tabs;
	u32 commits;
	bool full, forced = false;
	char why[64] = "";
	s64 gen_us = 0, copy_max = 0, iv_min, iv_max, copy_in;
	u64 fnv = 0;
	ktime_t t0;
	unsigned long flags;
	u32 window = 0, pstat = 0;

	mutex_lock(&e->img_lock);
	if (!e->pend || !e->enabled || e->stopping) {
		mutex_unlock(&e->img_lock);
		return;
	}
	area = e->pend_area;
	wf = e->pend_wf;
	full = e->pend_full;
	commits = e->pend_commits;
	copy_in = e->copy_us_max;
	e->pend = e->pend_full = false;
	e->pend_commits = 0;
	e->copy_us_max = 0;
	mutex_lock(&e->rep_lock);
	e->busy = true;
	e->seq++;
	mutex_unlock(&e->rep_lock);

	if (!e->known) {				/* panel content unknown (LK logo): INIT, full */
		wf = WF_INIT;
		forced = true;
	}
	if (full || wf == WF_INIT)
		area = (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };
	if (e->unk_valid && rect_overlap(area, e->unk) && wf != WF_INIT) {
		area = rect_union(area, e->unk);
		wf = WF_GC16;
		forced = true;
	}
	if (wf == WF_AUTO)
		wf = area_bw(e, area) ? WF_DU : WF_GC16;
	slot = wf_slot[wf];

	if (!e->hw_ok) {
		snprintf(why, sizeof(why), "CRTC not in the hardware timing");
		r = -EINVAL;
		goto refused;
	}
	r = b6_epd_temperature(&temp);
	if (r || temp < TEMP_MIN || temp > TEMP_MAX) {
		snprintf(why, sizeof(why), "temperature %d C (%d)", temp, r);
		r = r ? r : -ERANGE;
		goto refused;
	}
	ti = wf == WF_INIT ? INIT_RANGE : eink_temp_range(&e->wf, temp);
	r = eink_wf_table(&e->wf, slot, ti, &tabs, &n);
	if (r || n < 1 || n > MAX_FRAMES) {
		snprintf(why, sizeof(why), "table slot %d range %d: %d frames (%d)", slot, ti, n, r);
		r = r ? r : -E2BIG;
		goto refused;
	}
	eink_index(e->idx, e->last, e->cur, &area);	/* last now = the update's target */
	mutex_unlock(&e->img_lock);

	/*
	 * H5: the power on reads the temperature again. The reading jitters by +-1 C (trial E2b: 27/28 C on a range
	 * boundary made every update fail), and stock uses a reading up to 10 s old; so only a change of more than
	 * TEMP_TOL C counts: rails off (only the idle frame was on the scanout), regenerate for the new range, once.
	 */
	for (int attempt = 0;; attempt++) {
		int temp_on = temp, ti_on;

		t0 = ktime_get();
		r = eink_generate(e, tabs, n, area);
		gen_us = ktime_us_delta(ktime_get(), t0);
		if (r) {
			snprintf(why, sizeof(why), "generation failed");
			goto aborted;
		}
		if (READ_ONCE(e->hash)) {
			fnv = EINK_FNV_INIT;
			for (int f = 0; f < n; f++)
				fnv = eink_fnv64_add(fnv, e->frames[f], EINK_FRAME_SIZE);
		}

		window = min_t(u32, (u32)n * FRAME_US / 1000 + WINDOW_MARGIN_MS, WINDOW_MAX_MS);
		r = eink_power_on(e, window, &temp_on);
		if (r) {
			snprintf(why, sizeof(why), "power on failed (%d, %d C)", r, temp_on);
			eink_power_off(e);
			goto aborted;
		}
		ti_on = wf == WF_INIT ? INIT_RANGE : eink_temp_range(&e->wf, temp_on);
		if (ti_on == ti || abs(temp_on - temp) <= TEMP_TOL)
			break;
		eink_power_off(e);
		retemp++;
		if (attempt) {
			snprintf(why, sizeof(why), "temperature range changed twice (%d C)", temp_on);
			r = -EAGAIN;
			goto aborted;
		}
		temp = temp_on;
		ti = ti_on;
		r = eink_wf_table(&e->wf, slot, ti, &tabs, &n);
		if (r || n < 1 || n > MAX_FRAMES) {
			snprintf(why, sizeof(why), "table slot %d range %d: %d frames (%d)", slot, ti, n, r);
			r = r ? r : -E2BIG;
			goto aborted;
		}
	}
	r = eink_stream(e, n, &copy_max);
	eink_power_off(e);				/* directly after the idle frame, or at once on abort */
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	pstat = b6_epd_status();
#endif
	if (r) {
		if (r == -ETIMEDOUT)
			snprintf(why, sizeof(why), "engine watchdog (no vblank for %d ms)", WDOG_MS);
		else
			snprintf(why, sizeof(why), "underrun");
		goto aborted;
	}
	mutex_lock(&e->img_lock);
	e->known = true;
	if (e->unk_valid && area.l <= e->unk.l && area.r >= e->unk.r && area.t <= e->unk.t && area.b >= e->unk.b)
		e->unk_valid = false;
	mutex_unlock(&e->img_lock);
	goto report;

refused:					/* img_lock held; nothing was driven, the area was not shown */
	if (e->known)
		mark_unknown(e, area);
	mutex_unlock(&e->img_lock);
	goto report;
aborted:					/* the panel state of the area is unknown */
	mutex_lock(&e->img_lock);
	mark_unknown(e, area);
	mutex_unlock(&e->img_lock);
report:
	spin_lock_irqsave(&e->irq_lock, flags);
	latched = e->latched;
	underruns = e->underruns;
	st = e->state;
	iv_min = e->iv_max ? e->iv_min : 0;
	iv_max = e->iv_max;
	e->state = S_IDLE;
	e->latched = 0;
	spin_unlock_irqrestore(&e->irq_lock, flags);

	mutex_lock(&e->rep_lock);
	scnprintf(e->report, sizeof(e->report),
		  "seq %u commits %u\nwaveform %s%s slot %d\narea %d %d %d %d\ntemp %d range %d retemp %d\n"
		  "frames %d fnv %016llx\ngen_us %lld copy_in_us %lld copy_us_max %lld\n"
		  "power window_ms %u ons %d offs %d status 0x%x\nlatched %d underruns %d state %s\n"
		  "interval_us %lld %lld\nreason %s\nstatus %s\n",
		  e->seq, commits, wf_names[wf].name, forced ? " (forced)" : "", slot,
		  area.l, area.t, area.r, area.b, temp, ti, retemp, n, fnv, gen_us, copy_in, copy_max,
		  window, e->power_ons, e->power_offs, pstat, latched, underruns, state_name[st],
		  iv_min, iv_max, why[0] ? why : "-", !r && latched == n + 1 ? "ok" : "fail");
	e->busy = false;
	mutex_unlock(&e->rep_lock);
	drm_info(e->drm, "b6eink: update %u: %s area %d,%d-%d,%d range %d, %d frames, %s%s%s\n", e->seq,
		 wf_names[wf].name, area.l, area.t, area.r, area.b, ti, n, !r ? "ok" : "fail",
		 why[0] ? ": " : "", why);
}

static int eink_worker(void *arg)
{
	struct mtk_eink *e = arg;

	while (!kthread_should_stop()) {
		wait_event_interruptible(e->work_wq, kthread_should_stop() ||
					 (READ_ONCE(e->pend) && READ_ONCE(e->enabled) && !READ_ONCE(e->stopping)));
		if (kthread_should_stop())
			break;
		mutex_lock(&e->run_lock);
		eink_update(e);
		mutex_unlock(&e->run_lock);
	}
	return 0;
}

/* ------------------------------------------------------------------ debugfs */

static ssize_t eink_last_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	ssize_t r;

	mutex_lock(&e->rep_lock);
	r = simple_read_from_buffer(ubuf, len, pos, e->report, strlen(e->report));
	mutex_unlock(&e->rep_lock);
	return r;
}

static ssize_t eink_state_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	char b[192];
	int n;

	mutex_lock(&e->rep_lock);
	n = scnprintf(b, sizeof(b), "seq %u busy %d pending %d known %d enabled %d hash %d faults %d power %s\n",
		      e->seq, e->busy, READ_ONCE(e->pend), READ_ONCE(e->known), READ_ONCE(e->enabled),
		      READ_ONCE(e->hash), IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS),
		      IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER) ? "on" : "stub");
	mutex_unlock(&e->rep_lock);
	return simple_read_from_buffer(ubuf, len, pos, b, n);
}

static ssize_t eink_hash_write(struct file *file, const char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	bool v;
	int r = kstrtobool_from_user(ubuf, len, &v);

	if (r)
		return r;
	WRITE_ONCE(e->hash, v);
	return len;
}

#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
static ssize_t eink_fault_write(struct file *file, const char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	unsigned long flags;
	ssize_t ret = len;
	char cmd[32];
	int v;

	if (len >= sizeof(cmd) || copy_from_user(cmd, ubuf, len))
		return -EINVAL;
	cmd[len] = 0;
	spin_lock_irqsave(&e->irq_lock, flags);
	if (sscanf(cmd, "skip_copy %d", &v) == 1 && v >= 0 && v < MAX_FRAMES)
		e->fault_skip = v + 1;
	else if (sscanf(cmd, "stall_ms %d", &v) == 1 && v > 0 && v <= 1000)
		e->fault_stall_ms = v;
	else if (!strncmp(cmd, "none", 4))
		e->fault_skip = e->fault_stall_ms = 0;
	else
		ret = -EINVAL;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return ret;
}

static const struct file_operations eink_fault_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = eink_fault_write,
};
#endif

static const struct file_operations eink_last_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = eink_last_read,
};

static const struct file_operations eink_state_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = eink_state_read,
};

static const struct file_operations eink_hash_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = eink_hash_write,
};

/* ------------------------------------------------------------------ init */

static void eink_free(struct mtk_eink *e)
{
	for (int i = 0; i < GEN_THREADS; i++)
		if (!IS_ERR_OR_NULL(e->gen[i]))
			kthread_stop(e->gen[i]);
	if (!IS_ERR_OR_NULL(e->worker))
		kthread_stop(e->worker);
	for (int i = 0; i <= RING; i++)
		if (e->buf[i])
			dma_free_wc(e->dma_dev, EINK_FRAME_SIZE, e->buf[i], e->dma[i]);
	for (int i = 0; i < MAX_FRAMES; i++)
		vfree(e->frames[i]);
	vfree(e->cur);
	vfree(e->last);
	vfree(e->idx);
	vfree(e->ctrl);
	kfree(e->row);
	release_firmware(e->fw);
	kfree(e);
}

int mtk_eink_init(struct drm_device *drm)
{
	struct drm_crtc *crtc = list_first_entry_or_null(&drm->mode_config.crtc_list, struct drm_crtc, head);
	struct mtk_eink *e;
	int r;

	if (!crtc || !mtk_crtc_is_eink(crtc) || !crtc->primary)
		return -ENODEV;
	e = kzalloc(sizeof(*e), GFP_KERNEL);
	if (!e)
		return -ENOMEM;
	e->drm = drm;
	e->crtc = crtc;
	e->plane = crtc->primary;
	e->dma_dev = mtk_crtc_dma_dev_get(crtc);
	e->hash = true;
	mutex_init(&e->img_lock);
	mutex_init(&e->run_lock);
	mutex_init(&e->rep_lock);
	spin_lock_init(&e->irq_lock);
	init_waitqueue_head(&e->wq);
	init_waitqueue_head(&e->work_wq);
	init_waitqueue_head(&e->gen_wq);
	init_completion(&e->gen_done);
	e->shown = -1;
	strscpy(e->report, "no update\n", sizeof(e->report));

	r = b6_eink_panel_hw_mode(&e->hw);
	if (r)
		goto fail;
	r = request_firmware(&e->fw, EINK_FW_NAME, drm->dev);
	if (r)
		goto fail;
	r = eink_wf_parse(&e->wf, e->fw->data, e->fw->size);
	if (!r)
		r = eink_wf_check(&e->wf);	/* every drive value 0..2 */
	if (r) {
		r = -EINVAL;
		goto fail;
	}

	r = -ENOMEM;
	e->ctrl = vmalloc(EINK_FW * EINK_FH);
	e->cur = vmalloc(PIXELS);
	e->last = vmalloc(PIXELS);
	e->idx = vzalloc(PIXELS * sizeof(*e->idx));
	e->row = kmalloc(SW * 4, GFP_KERNEL);
	if (!e->ctrl || !e->cur || !e->last || !e->idx || !e->row)
		goto fail;
	eink_template(&eink_b6_timing, e->ctrl);
	memset(e->cur, 0xff, PIXELS);
	memset(e->last, 0xf0, PIXELS);
	for (int i = 0; i <= RING; i++) {
		e->buf[i] = dma_alloc_wc(e->dma_dev, EINK_FRAME_SIZE, &e->dma[i], GFP_KERNEL);
		if (!e->buf[i])
			goto fail;
		if (upper_32_bits(e->dma[i] + EINK_FRAME_SIZE - 1)) {	/* RDMA takes a 32-bit address */
			r = -ERANGE;
			goto fail;
		}
	}
	memset(e->buf[RING], 0, EINK_FRAME_SIZE);	/* idle: no drive, no control lines (stock buffer 11) */
	wmb();

	mtk_eink_prop_waveform = drm_property_create_enum(drm, 0, "eink waveform", wf_names, ARRAY_SIZE(wf_names));
	mtk_eink_prop_full = drm_property_create_bool(drm, 0, "eink full refresh");
	if (!mtk_eink_prop_waveform || !mtk_eink_prop_full)
		goto fail;
	drm_object_attach_property(&e->plane->base, mtk_eink_prop_waveform, WF_AUTO);
	drm_object_attach_property(&e->plane->base, mtk_eink_prop_full, 0);
	drm_plane_enable_fb_damage_clips(e->plane);

	for (int i = 0; i < GEN_THREADS; i++) {
		e->gen[i] = kthread_run(eink_gen_thread, e, "b6eink-gen%d", i);
		if (IS_ERR(e->gen[i])) {
			r = PTR_ERR(e->gen[i]);
			goto fail;
		}
	}
	e->worker = kthread_run(eink_worker, e, "b6eink");
	if (IS_ERR(e->worker)) {
		r = PTR_ERR(e->worker);
		goto fail;
	}
	sched_set_fifo(e->worker);
	r = mtk_crtc_eink_attach(crtc, &eink_ops, e);
	if (r)
		goto fail;

	e->dir = debugfs_create_dir("b6eink", NULL);
	debugfs_create_file("last", 0400, e->dir, e, &eink_last_fops);
	debugfs_create_file("state", 0400, e->dir, e, &eink_state_fops);
	debugfs_create_file("hash", 0200, e->dir, e, &eink_hash_fops);
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	debugfs_create_file("fault", 0200, e->dir, e, &eink_fault_fops);
#endif
	the_eink = e;
	drm_info(drm, "b6eink: e-ink engine on CRTC %d: panel %dx%d, hardware %dx%d, waveform v%d, %s\n",
		 drm_crtc_index(crtc), SW, SH, e->hw.hdisplay, e->hw.vdisplay, e->wf.version,
		 IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER) ? "panel power on" : "power stub (rails stay off)");
	return 0;
fail:
	eink_free(e);
	return r;
}

void mtk_eink_fini(struct drm_device *drm)
{
	struct mtk_eink *e = the_eink;

	if (!e || e->drm != drm)
		return;
	debugfs_remove_recursive(e->dir);
	the_eink = NULL;
	eink_free(e);
}
