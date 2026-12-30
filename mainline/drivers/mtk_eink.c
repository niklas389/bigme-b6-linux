// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bigme B6 e-ink engine (docs/eink-engine.md; safety review docs/m4-display-safety.md "E2 review and plan").
 *
 * CRTC 0 of mediatek-drm is the e-ink CRTC (patch 0015): user space sees the panel (1072 x 1448 portrait, mode
 * from panel-b6-eink) and a primary plane in R8 or XRGB8888 that is never scanned out. Each commit's damage
 * (FB_DAMAGE_CLIPS, else the whole plane) is copied into the engine's screen image (rotated to the driver layer,
 * 1448 x 1072); a worker thread turns pending damage into one update at a time:
 *   mode (plane property "eink waveform": auto, gc16, du, init, gl16, glr16, a2; "eink full refresh"), temperature
 *   range, per-pixel index / last (eink_core), all frames generated before power on (3 threads, fast path),
 *   power on (b6-epd-pmic, window = frames x 12.13 ms + 150 ms), frames streamed one per vblank through the
 *   CRTC's vblank IRQ (ring of 3 + the all-zero idle frame), idle frame latched, power off.
 * Rules (review E2): the first update after boot is INIT, full screen, range 13 (as LK); an aborted or refused
 * update marks its area unknown and the next update over it is GC16; no latch for 25 ms (engine watchdog) or a
 * frame not ready (underrun) aborts: idle frame, power off. The vblank IRQ is held on while the CRTC is enabled.
 * Disabling the CRTC waits for the running update (bounded by the watchdog) and powers off before the hardware
 * stops. Without CONFIG_B6_EPD_PMIC_POWER the power calls are a logging stub (rails stay off: test builds E2a).
 * Stock (Bigme) modes (plane property "eink stock", 0 = "eink waveform"; docs/eink-driver.md "Stock mode pipeline"):
 * mode | dither << 8 | auto clean << 16 | anti-flicker << 17, mode = Bigme 0xb0 GC16, 0xb1 HD, 0xb2 Default, 0xb3
 * Video, 0xb4 Comic, or a driver mode. eink_stock (mainline/eink/eink_stock.c) turns a request into a job of 1, 4
 * or 8 passes with the stock pre-processing (dither, regal) and per-pixel paths; every pass is one update here
 * (prepared while the one before streams, rails kept on). A newer request that stock would merge (same mode and
 * anti-flicker, area including the running job's) replaces the running job; any other waits for its last pass.
 * Bits 20-22 are not stock: 20 = GC16 flash first, then the mode; 21 = a GC16 keeps its own dither; 22 alone = the
 * commit shows nothing (STOCK_KEEP: the enabling commit of a client whose update follows with damage clips).
 * Scanout pause (docs/power-mainline.md, as stock): PAUSE_MS after the last update or commit, with no update running
 * or pending and the idle frame shown (rails off), the CRTC stops RDMA and DSI video mode; the next commit restarts
 * it, and the next power on waits for RESUME_VBL vblanks of the restarted scanout (rails only with running scanout).
 *
 * debugfs b6eink/: last (report of the last update), state, hash (0/1: FNV of every update's frames; off by
 * default: 10 ms per frame, 290 ms of every GC16, trace 2026-12-18; b6e2 switches it on), pause
 * ("depth N": scanout pause depth 1-3; "deep_rails 0/1": rails after a pause deeper than 1, locked by default),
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
#include <linux/bitmap.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/power_supply.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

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
#include "eink_stock.h"


#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS) && IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
#error "e-ink fault injection must never be in a build that can power the panel"
#endif

/*
 * Panel data is not part of the boot image (it must not be distributed): the waveform is the device's own
 * `waveform` partition, copied to /lib/firmware/b6/ on the root file system by b6-panel-data. So it is loaded
 * when user space first asks for the display (modeset or plane check), not when the driver binds.
 */
#define EINK_FW_NAME	"b6/waveform.bin"
#define EINK_PANEL	"ED060KC6C1"	/* the panel type of our timing, bridge table and power sequence */
#define EINK_FW_MAX	SZ_8M		/* size of the waveform partition */
/* Stock dither type 2's 512x512 threshold map (from the stock kernel Image, tools/b6_dither2.py; Bigme
 * data, never in git). Optional: without it the plane refuses dither 2. */
#define EINK_DITHER2_NAME "b6/dither2.bin"
#define SW		EINK_LH		/* screen (portrait) width = layer height */
#define SH		EINK_LW		/* screen height = layer width */
#define PIXELS		((size_t)EINK_LW * EINK_LH)
#define RING		3		/* scanout ring; buffer RING = the all-zero idle frame */
#define MAX_FRAMES	64
#define GEN_THREADS	3
#define BAND_THREADS	(EINK_BANDS - 1)	/* stock passes: the caller computes one band, these the others */
#define FRAME_US	12130
#define WDOG_MS		25		/* engine watchdog: no latch for two frame periods */
#define WINDOW_MARGIN_MS 150
#define WINDOW_MAX_MS	2000
#define INIT_RANGE	13		/* LK's INIT: "temp=48" on every boot */
#define TEMP_MIN	0
#define TEMP_MAX	50
#define TEMP_TOL	2		/* power-on reading may differ this much from the one the frames used */
#define CHAIN_MAX	32		/* E4: updates in a row with the rails kept on, then rails off (a Video job: 8 passes) */
#define CHAIN_WAIT_MS	12		/* E4: rails stay on (idle frame) at most ~1 frame for a next update */
#define PASS_WAIT_MS	25		/* the same for the next pass of a running stock job: at most ~2 frames */
#define PAUSE_MS	1000		/* scanout pause this long after the last update or commit (the owner 2026-12-10) */
#define RESUME_VBL	2		/* vblanks of a restarted scanout before the rails may go on */
#define RESUME_WAIT_MS	200
#define STOCK_FLASH	BIT_ULL(20)	/* "eink stock": GC16 flash of the area first, then the request itself */
#define STOCK_DITHER	BIT_ULL(21)	/* "eink stock": a GC16 takes the request's dither (stock: the last job's) */
/*
 * "eink stock" = STOCK_KEEP alone: this commit shows nothing. For the commit that enables the CRTC: a modeset
 * loses the damage clips (drm_atomic_helper_check_plane_damage), so its update is always the whole plane, and a
 * client that re-enables the output after a sleep could only send one full update there instead of its real
 * request (einkd: a plain GC16, the profile's mode and dither lost; the owner 2026-12-20). With the flag the panel
 * keeps its image (bistable, and the engine's images are those of the last update), the output goes on, and the
 * client's next commit is an ordinary update with clips. Honoured only while the whole panel content is known;
 * otherwise the commit is the whole-plane update on the waveform path that it would be without the flag.
 */
#define STOCK_KEEP	BIT_ULL(22)
/*
 * alone: the waveform path ("eink waveform" gc16 or du), and only the pixels whose source value differs from the image
 * before are driven, the others keep the grey the panel shows (their dither is not decided anew). For a small change
 * over a dithered picture: the clock on the sleep screen (2026-12-27), which the whole-layer HD path indexed and
 * dithered 1.5 million pixels for. gc16 = the waveform's local variant (nothing unchanged is driven).
 */
#define STOCK_CHANGED	BIT_ULL(23)
#define STOCK_MASK	(0x30fffULL | STOCK_FLASH | STOCK_DITHER | STOCK_KEEP | STOCK_CHANGED)	/* mode 0-7, dither 8-11, clean 16, af 17 */
#define STOCK_GC16	0x04ULL		/* the flash stage of a STOCK_FLASH request */
#define STOCK_DITHER_MAX 8
#define DRAIN_MAX	10
#define SMALL_PX_MAX	32		/* a follow-up pass that drives no more pixels is not streamed (eink_gen_job) */
#define RAILS_DOWN_MS	120		/* output chain stays on this long after the rails were switched off */
#define COPY_BAND	32		/* screen rows per pass of eink_copy */

enum { WF_AUTO, WF_GC16, WF_DU, WF_INIT, WF_GL16, WF_GLR16, WF_A2, WF_N };
static const struct drm_prop_enum_list wf_names[] = {
	{ WF_AUTO, "auto" }, { WF_GC16, "gc16" }, { WF_DU, "du" },
	{ WF_INIT, "init" }, { WF_GL16, "gl16" }, { WF_GLR16, "glr16" }, { WF_A2, "a2" },
};
static const int wf_slot[WF_N] = { -1, EINK_GC16, EINK_DU, EINK_INIT, EINK_GL16, EINK_GLR16, EINK_A2 };
static const int wf_rank[WF_N] = { 0, 5, 2, 6, 3, 4, 1 };	/* merging pending requests: the stronger wins */

/* stock request that flashes the whole area clean: INIT (0x01), GC16 (0x04, Bigme 0xb0), or any mode with
 * STOCK_FLASH (flash, then the mode) */
static bool stock_flash(u64 v)
{
	u32 m = v & 0xff;

	return v && (m == 0x01 || m == 0x04 || m == 0xb0 || (v & STOCK_FLASH));
}

/* what a pending request runs first */
static u64 stock_stage(u64 v)
{
	return v & STOCK_FLASH ? STOCK_GC16 : v;
}

enum { S_IDLE, S_ACTIVE, S_DONE, S_ABORT };

/* one update from taking the pending damage to its report (E4: two, the next one prepared while one streams) */
/*
 * Trace of the last updates (debugfs b6eink/trace, 2026-12-21): the "ok" of an update is the engine's view
 * (frames latched, rails good at the end). For the cases where the panel shows a drive that stopped part way
 * (docs/eink-engine.md "Update trace"), every streamed update leaves when it ran relative to the output's
 * enable, its latch times, the power off, and what each frame drove (sampled share of pixels driven to black
 * and to white), so a wrong frame set, a late start or an early off can be told apart afterwards.
 */
#define TRACE_N		512
#define TRACE_FRAMES	112
#define TRACE_STEP	7		/* every 7th pixel clock of a frame is sampled */
struct eink_trace {
	u32 seq, rails, pstat, stock, vbl_en, driven;
	struct eink_rect drv, area;
	u16 drv_idx;
	s64 t_us, en_us, first_us, last_us, done_us, off_us, iv_min, iv_max;
	int n, latched, chain, r;
	u16 black[TRACE_FRAMES], white[TRACE_FRAMES];	/* of 10000 sampled pixels */
};

struct eink_job {
	u32 seq, commits, window, pstat, rails;
	int set, wf, slot, ti, temp, n, retemp, chain;
	int temp_pmic, temp_bat;	/* the two sources of temp (eink_panel_temp); battery in 0.1 C */
	const u8 *tabs;
	const u16 *idx;			/* per-pixel index the frames are generated from */
	struct eink_rect area;
	bool forced, indexed;
	bool empty;			/* no frame drives any pixel: not streamed (eink_job_driven) */
	u32 driven;			/* pixels with a drive value in at least one frame */
	struct eink_rect drv;		/* their bounding box, and the index of the last one */
	u16 drv_idx;
	u32 stock;			/* "eink stock" request of a stock pass, 0 = waveform path */
	int built;			/* built table kind (eink_stock.h), -1 = file block `slot` */
	struct eink_stock_job sj;	/* stock pass: the job as it was after this pass */
	s64 gen_us, copy_in, copy_max, on_us, idx_us;
	u64 fnv;
	char why[64];
};
static const char *const state_name[] = { "idle", "active", "done", "abort" };

struct mtk_eink {
	struct drm_device *drm;
	struct drm_crtc *crtc;
	struct drm_plane *plane;
	struct device *dma_dev;
	struct dentry *dir;
	struct drm_display_mode hw;
	const struct firmware *fw;
	u8 *wfbuf;			/* the waveform file, EINK_FW_MAX */
	struct mutex fw_lock;
	bool fw_ok;			/* waveform parsed and checked: wf valid */
	struct eink_wf wf;
	u8 *dmap;			/* dither type 2 map, NULL if not installed */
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
	u8 *row;			/* COPY_BAND screen rows read from the frame buffer */
	s64 copy_us_max;
	u64 pend_stock;			/* "eink stock" of the newest pending commit */
	bool pend_changed;		/* STOCK_CHANGED: the pending update's target is tgt, not cur */
	u8 *tgt;

	/* stock pipeline, img_lock: state, the running job (passes left: sj_active), built tables (built_lock) */
	struct eink_stock stock;
	void *stock_mem;
	struct eink_stock_job sj;
	bool sj_active;
	u32 sj_req;
	struct mutex built_lock;
	u8 *built[EINK_B_N][32];
	int built_n[EINK_B_N][32];

	/* frames: generated before power on, each initialised from the template once; E4: two sets */
	u8 *frames[2][MAX_FRAMES];
	struct eink_rows frame_rows[2][MAX_FRAMES];	/* rows with drive bytes: only these are built and copied */
	struct eink_rows set_rows[2];			/* ... of the update a set holds */
	struct eink_rows buf_rows[RING];		/* ... of the frame a scanout buffer holds */
	bool buf_ok[RING];				/* it holds a frame (the control lines never change) */
	struct eink_job job[2];
	void *buf[RING + 1];
	dma_addr_t dma[RING + 1];

	/* generation threads */
	struct task_struct *gen[GEN_THREADS];
	wait_queue_head_t gen_wq;
	struct completion gen_done;
	const u8 *job_tabs;
	const u16 *job_idx;
	struct eink_rect job_area;
	int job_n, job_set;
	atomic_t job_next, job_left;
	unsigned int job_seq;

	/* band threads of a stock pass (eink_stock_pass_band, as stock's 5 worker threads + caller) */
	struct task_struct *band[BAND_THREADS];
	wait_queue_head_t band_wq;
	struct completion band_done;
	const struct eink_stock_job *band_job;
	int band_n;
	atomic_t band_next, band_left;
	unsigned int band_seq;

	/* worker */
	struct task_struct *worker;
	wait_queue_head_t work_wq;
	struct mutex run_lock;		/* held for one update (E4: one chain); disable() waits on it */
	bool enabled, stopping, vbl_ref;
	bool draining;			/* E4: CRTC disable waiting: no chaining */

	/* E4 preparation of the next update, prep_lock */
	struct task_struct *prep;
	spinlock_t prep_lock;
	wait_queue_head_t prep_wq, prep_done_wq;
	bool prep_open, prep_busy, prep_ready;
	int prep_set, prep_r;
	bool hw_ok;			/* the CRTC runs the 432 x 1089 hardware timing (H10), checked at enable */

	/* scanout pause; resume_check/resume_vbl under irq_lock */
	struct delayed_work pause_work;
	bool resume_check;
	u64 resume_vbl;
	int pauses, resumes, pause_fails;
	int pause_depth;		/* debugfs pause_depth: 1 (default) .. 3, mtk_dsi_ddp_pause */
	bool deep_paused, deep_rails;	/* a pause deeper than 1 locks the rails until debugfs deep_rails is 1 */

	/* shared with the vblank IRQ, irq_lock */
	spinlock_t irq_lock;
	int state, n, latched, underruns, shown;
	int filled[RING];
	u64 vblanks;
	ktime_t t_last, t_first, t_done;
	u64 vbl_enable;
	s64 iv_min, iv_max;
	wait_queue_head_t wq;
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	int fault_skip, fault_stall_ms;
	ktime_t stall_until;
#endif

	/* update trace: tr under rep_lock; the rest is the running update's (run_lock) */
	struct eink_trace *tr;
	u32 tr_w;
	ktime_t t_enable, t_stream, t_off, t_drain0, t_drain;
	bool tr_off;
	u16 tr_black[TRACE_FRAMES], tr_white[TRACE_FRAMES];

	/* reports, rep_lock */
	struct mutex rep_lock;
	char report[1024];
	u32 seq;
	int busy;			/* jobs taken and not reported yet */
	bool hash;
	unsigned int kept;		/* commits with STOCK_KEEP that showed nothing (state) */
	struct power_supply *bat;	/* "battery" (fuel gauge), looked up at the first use that finds it */
	int bat_temp;			/* its last temperature in 0.1 C, BAT_NONE = no usable reading */
	unsigned long bat_at;		/* jiffies of that reading */
	bool bat_read;
	int power_ons, power_offs;
};

static struct mtk_eink *the_eink;

/* ------------------------------------------------------------------ power (real or stub) */

/* *temp: the temperature read by the power on (stub: unchanged) */
/*
 * Temperature range of an update: always the range of the temperature read. (Up to #208 a debugfs test switch
 * "colder" could select the tables of a range 1 or 2 steps colder; removed 2026-12-21, how to bring it back:
 * docs/eink-engine.md "Test switch b6eink/colder".)
 */
static int eink_range(struct mtk_eink *e, int temp)
{
	return eink_temp_range(&e->wf, temp);
}

/*
 * Panel temperature as stock (eink_get_temperature_thread, docs/eink-driver.md): min(EPD PMIC NTC, battery NTC),
 * the battery alone when the PMIC reads 0. The battery value (power supply "battery", 0.1 C; whole degrees
 * truncated as stock: 26.7 -> 26) is read at most every BAT_TEMP_MS (stock reads both every 10 s; one AUXADC
 * conversion, not per update). It counts only inside TEMP_MIN..TEMP_MAX: a missing or broken battery NTC or gauge
 * must not select another range; then the PMIC alone, as before. The caller has checked pmic (0..50 C refusal).
 */
#define BAT_TEMP_MS	10000
#define BAT_NONE	INT_MIN
static int eink_bat_temp(struct mtk_eink *e)
{
	union power_supply_propval v;

	if (e->bat_read && time_before(jiffies, e->bat_at + msecs_to_jiffies(BAT_TEMP_MS)))
		return e->bat_temp;
	if (!e->bat)
		e->bat = power_supply_get_by_name("battery");
	e->bat_temp = BAT_NONE;
	if (e->bat && !power_supply_get_property(e->bat, POWER_SUPPLY_PROP_TEMP, &v) &&
	    v.intval >= TEMP_MIN * 10 && v.intval <= TEMP_MAX * 10)
		e->bat_temp = v.intval;
	e->bat_at = jiffies;
	e->bat_read = true;
	return e->bat_temp;
}

static int eink_panel_temp(struct mtk_eink *e, int pmic, int *bat_out)
{
	int bat = eink_bat_temp(e);

	if (bat_out)
		*bat_out = bat;
	if (bat == BAT_NONE)
		return pmic;
	return pmic == 0 ? bat / 10 : min(pmic, bat / 10);
}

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
	e->t_off = ktime_get();
	e->tr_off = true;
}

/* E4: rails stay on for a chained update; new window from now (b6-epd-pmic checks on, PG and its on-time cap) */
static int eink_power_extend(struct mtk_eink *e, u32 window_ms)
{
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	return b6_epd_power_extend(window_ms);
#else
	drm_dbg_driver(e->drm, "b6eink: extend (stub), window %u ms\n", window_ms);
	return 0;
#endif
}

static u32 eink_power_status(void)
{
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	return b6_epd_status();
#else
	return 0;
#endif
}

/* the rails at the end of the last drive (power off or extend): bit 0 fault, bits 8.. PG, 16.. INT1, 24.. INT2 */
static u32 eink_power_rails(void)
{
#if IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER)
	return b6_epd_rails();
#else
	return 0;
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
			e->t_done = now;
		} else if (k == e->n || e->filled[k % RING] == k) {
			b = k == e->n ? RING : k % RING;
			if (k > 0) {
				s64 iv = ktime_us_delta(now, e->t_last);

				e->iv_min = min(e->iv_min, iv);
				e->iv_max = max(e->iv_max, iv);
			}
			if (k == 0)
				e->t_first = now;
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

/* ------------------------------------------------------------------ scanout pause */

static u64 irq_vblanks(struct mtk_eink *e);

/* under the CRTC's scan lock: nothing to show and nothing coming (a commit takes the scan lock first) */
static bool eink_may_pause(void *ctx)
{
	struct mtk_eink *e = ctx;
	unsigned long flags;
	bool ok;

	if (mutex_is_locked(&e->run_lock))	/* an update (or the drain) runs */
		return false;
	mutex_lock(&e->img_lock);
	ok = e->enabled && !e->stopping && !e->pend && !e->sj_active;
	mutex_unlock(&e->img_lock);
	mutex_lock(&e->rep_lock);
	ok = ok && !e->busy;
	mutex_unlock(&e->rep_lock);
	spin_lock_irqsave(&e->irq_lock, flags);
	ok = ok && e->state == S_IDLE && e->shown == RING;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return ok;
}

/* under the scan lock: the scanout runs again; the next power on waits for its vblanks */
static void eink_resumed(void *ctx)
{
	struct mtk_eink *e = ctx;
	unsigned long flags;

	spin_lock_irqsave(&e->irq_lock, flags);
	e->resume_vbl = e->vblanks;
	e->resume_check = true;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	e->resumes++;
	mod_delayed_work(system_percpu_wq, &e->pause_work, msecs_to_jiffies(PAUSE_MS));
}

static void eink_pause_work(struct work_struct *w)
{
	struct mtk_eink *e = container_of(to_delayed_work(w), struct mtk_eink, pause_work);
	int depth = READ_ONCE(e->pause_depth);
	int r = mtk_crtc_eink_pause(e->crtc, depth);

	if (r == 0 && depth > 1)
		WRITE_ONCE(e->deep_paused, true);
	if (r == -EBUSY) {
		mod_delayed_work(system_percpu_wq, &e->pause_work, msecs_to_jiffies(PAUSE_MS));
	} else if (r == 0) {
		e->pauses++;
	} else if (r != 1 && r != -EINVAL) {
		e->pause_fails++;
		drm_warn(e->drm, "b6eink: scanout pause failed (%d), scanout keeps running\n", r);
	}
}

/* rails only with a running scanout: after a restart, RESUME_VBL vblanks first (bounded); idle frame shown */
static int eink_scan_ready(struct mtk_eink *e)
{
	unsigned long flags;
	bool check;
	u64 from;

	if (mtk_crtc_eink_paused(e->crtc))
		return -EIO;
	/* measurement builds: whether the ICN6211 follows a deeper DSI pause is unverified (no rails until allowed) */
	if (READ_ONCE(e->deep_paused) && !READ_ONCE(e->deep_rails))
		return -EPERM;
	spin_lock_irqsave(&e->irq_lock, flags);
	check = e->resume_check;
	from = e->resume_vbl;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	if (!check)
		return 0;
	if (!wait_event_timeout(e->wq, irq_vblanks(e) >= from + RESUME_VBL, msecs_to_jiffies(RESUME_WAIT_MS)))
		return -ETIMEDOUT;
	spin_lock_irqsave(&e->irq_lock, flags);
	e->resume_check = false;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	return 0;
}

/* ------------------------------------------------------------------ KMS callbacks */

/* The type 2 map is a permutation: each value 0..255 exactly 1024 times (checked, else not used).
 * Loaded straight into our buffer (request_firmware_into_buf: no firmware cache entry). A cached name is loaded
 * again by the PM core at every suspend: while the file was only in the initramfs that gave "(NULL device *):
 * Direct firmware load for b6/dither2.bin failed" in each sleep (2026-12-13 … 12-18). */
static void eink_dither2_load(struct mtk_eink *e)
{
	const struct firmware *fw;
	u32 *cnt;
	u8 *map;
	bool ok = false;

	map = vmalloc(EINK_DITHER2_MAP);
	if (!map)
		return;
	if (request_firmware_into_buf(&fw, EINK_DITHER2_NAME, e->drm->dev, map, EINK_DITHER2_MAP)) {
		drm_info(e->drm, "eink: no %s, dither type 2 off\n", EINK_DITHER2_NAME);
		vfree(map);
		return;
	}
	cnt = kcalloc(256, sizeof(*cnt), GFP_KERNEL);
	if (cnt && fw->size == EINK_DITHER2_MAP) {
		for (size_t i = 0; i < EINK_DITHER2_MAP; i++)
			cnt[map[i]]++;
		ok = true;
		for (int v = 0; v < 256; v++)
			ok &= cnt[v] == EINK_DITHER2_MAP / 256;
	}
	kfree(cnt);
	if (ok) {
		e->dmap = map;
		e->stock.dmap = e->dmap;
	} else {
		drm_warn(e->drm, "eink: %s rejected (size %zu), dither type 2 off\n", EINK_DITHER2_NAME, fw->size);
		vfree(map);
	}
	release_firmware(fw);
}

/*
 * Waveform and dither map, once. Into our own buffer as the dither map: no firmware cache entry (the PM core
 * loads cached names again at every suspend: 8 MiB from the eMMC). Without the file every modeset and every
 * commit with a framebuffer fails; nothing is driven.
 */
static int eink_fw_load(struct mtk_eink *e)
{
	int r = 0;

	if (READ_ONCE(e->fw_ok))
		return 0;
	mutex_lock(&e->fw_lock);
	if (e->fw_ok)
		goto out;
	r = b6_epd_ready();
	if (r) {
		drm_err_ratelimited(e->drm, "eink: this reader's VCOM is not confirmed (%d): no display\n", r);
		goto out;
	}
	if (!e->wfbuf)
		e->wfbuf = vmalloc(EINK_FW_MAX);
	if (!e->wfbuf) {
		r = -ENOMEM;
		goto out;
	}
	r = request_firmware_into_buf(&e->fw, EINK_FW_NAME, e->drm->dev, e->wfbuf, EINK_FW_MAX);
	if (r) {
		e->fw = NULL;
		drm_err_ratelimited(e->drm, "eink: no %s (%d): no display\n", EINK_FW_NAME, r);
		goto out;
	}
	r = eink_wf_parse(&e->wf, e->fw->data, e->fw->size);
	if (!r)
		r = eink_wf_check(&e->wf);	/* every drive value 0..2 */
	if (!r)
		r = eink_wf_panel(&e->wf, EINK_PANEL);	/* timing and power sequence are this panel's */
	if (r) {
		drm_err_ratelimited(e->drm, "eink: %s rejected (%d): no display\n", EINK_FW_NAME, r);
		release_firmware(e->fw);
		e->fw = NULL;
		memset(&e->wf, 0, sizeof(e->wf));
		r = -EINVAL;
		goto out;
	}
	eink_dither2_load(e);
	WRITE_ONCE(e->fw_ok, true);
	drm_info(e->drm, "b6eink: waveform v%d loaded\n", e->wf.version);
out:
	mutex_unlock(&e->fw_lock);
	return r;
}

static bool eink_mode_fixup(void *ctx, const struct drm_display_mode *mode, struct drm_display_mode *adj)
{
	struct mtk_eink *e = ctx;

	if (mode->hdisplay != SW || mode->vdisplay != SH)
		return false;
	if (eink_fw_load(e))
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
	if (eink_fw_load(ctx))
		return -ENOENT;
	if (s->crtc_x || s->crtc_y || s->crtc_w != SW || s->crtc_h != SH || s->src_x || s->src_y ||
	    s->src_w != SW << 16 || s->src_h != SH << 16)
		return -EINVAL;			/* one full-screen plane, no offsets, no scaling */
	obj = drm_fb_dma_get_gem_obj(s->fb, 0);
	if (!obj || !obj->vaddr)
		return -EINVAL;			/* the engine reads the buffer with the CPU */
	if (ms->eink_waveform >= WF_N)
		return -EINVAL;
	if ((ms->eink_stock & ~STOCK_MASK) || ((ms->eink_stock >> 8) & 0xf) > STOCK_DITHER_MAX)
		return -EINVAL;
	if (((ms->eink_stock >> 8) & 0xf) == 2 && !((struct mtk_eink *)ctx)->dmap)
		return -EINVAL;			/* type 2 needs its map */
	if ((ms->eink_stock & STOCK_FLASH) && (!(ms->eink_stock & 0xff) || stock_flash(ms->eink_stock & ~STOCK_FLASH)))
		return -EINVAL;			/* flash-then-mode needs a mode that is not a flash itself */
	if ((ms->eink_stock & STOCK_KEEP) && ms->eink_stock != STOCK_KEEP)
		return -EINVAL;			/* "show nothing" carries no request */
	if ((ms->eink_stock & STOCK_CHANGED) && (ms->eink_stock != STOCK_CHANGED ||
						 (ms->eink_waveform != WF_GC16 && ms->eink_waveform != WF_DU)))
		return -EINVAL;
	return 0;
}

static void eink_enable(void *ctx)
{
	struct mtk_eink *e = ctx;
	const struct drm_display_mode *adj = &e->crtc->state->adjusted_mode;
	unsigned long flags;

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
	WRITE_ONCE(e->draining, false);
	mutex_unlock(&e->img_lock);
	e->t_enable = ktime_get();
	spin_lock_irqsave(&e->irq_lock, flags);
	e->vbl_enable = e->vblanks;
	e->resume_check = false;		/* fresh scanout: the first update waits as before (watchdog) */
	spin_unlock_irqrestore(&e->irq_lock, flags);
	wake_up(&e->work_wq);
	mod_delayed_work(system_percpu_wq, &e->pause_work, msecs_to_jiffies(PAUSE_MS));
}

static void eink_update(struct mtk_eink *e);
static void mark_unknown(struct mtk_eink *e, struct eink_rect a);

/*
 * Before the output goes down. A commit that disables the CRTC switches the panel, the ICN6211 and DSI off
 * first (bridge chain) and calls the CRTC's disable last; finishing the pending update there (as E3 did) drove
 * the rails with no data reaching the panel: the last image before a sleep stopped half way, "negative"
 * (stretched sleep screen 2026-12-13; avoided by einkd waiting 2 s). So mtk_drm's commit tail calls this first,
 * with the scanout running: the running update, the pending one and the passes of a stock job finish as in
 * normal operation (chained), at most DRAIN_MAX chains, each bounded by its PMIC window. No commit can arrive
 * meanwhile (DRM orders commits on this CRTC).
 */
static void eink_drain(void *ctx)
{
	struct mtk_eink *e = ctx;
	ktime_t t0 = ktime_get();
	int n = 0;

	e->t_drain0 = e->t_drain = t0;
	if (!READ_ONCE(e->enabled))
		return;
	for (; n < DRAIN_MAX; n++) {
		mutex_lock(&e->run_lock);
		if (!READ_ONCE(e->pend) && !READ_ONCE(e->sj_active)) {
			mutex_unlock(&e->run_lock);
			break;
		}
		eink_update(e);
		mutex_unlock(&e->run_lock);
	}
	if (n)
		drm_info(e->drm, "b6eink: %d update chain(s) finished in %lld ms before the output goes off\n", n,
			 ktime_ms_delta(ktime_get(), t0));
	/*
	 * The output chain (panel, ICN6211, DSI) goes off right after this. Stock keeps the bridge powered while
	 * the TPS65185 powers down (docs/eink-driver.md "Power off"); here a sleep screen's rails were switched
	 * off 0.5 ms before the chain (trace 2026-12-21). Now the scanout (idle frame) runs on until the rails
	 * have been off for RAILS_DOWN_MS: the power-down strobes and most of the discharge.
	 */
	if (e->t_off) {
		s64 d = ktime_ms_delta(ktime_get(), e->t_off);

		if (d >= 0 && d < RAILS_DOWN_MS)
			msleep(RAILS_DOWN_MS - d);
	}
	e->t_drain = ktime_get();
}

static void eink_disable(void *ctx)
{
	struct mtk_eink *e = ctx;
	ktime_t t0 = ktime_get(), off0 = e->t_off;	/* the last drive's power off (the one below drives nothing) */
	bool left;

	/*
	 * The output is off already (see eink_drain): nothing is driven from here on. Wait for a running update
	 * (only without the drain; its waits are bounded by the engine watchdog), rails off for sure. What is
	 * still pending stays pending and is shown after the next enable; an unfinished stock job is given up, its
	 * area is redrawn with GC16 then.
	 */
	cancel_delayed_work_sync(&e->pause_work);	/* the CRTC refuses pauses from now on (eink_stopping) */
	WRITE_ONCE(e->draining, true);		/* E4: a running chain ends after its current update */
	mutex_lock(&e->run_lock);
	mutex_lock(&e->img_lock);
	e->stopping = true;
	left = e->pend || e->sj_active;
	if (e->sj_active && e->known)
		mark_unknown(e, e->sj.frame);
	e->sj_active = false;
	mutex_unlock(&e->img_lock);
	eink_power_off(e);
	e->enabled = false;
	mutex_unlock(&e->run_lock);
	if (e->vbl_ref)
		drm_crtc_vblank_put(e->crtc);
	e->vbl_ref = false;
	/* trace: the drain's wait (for a running update too) and how long before this the last drive ended */
	drm_info(e->drm, "b6eink: CRTC disabled after %lld ms, power off%s; drain waited %lld ms, output chain off took %lld us, rails off %lld us before it\n",
		 ktime_ms_delta(ktime_get(), t0), left ? ", an update left for the next enable" : "",
		 ktime_ms_delta(e->t_drain, e->t_drain0), ktime_us_delta(t0, e->t_drain),
		 ktime_us_delta(e->t_drain, off0));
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
	size_t rb = (size_t)w * cpp;

	/*
	 * In bands of COPY_BAND rows: sequential reads of the (write-combined) buffer rows, then convert and
	 * rotate from cache. A band of screen rows becomes runs of COPY_BAND bytes in the rotated image (pixel
	 * by pixel every write went to another row of it). A full screen still takes 32-39 ms (was 45; trace
	 * 2026-12-18): the reads of the uncached buffer are the larger part.
	 */
	for (int by = c->y1; by < c->y2; by += COPY_BAND) {
		int bh = min(COPY_BAND, c->y2 - by);

		for (int k = 0; k < bh; k++)
			memcpy(e->row + k * rb, src + (size_t)(by + k) * fb->pitches[0] + (size_t)c->x1 * cpp, rb);
		for (int i = 0; i < w; i++) {
			u8 *d = e->cur + (size_t)(EINK_LH - 1 - (c->x1 + i)) * EINK_LW + by;
			const u8 *p = e->row + (size_t)i * cpp;

			if (cpp == 1) {
				for (int k = 0; k < bh; k++, p += rb)
					d[k] = *p;
			} else {	/* XRGB8888 little endian: B G R X; Y = (76 R + 150 G + 29 B) / 256 */
				for (int k = 0; k < bh; k++, p += rb)
					d[k] = (u8)((76 * p[2] + 150 * p[1] + 29 * p[0]) >> 8);
			}
		}
	}
}

/*
 * STOCK_CHANGED, img_lock held. The update's target tgt in the area (as eink_index reads it: aligned): _begin keeps the
 * source image before the copy there; _end compares: same source value = what the panel shows (last), else the new one.
 */
static void eink_changed_begin(struct mtk_eink *e, struct eink_rect a)
{
	a = eink_align(a);
	for (int y = a.t; y <= a.b; y++)
		memcpy(e->tgt + (size_t)y * EINK_LW + a.l, e->cur + (size_t)y * EINK_LW + a.l, a.r - a.l + 1);
}

static void eink_changed_end(struct mtk_eink *e, struct eink_rect a)
{
	a = eink_align(a);
	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			size_t i = (size_t)y * EINK_LW + x;

			e->tgt[i] = e->tgt[i] == e->cur[i] ? e->last[i] : e->cur[i];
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
	bool any = false, fullref, changed;
	ktime_t t0 = ktime_get();
	u64 stock;
	int wf;

	if (!ns || !os || !ns->fb || !ns->visible)
		return;
	fullref = to_mtk_plane_state(ns)->eink_full;
	wf = (int)to_mtk_plane_state(ns)->eink_waveform;
	stock = to_mtk_plane_state(ns)->eink_stock;

	mutex_lock(&e->img_lock);
	if (stock & STOCK_KEEP) {
		if (e->known && !e->unk_valid && !fullref) {
			e->kept++;		/* nothing copied: cur stays what the panel shows */
			mutex_unlock(&e->img_lock);
			return;
		}
		stock = 0;			/* content not known everywhere: the whole plane, as without the flag */
	}
	/* only over a finished, known image: joined with another request it is an ordinary update of its area */
	changed = (stock & STOCK_CHANGED) && e->known && !e->unk_valid && !e->pend && !e->sj_active && !fullref;
	stock &= ~STOCK_CHANGED;
	if (changed) {
		drm_atomic_helper_damage_iter_init(&iter, os, ns);
		drm_atomic_for_each_plane_damage(&iter, &clip)
			if (drm_rect_intersect(&clip, &full)) {
				struct eink_rect c = screen_to_layer(&clip);

				area = any ? rect_union(area, c) : c;
				any = true;
			}
		if (any)
			eink_changed_begin(e, area);
	}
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
		/* stock requests: the newest wins (its image covers the older), except over a pending flash (INIT,
		 * GC16, stock or waveform path): that one stays and shows the newest image in the joined area.
		 * Leaving a book (HD) for KOReader's home screen sent GC16 + 3 EXTREME within 0.4 s; the GC16 was
		 * replaced and the home screen drawn over the page without a flash (strong ghost, 2026-12-13). */
		bool flash_pending = e->pend && (stock_flash(e->pend_stock) ||
				(!e->pend_stock && (e->pend_wf == WF_GC16 || e->pend_wf == WF_INIT)));

		e->pend_area = e->pend ? rect_union(e->pend_area, area) : area;
		e->pend_wf = e->pend && wf_rank[e->pend_wf] > wf_rank[wf] ? e->pend_wf : wf;
		e->pend_full |= fullref;
		e->pend_changed = changed;
		if (changed)
			eink_changed_end(e, area);
		/* ... and a pending flash-then-mode request keeps its mode over a later plain flash (an overlay
		 * closing over a Magazine page): only a newer flash-then-mode request replaces it */
		if (!(flash_pending && (!stock_flash(stock) ||
					((e->pend_stock & STOCK_FLASH) && !(stock & STOCK_FLASH)))))
			e->pend_stock = stock;
		e->pend_commits++;
		e->pend = true;
		e->copy_us_max = max_t(s64, e->copy_us_max, ktime_us_delta(ktime_get(), t0));
	}
	mutex_unlock(&e->img_lock);
	if (any) {
		wake_up(&e->work_wq);
		wake_up(&e->prep_wq);		/* E4: prepared while the current update streams */
	}
}

static const struct mtk_crtc_eink_ops eink_ops = {
	.vblank = eink_vblank,
	.scanout = eink_scanout,
	.mode_fixup = eink_mode_fixup,
	.plane_check = eink_plane_check,
	.enable = eink_enable,
	.drain = eink_drain,
	.disable = eink_disable,
	.commit = eink_commit,
	.may_pause = eink_may_pause,
	.resumed = eink_resumed,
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
		while ((f = atomic_inc_return(&e->job_next) - 1) < e->job_n) {
			struct eink_rows *had = &e->frame_rows[e->job_set][f], now = eink_area_rows(&e->job_area);

			*had = eink_rows_union(*had, now);	/* the rows left over from the last update: cleared */
			eink_frame_rows(e->frames[e->job_set][f], e->job_tabs + (size_t)f * EINK_TAB, e->job_idx,
					&e->job_area, had->t, had->b + 1);
			*had = now;
		}
		if (atomic_dec_and_test(&e->job_left))
			complete(&e->gen_done);
	}
	return 0;
}

static u64 now_ms(void)
{
	return ktime_to_ms(ktime_get_boottime());
}

static void eink_bands_run(struct mtk_eink *e)
{
	int k;

	while ((k = atomic_inc_return(&e->band_next) - 1) < e->band_n)
		eink_stock_pass_band(&e->stock, e->band_job, k);
}

static int eink_band_thread(void *arg)
{
	struct mtk_eink *e = arg;
	unsigned int seen = 0;

	while (!kthread_should_stop()) {
		wait_event_interruptible(e->band_wq, kthread_should_stop() || READ_ONCE(e->band_seq) != seen);
		if (kthread_should_stop())
			break;
		seen = READ_ONCE(e->band_seq);
		smp_rmb();
		eink_bands_run(e);
		if (atomic_dec_and_test(&e->band_left))
			complete(&e->band_done);
	}
	return 0;
}

/* next pass of the running stock job (img_lock held): its bands in parallel, as the stock driver; the index */
static const u16 *eink_stock_pass_mt(struct mtk_eink *e, struct eink_stock_job *sj)
{
	int n = eink_stock_pass_begin(&e->stock, sj, now_ms());

	if (n > 1) {
		e->band_job = sj;
		e->band_n = n;
		atomic_set(&e->band_next, 0);
		atomic_set(&e->band_left, BAND_THREADS + 1);
		reinit_completion(&e->band_done);
		smp_wmb();
		WRITE_ONCE(e->band_seq, e->band_seq + 1);
		wake_up_all(&e->band_wq);
		eink_bands_run(e);
		if (!atomic_dec_and_test(&e->band_left))
			wait_for_completion(&e->band_done);
	} else {
		eink_stock_pass_band(&e->stock, sj, 0);
	}
	return eink_stock_pass_end(&e->stock, sj);
}

/* all n frames of table tabs for area into frame set `set`; 0, -ENOMEM or -ETIMEDOUT. One caller at a time:
 * the worker before streaming, or (E4) the prep thread while the worker streams. */
static int eink_generate(struct mtk_eink *e, int set, const u8 *tabs, const u16 *idx, int n, struct eink_rect area)
{
	for (int f = 0; f < n; f++) {
		if (e->frames[set][f])
			continue;
		e->frames[set][f] = vmalloc(EINK_FRAME_SIZE);
		if (!e->frames[set][f])
			return -ENOMEM;
		eink_frame_init(e->frames[set][f], e->ctrl);
		e->frame_rows[set][f] = EINK_ROWS_NONE;
	}
	e->job_set = set;
	e->job_tabs = tabs;
	e->job_idx = idx;
	e->job_n = n;
	e->job_area = area;
	e->set_rows[set] = eink_area_rows(&area);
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

static void eink_fill(struct mtk_eink *e, int set, int f, s64 *copy_max)
{
	ktime_t t0 = ktime_get();
	unsigned long flags;
	int b = f % RING;
	struct eink_rows rows = eink_rows_union(e->buf_rows[b], e->set_rows[set]);

#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	if (e->fault_skip == f + 1) {			/* injected: frame never copied -> underrun */
		e->fault_skip = 0;
		return;
	}
#endif
	/* write only, never read back; the rows of this frame and of the one the buffer held (a digit of the sleep
	 * screen's clock: a seventh of the 1.4 MB) */
	if (e->buf_ok[b])
		memcpy(e->buf[b] + eink_rows_off(rows), e->frames[set][f] + eink_rows_off(rows), eink_rows_len(rows));
	else
		memcpy(e->buf[b], e->frames[set][f], EINK_FRAME_SIZE);
	e->buf_rows[b] = e->set_rows[set];
	e->buf_ok[b] = true;
	wmb();
	*copy_max = max_t(s64, *copy_max, ktime_us_delta(ktime_get(), t0));
	if (f < TRACE_FRAMES) {				/* trace: what this frame drives (from the generated copy) */
		const u8 *d = e->frames[set][f];
		const u32 step = 3 * TRACE_STEP, tot = DIV_ROUND_UP(EINK_FRAME_SIZE - 1, step) * 4;
		size_t i = eink_rows_off(e->set_rows[set]), end = i + eink_rows_len(e->set_rows[set]);
		u32 nb = 0, nw = 0;

		for (i = 1 + (i ? DIV_ROUND_UP(i - 1, step) : 0) * step; i < end; i += step)
			for (u8 v = d[i]; v; v >>= 2) {
				nb += (v & 3) == 1;
				nw += (v & 3) == 2;
			}
		e->tr_black[f] = nb ? max(nb * 10000 / tot, 1u) : 0;	/* 1 = some, under 0.01 % */
		e->tr_white[f] = nw ? max(nw * 10000 / tot, 1u) : 0;
	}
	spin_lock_irqsave(&e->irq_lock, flags);
	e->filled[b] = f;
	spin_unlock_irqrestore(&e->irq_lock, flags);
}

/* stream n frames + idle; returns 0 (done), -ECANCELED (underrun abort), -ETIMEDOUT (watchdog) */
static int eink_stream(struct mtk_eink *e, int set, int n, s64 *copy_max)
{
	unsigned long flags;
	int f, r = 0;

	spin_lock_irqsave(&e->irq_lock, flags);
	for (f = 0; f < RING; f++)
		e->filled[f] = -1;
	e->n = n;
	e->latched = 0;
	e->underruns = 0;
	e->t_stream = ktime_get();
	e->t_first = e->t_done = 0;
	e->iv_min = S64_MAX;
	e->iv_max = 0;
	e->state = S_IDLE;
	spin_unlock_irqrestore(&e->irq_lock, flags);
	for (f = 0; f < min(n, RING); f++)
		eink_fill(e, set, f, copy_max);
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
			eink_fill(e, set, f, copy_max);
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

/* built table `kind` for range ti from file slot `slot` (cached; built_lock): frames to play in *n */
static int eink_built_table(struct mtk_eink *e, int kind, int slot, int ti, const u8 **tabs, int *n)
{
	const u8 *src;
	int sn, m, r = 0;

	if (kind < 0 || kind >= EINK_B_N || ti < 0 || ti >= 32)
		return -EINVAL;
	mutex_lock(&e->built_lock);
	if (!e->built[kind][ti]) {
		r = eink_wf_table(&e->wf, slot, ti, &src, &sn);
		if (r)
			goto out;
		m = eink_built_frames(kind, sn);
		if (m < 2 || m > MAX_FRAMES + 1) {
			r = -E2BIG;
			goto out;
		}
		e->built[kind][ti] = vmalloc((size_t)m * EINK_TAB);
		if (!e->built[kind][ti]) {
			r = -ENOMEM;
			goto out;
		}
		eink_build_table(kind, src, sn, e->built[kind][ti]);
		/* the clean tables are written with m frames and play m - 1 (stock header, fps 15, auto clean v4) */
		e->built_n[kind][ti] = kind == EINK_B_GLX16 ? m : m - 1;
	}
	*tabs = e->built[kind][ti];
	*n = e->built_n[kind][ti];
out:
	mutex_unlock(&e->built_lock);
	return r;
}

/* waveform frames of job j at its range j->ti: file block j->slot or built table j->built */
static int eink_job_table(struct mtk_eink *e, struct eink_job *j)
{
	int r = j->built >= 0 ? eink_built_table(e, j->built, j->slot, j->ti, &j->tabs, &j->n) :
				eink_wf_table(&e->wf, j->slot, j->ti, &j->tabs, &j->n);

	if (r || j->n < 1 || j->n > MAX_FRAMES) {
		snprintf(j->why, sizeof(j->why), "table slot %d/%d range %d: %d frames (%d)", j->slot, j->built, j->ti,
			 j->n, r);
		return r ? r : -E2BIG;
	}
	return 0;
}

static void stock_req(u64 v, struct eink_rect area, struct eink_stock_req *q)
{
	q->mode = v & 0xff;
	q->dither = (v >> 8) & 0xf;
	q->own_dither = !!(v & STOCK_DITHER);
	q->clean = (v >> 16) & 1;
	q->af = (v >> 17) & 1;
	q->area = area;
}

/* take the pending damage into j (img_lock held, something pending); clears pending */
static void take_pending(struct mtk_eink *e, struct eink_job *j, bool *full)
{
	j->area = e->pend_area;
	j->wf = e->pend_wf;
	j->stock = (u32)stock_stage(e->pend_stock);
	*full = e->pend_full;
	j->commits = e->pend_commits;
	j->copy_in = e->copy_us_max;
	e->pend_commits = 0;
	e->copy_us_max = 0;
	if (e->pend_stock & STOCK_FLASH) {
		/* flash-then-mode (einkd: full refresh in a grey content mode, sleep screen): the flash is this job,
		 * the mode stays pending for the same area and runs right behind it, chained. One request, so the
		 * mode pass cannot be lost behind a flash that is still waiting (it was, as two commits: a later
		 * non-flash request never replaces a pending flash, 2026-12-13). */
		e->pend_stock &= ~STOCK_FLASH;
		return;
	}
	e->pend = e->pend_full = false;
}

/*
 * Take the next update as job j into frame set `set`: the next pass of the running stock job, a newer stock request
 * that replaces it (stock merge rule), or the pending damage (waveform path or a new stock job); mode, temperature
 * range, table, per-pixel index (last = the update's target from here on). 0 taken; -ENODATA nothing to do; else
 * refused (nothing indexed; the area is marked unknown when the panel content was known; j->why set).
 */
static int eink_take(struct mtk_eink *e, struct eink_job *j, int set)
{
	bool full = false, stock_new = false, changed;
	int r;

	memset(j, 0, sizeof(*j));
	j->set = set;
	j->slot = -1;
	j->built = -1;
	j->idx = e->idx;
	mutex_lock(&e->img_lock);
	if ((!e->pend && !e->sj_active) || !e->enabled || e->stopping) {
		mutex_unlock(&e->img_lock);
		return -ENODATA;
	}
	if (e->sj_active) {
		/* try_to_merge_image: the newer request takes over when stock would merge it into the running job */
		if (e->pend && e->pend_stock && e->known && !e->unk_valid) {
			struct eink_rect a = e->pend_full ? (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 } :
							    e->pend_area;
			struct eink_stock_req q;
			struct eink_stock_job nj;
			u32 dc = e->stock.dc_cnt;

			stock_req(stock_stage(e->pend_stock), a, &q);
			eink_stock_plan(&e->stock, &q, e->seq + 1, now_ms(), &nj);
			e->stock.dc_cnt = dc;		/* a trial: the plan below counts */
			if (eink_stock_merge(&e->sj, &nj)) {
				take_pending(e, j, &full);
				stock_new = true;
			}
		}
		if (!stock_new) {
			j->stock = e->sj_req;
			j->area = e->sj.frame;
		}
	} else {
		take_pending(e, j, &full);
		stock_new = j->stock != 0;
	}
	changed = e->pend_changed && !j->stock;
	e->pend_changed = false;
	mutex_lock(&e->rep_lock);
	e->busy++;
	j->seq = ++e->seq;
	mutex_unlock(&e->rep_lock);

	if (stock_new && (!e->known || (e->unk_valid && rect_overlap(j->area, e->unk)))) {
		e->sj_active = false;		/* first INIT / unknown content: the waveform path below forces it */
		j->stock = 0;
		stock_new = false;
	}
	if (!j->stock) {
		if (!e->known) {			/* panel content unknown (LK logo): INIT, full */
			j->wf = WF_INIT;
			j->forced = true;
		}
		if (full || j->wf == WF_INIT)
			j->area = (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };
		if (e->unk_valid && rect_overlap(j->area, e->unk) && j->wf != WF_INIT) {
			j->area = rect_union(j->area, e->unk);
			j->wf = WF_GC16;
			j->forced = true;
		}
		if (j->wf == WF_AUTO)
			j->wf = area_bw(e, j->area) ? WF_DU : WF_GC16;
		changed &= !j->forced;
		/* the local GC16 drives nothing that stays */
		j->slot = changed && j->wf == WF_GC16 ? EINK_GC16_LOCAL : wf_slot[j->wf];
	} else if (stock_new) {
		struct eink_stock_req q;

		if (full)
			j->area = (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };
		stock_req(j->stock, j->area, &q);
		eink_stock_plan(&e->stock, &q, j->seq, now_ms(), &e->sj);
		eink_stock_prepare(&e->stock, &e->sj, e->cur);
		e->sj_req = j->stock;
		e->sj_active = true;
		j->area = e->sj.frame;
	}
	if (j->stock)
		eink_stock_table(&e->sj, &j->slot, &j->built);

	if (!e->hw_ok) {
		snprintf(j->why, sizeof(j->why), "CRTC not in the hardware timing");
		r = -EINVAL;
		goto refused;
	}
	r = b6_epd_temperature(&j->temp);
	if (r || j->temp < TEMP_MIN || j->temp > TEMP_MAX) {
		snprintf(j->why, sizeof(j->why), "temperature %d C (%d)", j->temp, r);
		r = r ? r : -ERANGE;
		goto refused;
	}
	j->temp_pmic = j->temp;
	j->temp = eink_panel_temp(e, j->temp_pmic, &j->temp_bat);
	j->ti = j->wf == WF_INIT && !j->stock ? INIT_RANGE : eink_range(e, j->temp);
	r = eink_job_table(e, j);
	if (r)
		goto refused;
	if (j->stock) {
		ktime_t t0 = ktime_get();

		if (e->sj.path == EINK_P_VIDEO || e->sj.path == EINK_P_DEFAULT) {
			r = eink_stock_q(&e->stock, &e->wf, j->ti);
			if (r) {
				snprintf(j->why, sizeof(j->why), "clean drive table range %d (%d)", j->ti, r);
				goto refused;
			}
		}
		j->idx = eink_stock_pass_mt(e, &e->sj);
		j->idx_us = ktime_us_delta(ktime_get(), t0);
		j->sj = e->sj;
		if (e->sj.pass >= e->sj.passes)
			e->sj_active = false;
	} else {
		const u8 *img = changed ? e->tgt : e->cur;

		eink_index(e->idx, e->last, img, &j->area);	/* last now = the update's target */
		eink_stock_external(&e->stock, img, &j->area);	/* ... and the stock engine's new image */
	}
	j->indexed = true;
	mutex_unlock(&e->img_lock);
	return 0;

refused:					/* nothing was driven, the area was not shown */
	if (j->stock)
		e->sj_active = false;
	if (e->known)
		mark_unknown(e, j->area);
	mutex_unlock(&e->img_lock);
	return r;
}

/* all frames of job j into its frame set (from e->idx: the index of the job taken last), hashed */
/*
 * A job whose frames drive no pixel (trace 2026-12-21: KOReader's pass after a full refresh, launcher redraws of
 * unchanged content; stock streams them all the same): every frame is tab[idx & 1023] & 3 per pixel
 * inside the aligned area (eink_frame_rows; plus the row below it, whose first pixels a full-width line's pad
 * clocks read), so it is empty when no index in there has a drive value in any of its tables.
 * Such a job is not streamed: no rails, no 0.1-0.4 s of waiting for the next update. Returns the number of
 * pixels that are driven in at least one frame (trace "px").
 */
static bool skip_empty = true;		/* N = stream empty updates too, as stock (comparisons) */
module_param(skip_empty, bool, 0644);

static u32 eink_job_driven(struct eink_job *j)
{
	struct eink_rect a = eink_align(j->area);
	DECLARE_BITMAP(nz, EINK_TAB);		/* indices with a drive value in any frame */
	u32 px = 0;

	bitmap_zero(nz, EINK_TAB);
	for (int f = 0; f < j->n; f++)
		for (int v = 0; v < EINK_TAB; v++)
			if (j->tabs[(size_t)f * EINK_TAB + v] & 3)
				__set_bit(v, nz);
	j->drv = (struct eink_rect){ EINK_LW, EINK_LH, -1, -1 };
	j->drv_idx = 0;
	for (int y = a.t; y <= min(a.b + 1, EINK_LH - 1); y++)
		for (int x = a.l; x <= a.r; x++) {
			u16 v = j->idx[(size_t)y * EINK_LW + x] & (EINK_TAB - 1);

			if (!test_bit(v, nz))
				continue;
			px++;
			j->drv_idx = v;			/* trace: where, and one of the transitions */
			j->drv.l = min(j->drv.l, x);
			j->drv.r = max(j->drv.r, x);
			j->drv.t = min(j->drv.t, y);
			j->drv.b = max(j->drv.b, y);
		}
	return px;
}

static int eink_gen_job(struct mtk_eink *e, struct eink_job *j)
{
	struct eink_rect ga = j->area;
	ktime_t t0;
	int r;

	/*
	 * Only the box of the driven pixels is generated: a stock job's area is the whole layer, also when only a
	 * clock or a cursor changes (2026-12-22: the sleep screen's minute update generated 34 full frames for
	 * 11398 pixels). The frames are the same byte for byte: eink_frame_rows zeroes everything outside the
	 * area, and an undriven pixel is 0 in every frame. The columns are cut only when no pad clock can carry a
	 * drive value: a full-width area puts the next row's first EINK_READ_W - EINK_LW pixels there, so a box
	 * that reaches into them keeps the area's columns (tools/tests/test_mtk_eink.py).
	 */
	j->driven = eink_job_driven(j);
	if (j->driven) {
		struct eink_rect a = eink_align(j->area);

		ga.t = max(ga.t, j->drv.t);
		ga.b = min(ga.b, j->drv.b);
		if (!(a.l == 0 && a.r == EINK_LW - 1) || j->drv.l >= EINK_READ_W - EINK_LW) {
			ga.l = max(ga.l, j->drv.l);
			ga.r = min(ga.r, j->drv.r);
		}
	}
	t0 = ktime_get();
	r = eink_generate(e, j->set, j->tabs, j->idx, j->n, ga);
	j->gen_us = ktime_us_delta(ktime_get(), t0);
	j->fnv = 0;
	if (r) {
		snprintf(j->why, sizeof(j->why), "generation failed");
		return r;
	}
	if (READ_ONCE(e->hash)) {
		u64 fnv = EINK_FNV_INIT;

		for (int f = 0; f < j->n; f++)
			fnv = eink_fnv64_add(fnv, e->frames[j->set][f], EINK_FRAME_SIZE);
		j->fnv = fnv;
	}
	/*
	 * Also not streamed: a follow-up pass of a stock job (pass 2..n) that drives at most SMALL_PX_MAX
	 * pixels. The stock dither decides the few grey pixels of a page of text and lines anew in every pass
	 * (trace 2026-12-21: 4-12 px on the status bar's line flipped white <-> black by each later pass; 26 of
	 * 67 updates, 2.9 of 10.2 s of rails, drove nothing else). A job's first pass is always streamed, so a
	 * small change of its own (a cursor) is drawn.
	 */
	j->empty = READ_ONCE(skip_empty) &&
		   (!j->driven || (j->driven <= SMALL_PX_MAX && j->stock && j->sj.pass > 1));
	return 0;
}

/*
 * Rails on for job j (frames generated). H5: the power on reads the temperature again. The reading jitters by
 * +-1 C (trial E2b: 27/28 C on a range boundary made every update fail), and stock uses a reading up to 10 s old;
 * so only a change of more than TEMP_TOL C counts: rails off (only the idle frame was on the scanout), regenerate
 * for the new range, once. On failure the rails are off.
 */
static int eink_job_power_on(struct mtk_eink *e, struct eink_job *j)
{
	int r = eink_scan_ready(e);

	if (r) {
		snprintf(j->why, sizeof(j->why), "scanout not running after pause (%d): rails stay off", r);
		return r;
	}

	for (int attempt = 0;; attempt++) {
		int temp_on = j->temp_pmic, ti_on, pmic_on;
		ktime_t t0 = ktime_get();
		u32 window = min_t(u32, (u32)j->n * FRAME_US / 1000 + WINDOW_MARGIN_MS, WINDOW_MAX_MS);

		j->window = window;
		r = eink_power_on(e, window, &temp_on);
		j->on_us = ktime_us_delta(ktime_get(), t0);
		if (r) {
			snprintf(j->why, sizeof(j->why), "power on failed (%d, %d C)", r, temp_on);
			eink_power_off(e);
			return r;
		}
		pmic_on = temp_on;		/* the power on's own NTC reading, checked 0..50 C there */
		temp_on = eink_panel_temp(e, pmic_on, &j->temp_bat);
		ti_on = j->wf == WF_INIT && !j->stock ? INIT_RANGE : eink_range(e, temp_on);
		if (ti_on == j->ti || abs(temp_on - j->temp) <= TEMP_TOL)
			return 0;
		eink_power_off(e);
		j->retemp++;
		if (attempt) {
			snprintf(j->why, sizeof(j->why), "temperature range changed twice (%d C)", temp_on);
			return -EAGAIN;
		}
		j->temp = temp_on;
		j->temp_pmic = pmic_on;
		j->ti = ti_on;
		r = eink_job_table(e, j);	/* a stock pass keeps its index (net drives of the old range) */
		if (r)
			return r;
		r = eink_gen_job(e, j);
		if (r)
			return r;
	}
}

/*
 * Report job j (r: its result; streamed: its frames went out, the irq fields describe it). An indexed job that was
 * not shown leaves its area unknown (next update over it is GC16); a shown one makes the panel content known.
 */
enum { REP_NOT, REP_STREAMED, REP_SKIPPED };

static void eink_report(struct mtk_eink *e, struct eink_job *j, int r, int streamed)
{
	int latched = 0, underruns = 0, st = S_IDLE;
	s64 iv_min = 0, iv_max = 0;
	unsigned long flags;
	bool ok, skipped = streamed == REP_SKIPPED;

	if (streamed == REP_STREAMED) {
		spin_lock_irqsave(&e->irq_lock, flags);
		latched = e->latched;
		underruns = e->underruns;
		st = e->state;
		iv_min = e->iv_max ? e->iv_min : 0;
		iv_max = e->iv_max;
		e->state = S_IDLE;
		e->latched = 0;
		spin_unlock_irqrestore(&e->irq_lock, flags);
	}
	ok = (streamed == REP_STREAMED && !r) || skipped;	/* skipped: nothing to drive, the panel shows it */
	if (j->indexed) {
		mutex_lock(&e->img_lock);
		if (j->stock && ok)
			eink_stock_done(&e->stock, &j->sj, now_ms());
		else if (j->stock)
			e->sj_active = false;		/* the job's later passes assumed this one shown */
		if (ok) {
			e->known = true;
			if (e->unk_valid && j->area.l <= e->unk.l && j->area.r >= e->unk.r && j->area.t <= e->unk.t &&
			    j->area.b >= e->unk.b)
				e->unk_valid = false;
		} else {
			mark_unknown(e, j->area);
		}
		mutex_unlock(&e->img_lock);
	}
	if (streamed == REP_STREAMED && r && !j->why[0]) {
		if (r == -ETIMEDOUT)
			snprintf(j->why, sizeof(j->why), "engine watchdog (no vblank for %d ms)", WDOG_MS);
		else
			snprintf(j->why, sizeof(j->why), "underrun");
	}

	mutex_lock(&e->rep_lock);
	if (streamed == REP_STREAMED && e->tr) {
		struct eink_trace *t = &e->tr[e->tr_w++ % TRACE_N];
		ktime_t s = e->t_stream;
		u64 vbl;

		spin_lock_irqsave(&e->irq_lock, flags);
		vbl = e->vblanks - e->vbl_enable;
		t->first_us = e->t_first ? ktime_us_delta(e->t_first, s) : -1;
		t->last_us = e->t_first ? ktime_us_delta(e->t_last, s) : -1;
		t->done_us = e->t_done ? ktime_us_delta(e->t_done, s) : -1;
		spin_unlock_irqrestore(&e->irq_lock, flags);
		t->seq = j->seq;
		t->rails = j->rails;
		t->pstat = j->pstat;
		t->stock = j->stock;
		t->driven = j->driven;
		t->drv = j->drv;
		t->drv_idx = j->drv_idx;
		t->area = j->area;
		t->vbl_en = (u32)vbl;
		t->t_us = ktime_to_us(s);
		t->en_us = ktime_us_delta(s, e->t_enable);
		t->off_us = e->tr_off ? ktime_us_delta(e->t_off, s) : -1;	/* -1: rails kept for a chained update */
		t->iv_min = iv_min;
		t->iv_max = iv_max;
		t->n = min(j->n, TRACE_FRAMES);
		t->latched = latched;
		t->chain = j->chain;
		t->r = r;
		memcpy(t->black, e->tr_black, sizeof(t->black));
		memcpy(t->white, e->tr_white, sizeof(t->white));
	}
	scnprintf(e->report, sizeof(e->report),
		  "seq %u commits %u\nwaveform %s%s slot %d built %d\nstock 0x%x mode 0x%x dither %d pass %d/%d path %d%s%s\n"
		  "area %d %d %d %d\ntemp %d range %d retemp %d pmic %d battery %d\n"
		  "frames %d fnv %016llx\nidx_us %lld gen_us %lld copy_in_us %lld copy_us_max %lld\n"
		  "power window_ms %u ons %d offs %d status 0x%x rails 0x%x chain %d on_us %lld\nlatched %d underruns %d state %s\n"
		  "interval_us %lld %lld\nreason %s\nstatus %s\n",
		  j->seq, j->commits, j->stock ? "stock" : wf_names[j->wf].name, j->forced ? " (forced)" : "", j->slot,
		  j->built, j->stock, j->sj.mode, j->sj.dither, j->sj.pass, j->sj.passes, j->sj.path,
		  j->sj.requeued ? " requeued" : "", j->sj.fast ? " fast" : "", j->area.l, j->area.t, j->area.r, j->area.b, j->temp, j->ti, j->retemp, j->temp_pmic,
		  j->temp_bat == BAT_NONE ? -1 : j->temp_bat, j->n, j->fnv, j->idx_us, j->gen_us,
		  j->copy_in, j->copy_max, j->window, e->power_ons, e->power_offs, j->pstat, j->rails, j->chain, j->on_us,
		  latched, underruns, state_name[st], iv_min, iv_max, j->why[0] ? j->why : "-",
		  skipped ? (j->driven ? "ok (a few pixels of a follow-up pass, not streamed)" : "ok (nothing to drive, not streamed)") : ok && latched == j->n + 1 ? "ok" : "fail");
	if (e->busy > 0)
		e->busy--;
	mutex_unlock(&e->rep_lock);
	drm_info(e->drm, "b6eink: update %u: %s 0x%x dither %d pass %d/%d area %d,%d-%d,%d range %d, %d frames%s, %s%s%s%s\n",
		 j->seq, j->stock ? "stock" : wf_names[j->wf].name, j->sj.mode, j->sj.dither, j->sj.pass, j->sj.passes,
		 j->area.l, j->area.t, j->area.r, j->area.b, j->ti, j->n,
		 j->chain ? " (chained)" : "", skipped ? (j->driven ? "a few pixels of a follow-up pass, skipped" : "nothing to drive, skipped") : ok ? "ok" : "fail",
		 j->why[0] ? ": " : "", j->why, streamed == REP_STREAMED && (j->rails & 1) ? ", rails fault" : "");
	/* the line above is information; the journal keeps only warnings and errors (patch 0035) */
	if (!skipped && !ok)
		drm_warn(e->drm, "b6eink: update %u failed: %s\n", j->seq, j->why[0] ? j->why : "no reason noted");
}

/* ------------------------------------------------------------------ E4: next update prepared while streaming */

/*
 * Prep thread: while the worker streams a job it opens preparation (prep_open); a commit arriving meanwhile is
 * taken and generated here into the other frame set (prep_busy, then prep_ready with prep_r). Only one job is
 * prepared; the worker closes preparation at the end of its stream and decides: chain (rails stay on), or rails
 * off first. The worker never releases run_lock while preparation is open or busy.
 */
static int eink_prep_thread(void *arg)
{
	struct mtk_eink *e = arg;

	while (!kthread_should_stop()) {
		struct eink_job *j;
		int r;

		wait_event_interruptible(e->prep_wq, kthread_should_stop() ||
					 (READ_ONCE(e->prep_open) && !READ_ONCE(e->prep_busy) &&
					  !READ_ONCE(e->prep_ready) && (READ_ONCE(e->pend) || READ_ONCE(e->sj_active))));
		if (kthread_should_stop())
			break;
		spin_lock_irq(&e->prep_lock);
		if (!e->prep_open || e->prep_busy || e->prep_ready) {
			spin_unlock_irq(&e->prep_lock);
			continue;
		}
		e->prep_busy = true;
		j = &e->job[e->prep_set];
		spin_unlock_irq(&e->prep_lock);

		r = eink_take(e, j, e->prep_set);
		if (!r)
			r = eink_gen_job(e, j);
		spin_lock_irq(&e->prep_lock);
		e->prep_busy = false;
		if (r != -ENODATA) {
			e->prep_ready = true;
			e->prep_r = r;
		}
		spin_unlock_irq(&e->prep_lock);
		wake_up(&e->prep_done_wq);
	}
	return 0;
}

static void prep_open(struct mtk_eink *e, int set)
{
	spin_lock_irq(&e->prep_lock);
	e->prep_set = set;
	e->prep_ready = false;
	e->prep_open = true;
	spin_unlock_irq(&e->prep_lock);
	wake_up(&e->prep_wq);
}

static bool prep_idle(struct mtk_eink *e)
{
	bool b;

	spin_lock_irq(&e->prep_lock);
	b = !e->prep_busy;
	spin_unlock_irq(&e->prep_lock);
	return b;
}

/*
 * Close preparation; wait at most wait_ms for a job being generated. 0: no next job; 1: next job ready (*r its
 * result); 2: next job still being generated (call prep_finish later).
 */
static int prep_close(struct mtk_eink *e, int wait_ms, int *r)
{
	int ret;

	spin_lock_irq(&e->prep_lock);
	e->prep_open = false;
	spin_unlock_irq(&e->prep_lock);
	if (wait_ms)
		wait_event_timeout(e->prep_done_wq, prep_idle(e), msecs_to_jiffies(wait_ms));
	spin_lock_irq(&e->prep_lock);
	ret = e->prep_busy ? 2 : e->prep_ready ? 1 : 0;
	*r = e->prep_r;
	spin_unlock_irq(&e->prep_lock);
	return ret;
}

/* wait until a job being generated is done (bounded: generation times out after 2 s); 0/1 as prep_close */
static int prep_finish(struct mtk_eink *e, int *r)
{
	wait_event(e->prep_done_wq, prep_idle(e));
	return prep_close(e, 0, r);
}

/* the prepared job could not run (the one before it failed): back to pending, its area unknown (report) */
static void prep_requeue(struct mtk_eink *e, struct eink_job *j)
{
	mutex_lock(&e->img_lock);
	if (j->stock) {				/* a stock pass: the job ends, its area is unknown (report) */
		e->sj_active = false;
		mutex_unlock(&e->img_lock);
		snprintf(j->why, sizeof(j->why), "previous pass failed: stock job ended");
		return;
	}
	e->pend_area = e->pend ? rect_union(e->pend_area, j->area) : j->area;
	e->pend_wf = e->pend && wf_rank[e->pend_wf] > wf_rank[j->wf] ? e->pend_wf : j->wf;
	e->pend_commits += j->commits;
	e->pend = true;
	mutex_unlock(&e->img_lock);
	snprintf(j->why, sizeof(j->why), "previous update failed: requeued");
}

/*
 * Run pending updates (worker or drain, run_lock held). One update: take, generate, rails on, stream, report.
 * E4: while it streams the next one is prepared; when it is ready at the end of the stream (within CHAIN_WAIT_MS)
 * and the stream succeeded, the rails stay on (window re-armed by b6-epd-pmic, which checks power good and its own
 * on-time limit) and the next stream follows one idle frame later; at most CHAIN_MAX in a row; never while
 * draining (CRTC disable) or while the panel content is not fully known. Otherwise rails off as before.
 */
static void eink_update(struct mtk_eink *e)
{
	int cur = 0, r, nr = 0, chain = 0, next;
	struct eink_job *j = &e->job[cur], *nx;
	bool ok, chained;

	r = eink_take(e, j, cur);
	if (r == -ENODATA)
		return;
	if (!r)
		r = eink_gen_job(e, j);
	if (!r && j->empty) {			/* the worker comes back for a stock job's next pass */
		eink_report(e, j, 0, REP_SKIPPED);
		return;
	}
	if (!r)
		r = eink_job_power_on(e, j);
	if (r) {
		eink_report(e, j, r, REP_NOT);
		return;
	}
	for (;;) {
		bool may_chain;

		mutex_lock(&e->img_lock);
		may_chain = e->known && !e->unk_valid && !READ_ONCE(e->draining);
		mutex_unlock(&e->img_lock);
		if (may_chain)
			prep_open(e, !cur);
		e->tr_off = false;
		r = eink_stream(e, j->set, j->n, &j->copy_max);
		ok = !r;
		next = may_chain ? prep_close(e, j->stock && j->sj.pass < j->sj.passes ? PASS_WAIT_MS : CHAIN_WAIT_MS,
					      &nr) : 0;
		nx = &e->job[!cur];
		chained = false;
		if (ok && next == 1 && !nr && !nx->empty && chain < CHAIN_MAX && !READ_ONCE(e->draining)) {
			nx->window = min_t(u32, (u32)nx->n * FRAME_US / 1000 + WINDOW_MARGIN_MS, WINDOW_MAX_MS);
			chained = !eink_power_extend(e, nx->window);
		}
		if (!chained)
			eink_power_off(e);		/* directly after the idle frame, or at once on abort */
		j->pstat = eink_power_status();
		j->rails = eink_power_rails();
		eink_report(e, j, r, REP_STREAMED);
		if (next == 2)
			next = prep_finish(e, &nr);
		if (!next)
			return;
		if (!ok) {				/* its index assumed the failed update's target */
			prep_requeue(e, nx);
			eink_report(e, nx, -ECANCELED, REP_NOT);
			return;
		}
		if (nr) {
			eink_report(e, nx, nr, REP_NOT);
			return;
		}
		cur = !cur;
		j = nx;
		if (chained) {
			j->chain = ++chain;
			continue;
		}
		chain = 0;
		if (j->empty) {				/* prepared meanwhile, nothing to drive: rails are off */
			eink_report(e, j, 0, REP_SKIPPED);
			return;
		}
		r = eink_job_power_on(e, j);
		if (r) {
			eink_report(e, j, r, REP_NOT);
			return;
		}
	}
}

static int eink_worker(void *arg)
{
	struct mtk_eink *e = arg;

	while (!kthread_should_stop()) {
		wait_event_interruptible(e->work_wq, kthread_should_stop() ||
					 ((READ_ONCE(e->pend) || READ_ONCE(e->sj_active)) && READ_ONCE(e->enabled) &&
					  !READ_ONCE(e->stopping)));
		if (kthread_should_stop())
			break;
		mutex_lock(&e->run_lock);
		eink_update(e);
		mutex_unlock(&e->run_lock);
		mod_delayed_work(system_percpu_wq, &e->pause_work, msecs_to_jiffies(PAUSE_MS));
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

/*
 * One line per streamed update, oldest first. Times in us from the stream's start unless named: at = start on
 * the kernel clock; en = start after the output's enable, vbl = vblanks since that enable at the report;
 * first/last = first and last drive frame latched; done = idle frame scanned; off = rails off (-1: kept for a
 * chained update). drive = per frame the sampled pixels driven to black / to white, of 10000.
 */
static ssize_t eink_trace_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	size_t sz = TRACE_N * (384 + 12 * TRACE_FRAMES), n = 0;
	char *b = kvmalloc(sz, GFP_KERNEL);
	ssize_t r;

	if (!b)
		return -ENOMEM;
	mutex_lock(&e->rep_lock);
	for (u32 k = e->tr_w > TRACE_N ? e->tr_w - TRACE_N : 0; e->tr && k < e->tr_w; k++) {
		const struct eink_trace *t = &e->tr[k % TRACE_N];

		n += scnprintf(b + n, sz - n,
			       "seq %u at %lld en %lld vbl %u stock 0x%x chain %d frames %d area %d,%d-%d,%d px %u box %d,%d-%d,%d idx 0x%x latched %d r %d first %lld last %lld done %lld off %lld interval %lld %lld rails 0x%x status 0x%x drive",
			       t->seq, t->t_us, t->en_us, t->vbl_en, t->stock, t->chain, t->n, t->area.l, t->area.t, t->area.r,
			       t->area.b, t->driven, t->drv.l, t->drv.t, t->drv.r, t->drv.b, t->drv_idx, t->latched, t->r,
			       t->first_us, t->last_us, t->done_us, t->off_us, t->iv_min, t->iv_max, t->rails,
			       t->pstat);
		for (int f = 0; f < t->n; f++)
			n += scnprintf(b + n, sz - n, " %d/%d", t->black[f], t->white[f]);
		n += scnprintf(b + n, sz - n, "\n");
	}
	mutex_unlock(&e->rep_lock);
	r = simple_read_from_buffer(ubuf, len, pos, b, n);
	kvfree(b);
	return r;
}

static const struct file_operations eink_trace_fops = {
	.owner = THIS_MODULE, .open = simple_open, .read = eink_trace_read, .llseek = default_llseek,
};

static ssize_t eink_state_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	char b[256];
	int n;

	mutex_lock(&e->rep_lock);
	n = scnprintf(b, sizeof(b), "seq %u busy %d pending %d known %d enabled %d hash %d faults %d power %s kept %u\n"
		      "scanout %s pauses %d resumes %d pause_fails %d\n",
		      e->seq, e->busy, READ_ONCE(e->pend), READ_ONCE(e->known), READ_ONCE(e->enabled),
		      READ_ONCE(e->hash), IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS),
		      IS_ENABLED(CONFIG_B6_EPD_PMIC_POWER) ? "on" : "stub", READ_ONCE(e->kept),
		      mtk_crtc_eink_paused(e->crtc) ? "paused" : "running", e->pauses, e->resumes, e->pause_fails);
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

/* pause_depth: "1".."3"; deep_rails: "0"/"1" (rails allowed after a pause deeper than 1) */
static ssize_t eink_pause_read(struct file *file, char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	char b[64];
	int n = scnprintf(b, sizeof(b), "depth %d deep_paused %d deep_rails %d\n", READ_ONCE(e->pause_depth),
			  READ_ONCE(e->deep_paused), READ_ONCE(e->deep_rails));

	return simple_read_from_buffer(ubuf, len, pos, b, n);
}

static ssize_t eink_pause_write(struct file *file, const char __user *ubuf, size_t len, loff_t *pos)
{
	struct mtk_eink *e = file->private_data;
	char b[24];
	int v;

	if (len >= sizeof(b) || copy_from_user(b, ubuf, len))
		return -EINVAL;
	b[len] = 0;
	if (sscanf(b, "depth %d", &v) == 1 && v >= 1 && v <= 3)
		WRITE_ONCE(e->pause_depth, v);
	else if (sscanf(b, "deep_rails %d", &v) == 1 && (v == 0 || v == 1))
		WRITE_ONCE(e->deep_rails, v);
	else
		return -EINVAL;
	drm_info(e->drm, "b6eink: scanout pause depth %d, deep_rails %d\n", e->pause_depth, e->deep_rails);
	return len;
}

static const struct file_operations eink_pause_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = eink_pause_read,
	.write = eink_pause_write,
	.llseek = default_llseek,
};

/* ------------------------------------------------------------------ init */

static void eink_free(struct mtk_eink *e)
{
	cancel_delayed_work_sync(&e->pause_work);
	if (!IS_ERR_OR_NULL(e->worker))
		kthread_stop(e->worker);
	if (!IS_ERR_OR_NULL(e->prep))
		kthread_stop(e->prep);
	for (int i = 0; i < GEN_THREADS; i++)
		if (!IS_ERR_OR_NULL(e->gen[i]))
			kthread_stop(e->gen[i]);
	for (int i = 0; i < BAND_THREADS; i++)
		if (!IS_ERR_OR_NULL(e->band[i]))
			kthread_stop(e->band[i]);
	for (int i = 0; i <= RING; i++)
		if (e->buf[i])
			dma_free_wc(e->dma_dev, EINK_FRAME_SIZE, e->buf[i], e->dma[i]);
	for (int s = 0; s < 2; s++)
		for (int i = 0; i < MAX_FRAMES; i++)
			vfree(e->frames[s][i]);
	vfree(e->cur);
	vfree(e->tgt);
	vfree(e->last);
	vfree(e->idx);
	vfree(e->stock_mem);
	for (int k = 0; k < EINK_B_N; k++)
		for (int t = 0; t < 32; t++)
			vfree(e->built[k][t]);
	vfree(e->ctrl);
	vfree(e->dmap);
	kvfree(e->row);
	kvfree(e->tr);
	release_firmware(e->fw);
	vfree(e->wfbuf);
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
	mutex_init(&e->img_lock);
	mutex_init(&e->fw_lock);
	mutex_init(&e->run_lock);
	mutex_init(&e->rep_lock);
	mutex_init(&e->built_lock);
	spin_lock_init(&e->irq_lock);
	spin_lock_init(&e->prep_lock);
	init_waitqueue_head(&e->prep_wq);
	init_waitqueue_head(&e->prep_done_wq);
	init_waitqueue_head(&e->wq);
	init_waitqueue_head(&e->work_wq);
	e->pause_depth = 1;
	INIT_DELAYED_WORK(&e->pause_work, eink_pause_work);
	init_waitqueue_head(&e->gen_wq);
	init_completion(&e->gen_done);
	init_waitqueue_head(&e->band_wq);
	init_completion(&e->band_done);
	e->shown = -1;
	strscpy(e->report, "no update\n", sizeof(e->report));

	r = b6_eink_panel_hw_mode(&e->hw);
	if (r)
		goto fail;
	r = -ENOMEM;
	e->ctrl = vmalloc(EINK_FW * EINK_FH);
	e->cur = vmalloc(PIXELS);
	e->last = vmalloc(PIXELS);
	e->tgt = vmalloc(PIXELS);
	e->idx = vzalloc(PIXELS * sizeof(*e->idx));
	e->row = kvmalloc(COPY_BAND * SW * 4, GFP_KERNEL);
	e->stock_mem = vmalloc(eink_stock_bytes());
	if (!e->ctrl || !e->cur || !e->last || !e->tgt || !e->idx || !e->row || !e->stock_mem)
		goto fail;
	eink_template(&eink_b6_timing, e->ctrl);
	memset(e->cur, 0xff, PIXELS);
	memset(e->last, 0xf0, PIXELS);
	eink_stock_init(&e->stock, e->stock_mem, e->last);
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
	mtk_eink_prop_stock = drm_property_create_range(drm, 0, "eink stock", 0, STOCK_MASK);
	if (!mtk_eink_prop_waveform || !mtk_eink_prop_full || !mtk_eink_prop_stock)
		goto fail;
	drm_object_attach_property(&e->plane->base, mtk_eink_prop_waveform, WF_AUTO);
	drm_object_attach_property(&e->plane->base, mtk_eink_prop_full, 0);
	drm_object_attach_property(&e->plane->base, mtk_eink_prop_stock, 0);
	drm_plane_enable_fb_damage_clips(e->plane);

	for (int i = 0; i < GEN_THREADS; i++) {
		e->gen[i] = kthread_run(eink_gen_thread, e, "b6eink-gen%d", i);
		if (IS_ERR(e->gen[i])) {
			r = PTR_ERR(e->gen[i]);
			goto fail;
		}
		sched_set_fifo_low(e->gen[i]);
	}
	for (int i = 0; i < BAND_THREADS; i++) {
		e->band[i] = kthread_run(eink_band_thread, e, "b6eink-band%d", i);
		if (IS_ERR(e->band[i])) {
			r = PTR_ERR(e->band[i]);
			goto fail;
		}
		sched_set_fifo_low(e->band[i]);	/* a pass must be ready when the one before it ends */
	}
	e->prep = kthread_run(eink_prep_thread, e, "b6eink-prep");
	if (IS_ERR(e->prep)) {
		r = PTR_ERR(e->prep);
		goto fail;
	}
	sched_set_fifo_low(e->prep);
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
	e->tr = kvcalloc(TRACE_N, sizeof(*e->tr), GFP_KERNEL);	/* no trace without it */
	debugfs_create_file("trace", 0400, e->dir, e, &eink_trace_fops);
	debugfs_create_file("hash", 0200, e->dir, e, &eink_hash_fops);
	debugfs_create_file("pause", 0600, e->dir, e, &eink_pause_fops);
#if IS_ENABLED(CONFIG_DRM_MEDIATEK_EINK_FAULTS)
	debugfs_create_file("fault", 0200, e->dir, e, &eink_fault_fops);
#endif
	the_eink = e;
	drm_info(drm, "b6eink: e-ink engine on CRTC %d: panel %dx%d, hardware %dx%d, %s\n",
		 drm_crtc_index(crtc), SW, SH, e->hw.hdisplay, e->hw.vdisplay,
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
	if (e->bat)
		power_supply_put(e->bat);
	the_eink = NULL;
	eink_free(e);
}
