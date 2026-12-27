/*
 * einkd: e-ink display server for the Bigme B6 on the stock kernel (docs/user-environment.md).
 *
 * Clients connect over a UNIX SOCK_SEQPACKET socket (einkd_proto.h), get a shared-memory surface
 * (Y8) and report damage with a refresh class. einkd composes the visible surfaces (status bar +
 * the focused app, or a full-screen app) into the screen, merges updates that arrive close together,
 * rotates the region into one of two ION buffers (landscape driver layer) and sends one update
 * ioctl to the stock driver. After a pause it sends a GC16 update over everything drawn in a fast
 * mode since the last clean (like Bigme's hwcomposer "delay clean").
 *
 * einkd owns the touch controller (EVIOCGRAB on fts_ts_b6): touches go to the surface under the
 * first finger (status bar or focused app) as a clean multi-touch protocol B stream in surface
 * coordinates; Home brings the launcher to the front, the other soft keys go to the focused app.
 *
 * Sleep: a control client sends CTL_SLEEP; einkd sends PREPARE_SLEEP to the focused app (if it
 * asked for it), waits for SLEEP_READY (<= 2 s), sends the last update, waits for the panel and
 * replies; from then on it sends nothing to the panel and drops all touch and key input until
 * CTL_RESUME (screen off on USB: no typing into the dark).
 *
 * The kernel does waveform, VCOM and panel power; einkd never touches the PMIC or panel timing.
 *
 * Usage: einkd [-p profile] [-b bar_height] [-o overlay_height] [-i input | -I] [-n] [-v] [-F]
 *   -p  default profile for apps without their own (default, magazine, comic, video); per-app
 *       presets and Custom values are stored in $EINKD_STATE (default /var/lib/einkd/policies;
 *       the older /var/lib/einkd/profiles is read once if it is missing)
 *   -b  status bar height in pixels (default 64)
 *   -o  overlay height in pixels (default 1100)
 *   -i  touch input device (default: the evdev device named fts_ts_b6); -I: no input
 *   -n  no full GC16 update at start
 *   -v  log every update to stderr
 *   -F  fake hardware: malloc buffers, print updates to stdout; with EINKD_DUMP=file the screen
 *       is written there after every update (host tests)
 * Environment: EINKD_SOCK (socket path), EINKD_SHM_DIR (default /dev/shm), EINKD_KEYS (soft key
 * actions, default /etc/b6-keys.conf), EINKD_SLEEP_CMD (default /usr/local/sbin/b6-power-key),
 * EINKD_LIGHT_CMD (default "/usr/local/bin/b6light toggle"), EINKD_POWER_CONF (AUTO_SLEEP=minutes,
 * default /etc/b6-power.conf; missing file: off, missing line: 10), EINKD_AUTOSLEEP_CMD (default
 * "/usr/local/sbin/b6-suspend auto"), EINKD_IDLE_UNIT_MS (length of a "minute", tests only).
 * Auto sleep: after AUTO_SLEEP minutes without touch or soft key (not while asleep) the command runs
 * once; it decides (USB to a computer: stay awake); the next try is a full period later. CTL_IDLE
 * sets the minutes at run time (Settings app).
 * Soft keys (left to right 1..5, default menu home back home overlay): "menu", "back", "next", "prev"
 * (KEY_PAGEDOWN/UP) and "ko:ACTION" (KEY_MACRO1 + N - 1; KOReader runs ACTION) go to the focused app;
 * "home", "overlay", "refresh", "sleep", "light", "app:NAME" (LAUNCH to the launcher), "none" are
 * done here. Back closes an open overlay first.
 * External keyboard: taken when it appears (EINKD_KBD: path pattern for tests), keys with their text to the app
 * in front (EINKD_KEY), layout CTL_KEYBOARD; Esc closes an open overlay, the Super key alone is Home.
 * Power menu fallback (docs/system-app.md Q4): "einkctl overlay power" (b6keys, power key held 1.5 s) sends PAGE
 * to the overlay client; if there is none, or it does not redraw within PW_WAIT_MS, einkd draws its own minimal
 * menu (Power off, Restart, Cancel; PSF font EINKD_FONT, default /usr/share/einkd/font.psf) and runs
 * EINKD_POWER_CMD (default /usr/local/sbin/b6-power) shutdown|reboot itself. Back, Cancel or a touch outside
 * close it. No dependency on Qt, D-Bus or the system app.
 * Build: einkd/build.sh. Self-test: tools/tests/test_einkd.py (logic part with -DEINKD_SELFTEST).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <math.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "eink_hw.h"
#include "einkd.h"
#include "keymap.h"
#include "einkd_client.h"
#ifndef EINKD_SELFTEST
#include "einkd_kms.h"
#include "psf.h"
#endif

_Static_assert(EINKD_W == PANEL_H && EINKD_H == PANEL_W, "screen is the rotated panel layer");

#define SCROLL_PX 30        /* scroll mode: finger moved this far from where it went down ... */
#define SCROLL_TAIL_MS 500  /* ... and its content stays in EXTREME this long after release */
#define COALESCE_MS 20      /* send once no request arrived for this long ... */
#define MAXLAT_MS   100     /* ... or the oldest pending request is this old */
#define SPLIT_PX 200000
#define AUTOCLEAN_MS 400    /* self clean after this long without an update (Bigme's hwc clean delay) */     /* DU/A2: a merged rect above this and twice the parts: sent as parts */
#define REGAL_KEY   "/vendor/system/eink_key"

/* ======================= panel: merge, modes, clean, double buffer ======================= */

struct rect { int x0, y0, x1, y1; };            /* inclusive; empty if x1 < x0 */
static const struct rect EMPTY = { 0, 0, -1, -1 };

static int rect_empty(struct rect r) { return r.x1 < r.x0 || r.y1 < r.y0; }

static struct rect rect_union(struct rect a, struct rect b)
{
	if (rect_empty(a)) return b;
	if (rect_empty(b)) return a;
	return (struct rect){ a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0,
			      a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
}

static struct rect rect_clip(struct rect r, struct rect to)
{
	if (r.x0 < to.x0) r.x0 = to.x0;
	if (r.y0 < to.y0) r.y0 = to.y0;
	if (r.x1 > to.x1) r.x1 = to.x1;
	if (r.y1 > to.y1) r.y1 = to.y1;
	return r;
}

static int rect_contains(struct rect outer, struct rect in)
{
	return rect_empty(in) || (in.x0 >= outer.x0 && in.y0 >= outer.y0 &&
				  in.x1 <= outer.x1 && in.y1 <= outer.y1);
}

static const struct rect SCREEN = { 0, 0, EINKD_W - 1, EINKD_H - 1 };

/* Screen (cx, cy) -> layer (px, py) = (cy, PANEL_H-1-cx); see docs/eink-driver.md (orientation). */
static struct rect to_panel(struct rect c)
{
	if (rect_empty(c)) return EMPTY;
	return (struct rect){ c.y0, PANEL_H - 1 - c.x1, c.y1, PANEL_H - 1 - c.x0 };
}

static void copy_rotated(uint8_t *dst, const uint8_t *screen, struct rect c)
{
	for (int cy = c.y0; cy <= c.y1; cy++) {
		const uint8_t *src = screen + (size_t)cy * EINKD_W;
		for (int cx = c.x0; cx <= c.x1; cx++)
			dst[(size_t)(PANEL_H - 1 - cx) * PANEL_W + cy] = src[cx];
	}
}

static void copy_panel(uint8_t *dst, const uint8_t *src, struct rect p)
{
	if (rect_empty(p)) return;
	for (int y = p.y0; y <= p.y1; y++)
		memcpy(dst + (size_t)y * PANEL_W + p.x0, src + (size_t)y * PANEL_W + p.x0,
		       (size_t)(p.x1 - p.x0 + 1));
}

/* ---- KMS backend helpers (mainline driver, einkd_kms.h); pure, so the self-test covers them ---- */

/* layer rect -> screen rect (inverse of to_panel) */
static struct rect to_screen(struct rect p)
{
	if (rect_empty(p)) return EMPTY;
	return (struct rect){ PANEL_H - 1 - p.y1, p.x0, PANEL_H - 1 - p.y0, p.x1 };
}

/* stock driver code -> mainline waveform (docs/eink-engine.md): A2 -> a2 (falls back to du on kernels without it,
 * einkd_kms.h), DU -> du, HD -> gc16 until the GLX16 builder is known, REGAL -> glr16 (no eink_key on mainline) */
enum { KWF_GC16, KWF_DU, KWF_GLR16, KWF_GL16, KWF_A2, KWF_N };
#define CODE_SELF_CLEAN 0x24u   /* einkd-internal: auto clean on the KMS backend (never sent to the stock driver) */
static int kms_wf(uint32_t code)
{
	switch (code) {
	case 0xb2: return KWF_DU;
	case 0xb3: return KWF_A2;
	case 0xb4: return KWF_GLR16;
	case CODE_SELF_CLEAN: return KWF_GL16;
	default: return KWF_GC16;
	}
}

/* "eink stock" value of an update (0 = waveform path): the code and dither as for the stock driver, its clean_a2
 * and anti_flicker switches. Fast (0xb2) and Extreme (0xb3) with auto clean become whole-layer updates, as Bigme's
 * hwcomposer commits them: the driver cleans only whole-layer jobs. *p: layer area, widened. */
static uint64_t kms_stock(int have, uint32_t code, uint32_t dither, int clean, int af, struct rect *p)
{
	if (!have || code == CODE_SELF_CLEAN || code > 0xff || dither > 8) return 0;
	if (clean && (code == 0xb2 || code == 0xb3)) *p = (struct rect){ 0, 0, PANEL_W - 1, PANEL_H - 1 };
	return code | (uint64_t)dither << 8 | (uint64_t)!!clean << 16 | (uint64_t)!!af << 17;
}

/* Screen rect into the KMS buffer, true greys. */
static void kms_fill(uint8_t *dst, size_t pitch, const uint8_t *screen, struct rect c)
{
	for (int y = c.y0; y <= c.y1; y++)
		memcpy(dst + (size_t)y * pitch + c.x0, screen + (size_t)y * EINKD_W + c.x0, (size_t)(c.x1 - c.x0 + 1));
}

/* The stock driver's dither type 3 (dithering_Y8_to_Y1 without anti_flicker; tools/eink_frames.py dither3,
 * byte-exact against stock A2 captures 2026-12-13), which it applies to DU/A2 updates with dither 3: Atkinson in
 * layer order, white (stored as 240) for v >= 150, e = (v - out) >> 3 to x+1, x+2 / x-1, x, x+1 / x. One flat
 * int16 error buffer of 3 * PANEL_W + 48, row r at (r % 3) * L, L = x1 - x0 + 17, pixel x at x + 1 (rows overlap for
 * x0 > 16, as in the driver). Every pass starts 3 rows early (error only). Full screen: four row bands, each with a
 * zeroed buffer; other areas: one pass. Reads the true greys from the screen, writes only the area of the KMS
 * buffer; layer (lx, ly) = screen (PANEL_H - 1 - ly, lx). */
static void dither3_pass(uint8_t *dst, size_t pitch, const uint8_t *screen, int x0, int x1, int start, int end)
{
	static int16_t buf[3 * PANEL_W + 48];
	const int L = x1 - x0 + 17;
	memset(buf, 0, sizeof buf);
	for (int r = start > 3 ? start - 3 : 0; r < end; r++) {
		int16_t *cur = buf + (r % 3) * L + 1, *nxt = buf + ((r + 1) % 3) * L + 1, *nn = buf + ((r + 2) % 3) * L + 1;
		const int sx = PANEL_H - 1 - r;   /* screen column of layer row r */
		for (int x = x0; x <= x1; x++) {
			int v = (int16_t)(cur[x] + screen[(size_t)x * EINKD_W + sx]);
			int q = v >= 150 ? 240 : 0;
			if (r >= start) dst[(size_t)x * pitch + sx] = (uint8_t)q;
			int e = (v - q) >> 3;
			cur[x + 1] = (int16_t)(cur[x + 1] + e);
			cur[x + 2] = (int16_t)(cur[x + 2] + e);
			nxt[x - 1] = (int16_t)(nxt[x - 1] + e);
			nxt[x] = (int16_t)(nxt[x] + e);
			nxt[x + 1] = (int16_t)(nxt[x + 1] + e);
			nn[x] = (int16_t)e;
		}
	}
}
static void kms_dither3(uint8_t *dst, size_t pitch, const uint8_t *screen, struct rect p)   /* p: layer area */
{
	if (p.x0 == 0 && p.y0 == 0 && p.x1 == PANEL_W - 1 && p.y1 == PANEL_H - 1) {
		const int h = p.y1 - p.y0 + 1, b[5] = { p.y0, p.y0 + h / 4, p.y0 + h / 2, p.y0 + h * 3 / 4, p.y1 + 1 };
		for (int k = 3; k >= 0; k--)   /* each band's warm-up rows read true greys: the screen is never written */
			dither3_pass(dst, pitch, screen, p.x0, p.x1, b[k], b[k + 1]);
	} else {
		dither3_pass(dst, pitch, screen, p.x0, p.x1, p.y0, p.y1 + 1);
	}
}

/* Mainline touch (edt-ft5x06): the five soft keys below the display arrive as touches at y >= EINKD_H;
 * x centres 160 / 352 / 562 / 739 / 970 (docs/mainline.md M3e) -> key 0..4 left to right */
#define KEYZONE_Y EINKD_H
static int keyzone_key(int x)
{
	static const int edge[] = { 256, 457, 650, 854 };
	int i = 0;
	while (i < 4 && x >= edge[i]) i++;
	return i;
}

/* Driver code + dither per mode, as Bigme's hwcomposer sends them (docs/eink-driver.md). */
static const struct { uint32_t code, dither; } MODES[EINKD_NMODES] = {
	[EINKD_FAST]    = { 0xb2, 3 },   /* kernel -> DU */
	[EINKD_EXTREME] = { 0xb3, 3 },   /* kernel -> A2 */
	[EINKD_HD]      = { 0xb1, 4 },   /* kernel -> 0x21 */
	[EINKD_REGAL]   = { 0xb4, 0 },   /* kernel -> GLR16, needs eink_key */
	[EINKD_GC16]    = { 0x04, 0 },
};
/* Display policy of an app (docs/eink-center.md). Step 1: mode and auto_clean take effect; the other
 * values are stored and validated, applied by later steps. Ranges of the image settings are ours
 * (Bigme's slider ranges are not known yet). */
struct policy {
	int mode;          /* content waveform: EINKD_FAST, EINKD_EXTREME, EINKD_HD, EINKD_REGAL */
	int auto_clean;    /* driver auto clean (clean_a2: cleans DU/A2 updates itself), as Bigme's auto clean */
	int clean_every;   /* GC16 after this many content updates, 0 = off (step 2) */
	int scroll;        /* extreme while a finger moves (step 2) */
	int contrast, brightness, dark, bleach, text_enhance;   /* image settings (steps 4, 5) */
	int color_enhance;                                      /* Bigme's colour enhance (g_c001 table) */
	int dither;        /* 0 = the mode's stock dither, 1..8 = this driver dither type for the content mode (own) */
	int anti_alias, anti_flicker;                           /* driver switches (step 5) */
};

static const struct { const char *key; size_t off; int min, max; } POLICY_KEYS[] = {
#define PK(k, lo, hi) { #k, offsetof(struct policy, k), lo, hi }
	PK(mode, EINKD_FAST, EINKD_REGAL), PK(auto_clean, 0, 1), PK(clean_every, 0, 1000), PK(scroll, 0, 1),
	PK(contrast, -100, 100), PK(brightness, -100, 100), PK(dark, 0, 100), PK(bleach, 0, 100),
	PK(text_enhance, 0, 100), PK(color_enhance, 0, 100), PK(dither, 0, 8), PK(anti_alias, 0, 1),
	PK(anti_flicker, 0, 1),
#undef PK
};
#define NPOLICY_KEYS (int)(sizeof POLICY_KEYS / sizeof POLICY_KEYS[0])

/* Bigme's presets (docs/eink-driver.md "Eink Center"; sys.*_contrast / *_color_enhance on the stock
 * device): Magazine colour enhance 80, Comic contrast 90 + colour enhance 90, anti-flicker for
 * Default/Video. Default's 70 is set but has no effect: Bigme zeroes colour enhance in the Default and
 * Video refresh modes (178/179 = einkd FAST/EXTREME, see policy_lut). Custom starts as Default.
 * Scroll mode on in all of them (the owner 2026-12-07: A2 while scrolling, then the chosen mode). */
static const struct policy PRESETS[EINKD_NPROFILES] = {
	[EINKD_PROF_DEFAULT]  = { .mode = EINKD_FAST, .auto_clean = 1, .scroll = 1, .anti_flicker = 1, .color_enhance = 70 },
	[EINKD_PROF_MAGAZINE] = { .mode = EINKD_HD, .scroll = 1, .color_enhance = 80 },
	[EINKD_PROF_COMIC]    = { .mode = EINKD_REGAL, .scroll = 1, .contrast = 90, .color_enhance = 90 },
	[EINKD_PROF_VIDEO]    = { .mode = EINKD_EXTREME, .auto_clean = 1, .scroll = 1, .anti_flicker = 1, .color_enhance = 80 },
	[EINKD_PROF_CUSTOM]   = { .mode = EINKD_FAST, .auto_clean = 1, .scroll = 1, .anti_flicker = 1, .color_enhance = 70 },
};

static int *policy_field(struct policy *p, int k) { return (int *)((char *)p + POLICY_KEYS[k].off); }

/* "mode=hd auto_clean=0 ..." (all keys). */
__attribute__((unused)) static void policy_format(const struct policy *p, char *out, size_t n)
{
	size_t o = 0;
	out[0] = 0;
	for (int k = 0; k < NPOLICY_KEYS && o < n; k++) {
		int v = *policy_field((struct policy *)p, k);
		int w = k == 0 ? snprintf(out + o, n - o, "mode=%s", einkd_mode_names[v])
			       : snprintf(out + o, n - o, " %s=%d", POLICY_KEYS[k].key, v);
		if (w < 0) break;
		o += (size_t)w;
	}
}

/* Apply "key=value ..." to *p. preset=NAME is returned in *preset (-1 if absent). Returns the number
 * of policy keys (other than preset), or -1 + err. */
__attribute__((unused)) static int policy_parse(struct policy *p, const char *text, int *preset, char *err, size_t errn)
{
	char buf[EINKD_CTL_TEXT_MAX];
	snprintf(buf, sizeof buf, "%s", text);
	*preset = -1;
	int nkeys = 0;
	for (char *save, *t = strtok_r(buf, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
		char *v = strchr(t, '=');
		if (!v || v == t || !v[1]) { snprintf(err, errn, "expected key=value: %.40s", t); return -1; }
		*v++ = 0;
		if (!strcmp(t, "preset")) {
			*preset = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, v);
			if (*preset < 0) { snprintf(err, errn, "unknown preset %.40s", v); return -1; }
			continue;
		}
		int k = 0;
		while (k < NPOLICY_KEYS && strcmp(POLICY_KEYS[k].key, t)) k++;
		if (k == NPOLICY_KEYS) { snprintf(err, errn, "unknown key %.40s", t); return -1; }
		long x;
		char *e;
		if (k == 0) {
			x = einkd_lookup(einkd_mode_names, EINKD_NMODES, v);
			if (x < EINKD_FAST || x > EINKD_REGAL) { snprintf(err, errn, "mode: fast, extreme, hd or regal"); return -1; }
		} else {
			x = strtol(v, &e, 10);
			if (!*e && k == 1 && x > 1) x = 1;   /* auto_clean was a delay in ms until 2026-12-07 */
			if (*e || x < POLICY_KEYS[k].min || x > POLICY_KEYS[k].max) {
				snprintf(err, errn, "%s: %d..%d", t, POLICY_KEYS[k].min, POLICY_KEYS[k].max);
				return -1;
			}
		}
		*policy_field(p, k) = (int)x;
		nkeys++;
	}
	return nkeys;
}

typedef int (*send_fn)(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect panel);

struct state {
	uint8_t *screen;           /* EINKD_W x EINKD_H, composed */
	uint8_t *buf[2];           /* PANEL_W x PANEL_H, both always hold what was sent last */
	int cur;                   /* buffer of the last update */
	struct rect last_sent;     /* layer rect of the last update */
	int pend_mode;
	struct rect pend;          /* screen rect waiting to be sent */
	long long pend_first, pend_last, last_flush;
	struct rect dirty;         /* screen rect drawn in non-GC16 modes since the last clean */
	int profile, regal_ok, verbose;
	int flash_ok, own_ok;           /* the kernel takes CODE_FLASH / CODE_OWN_DITHER */
	int sleeping, sleep_mode;       /* between "sleep" and "resume"; SLEEPMODE_* (EINKD_SLEEP_MODE) */
	struct rect sleep_rect;         /* what this sleep's screen covers so far (sleep_img) */
	struct policy pol;         /* policy of the focused app (profile = its preset, or custom) */
	int since_clean;           /* content updates since the last GC16 covering the dirty rect */
	int pend_follow;           /* pend is a redraw (scroll tail): not dirty, not counted */
	struct rect follow;        /* GC16 rects to redraw in the gray content mode once the GC16 is out */
	int clean_due;             /* pol.clean_every reached: GC16 of the dirty rect when idle */
	long long last_count;      /* last update counted for clean_every */
	int scrolling;             /* pol.scroll: a finger moves on the app (content in EXTREME) */
	long long scroll_end;      /* ... released at this time; EXTREME until SCROLL_TAIL_MS later */
	struct rect scrolled;      /* drawn in EXTREME because of scrolling: GC16 after the tail */
	int hold;                  /* asleep: queue, but send nothing */
	int self_clean;            /* backend without driver auto clean (KMS): einkd cleans fast-mode areas itself */
	struct rect fastdirty;     /* drawn in FAST/EXTREME since the last clean (self_clean) */
	int noclean;               /* no delayed clean (going to sleep) */
	send_fn send;
	void *ctx;
};

/* monotonic time in µs (verbose log) */
static long long mono_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

/* Request flags in the update code (mainline driver only, "eink stock" bits 20/21; st->flash_ok, st->own_ok):
 * CODE_FLASH = GC16 flash of the rect first, then the mode, as one request (two commits lost the mode pass
 * behind a flash that was still waiting, 2026-12-13); CODE_OWN_DITHER = a GC16 keeps the dither sent with it
 * (the stock rule gives it the last job's: 1 bit Atkinson after Fast updates). */
#define CODE_FLASH 0x100000u
#define CODE_OWN_DITHER 0x200000u
/* the clock on the sleep screen: only pixels whose value changed are driven, in this area only (kernels with
 * KMS_STOCK_CHANGED; else the mode's ordinary update) */
#define CODE_CHANGED 0x400000u
enum { SLEEPMODE_APP, SLEEPMODE_GC16, SLEEPMODE_HD, SLEEPMODE_REGAL };
/* EINKD_CTL_SLEEP_MODE arg (the self-test build has no server: unused there) */
__attribute__((unused)) static const char *const sleep_mode_names[4] = { "app", "gc16", "hd", "regal" };

static void flush_x(struct state *st, int mode, struct rect c, uint32_t code_override, uint32_t flags, int dither_ov)
{
	if (mode == EINKD_REGAL && !st->regal_ok)
		mode = EINKD_HD;                /* no key: the kernel would refuse REGAL */
	int t = st->cur ^ 1;
	copy_panel(st->buf[t], st->buf[st->cur], st->last_sent);   /* bring t up to date */
	copy_rotated(st->buf[t], st->screen, c);
	struct rect p = to_panel(c);
	long long t0 = st->verbose ? mono_us() : 0;
	uint32_t code = code_override ? code_override : MODES[mode].code;
	/* dither: the mode's (Bigme's hwcomposer values) unless the app policy picks a type for its content mode */
	uint32_t dither = code_override ? 0 : mode == st->pol.mode && st->pol.dither ? (uint32_t)st->pol.dither
										 : MODES[mode].dither;
	if (dither_ov >= 0) dither = (uint32_t)dither_ov;
	if (st->send(st->ctx, t, code | flags, dither, p) < 0)
		fprintf(stderr, "einkd: update failed: %s\n", strerror(errno));
	if (st->verbose) {
		long long t1 = mono_us();
		fprintf(stderr, "einkd: %lld.%03lld %s buf=%d screen=(%d,%d)-(%d,%d) ioctl=%lldms\n", t0 / 1000000,
			t0 / 1000 % 1000, code_override ? "clean" : einkd_mode_names[mode], t, c.x0, c.y0, c.x1, c.y1,
			(t1 - t0) / 1000);
	}
	st->cur = t;
	st->last_sent = p;
}

static void flush_code(struct state *st, int mode, struct rect c, uint32_t code_override)
{
	flush_x(st, mode, c, code_override, 0, -1);
}
static void flush(struct state *st, int mode, struct rect c) { flush_code(st, mode, c, 0); }

static int gray_content(const struct state *st);
static uint8_t sleep_img[EINKD_W * EINKD_H];   /* the screen as sent in sleep-screen quality, inside st->sleep_rect */

static void flush_pending(struct state *st, long long now)
{
	if (rect_empty(st->pend) || st->hold) return;
	int was_gc16 = st->pend_mode == EINKD_GC16;
	struct rect sent = st->pend;
	/* The sleep screen (st->sleeping, every request is a GC16 then) in 16 greys whatever the app's mode is:
	 * one GC16 with the Magazine dither (4), or a flash and an HD / REGAL pass. Else the follow-up pass of a
	 * grey content mode. fm = mode of the pass behind the GC16; with CODE_FLASH both are one request. */
	int sm = st->sleeping && was_gc16 ? st->sleep_mode : SLEEPMODE_APP;
	if (sm == SLEEPMODE_GC16 && !st->own_ok) sm = SLEEPMODE_HD;
	int fm = sm == SLEEPMODE_HD ? EINKD_HD : sm == SLEEPMODE_REGAL ? EINKD_REGAL :
		 sm == SLEEPMODE_APP && was_gc16 && !rect_empty(st->follow) && gray_content(st) ? st->pol.mode : -1;
	int compound = fm >= 0 && st->flash_ok && (sm != SLEEPMODE_APP || rect_contains(st->pend, st->follow));
	if (sm != SLEEPMODE_APP) {
		/* An app repeating its sleep screen (KOReader's extra redraws: four full GC16s, 1.5 s, 2026-12-18):
		 * what the panel already shows in this quality is not sent again. */
		int same = rect_contains(st->sleep_rect, st->pend);
		for (int y = st->pend.y0; same && y <= st->pend.y1; y++)
			same = !memcmp(st->screen + (size_t)y * EINKD_W + st->pend.x0,
				       sleep_img + (size_t)y * EINKD_W + st->pend.x0, (size_t)(st->pend.x1 - st->pend.x0 + 1));
		if (same) {
			if (st->verbose) fprintf(stderr, "einkd: sleep screen unchanged: not sent again\n");
			st->pend_follow = 0;
			st->pend = st->follow = EMPTY;
			return;
		}
		if (st->verbose && rect_contains(st->sleep_rect, st->pend)) {
			long nd = 0;
			for (int y = st->pend.y0; y <= st->pend.y1; y++)
				for (int x = st->pend.x0; x <= st->pend.x1; x++)
					nd += st->screen[(size_t)y * EINKD_W + x] != sleep_img[(size_t)y * EINKD_W + x];
			fprintf(stderr, "einkd: sleep screen changed in %ld pixels: sent again\n", nd);
		}
		for (int y = st->pend.y0; y <= st->pend.y1; y++)
			memcpy(sleep_img + (size_t)y * EINKD_W + st->pend.x0,
			       st->screen + (size_t)y * EINKD_W + st->pend.x0, (size_t)(st->pend.x1 - st->pend.x0 + 1));
		if (!rect_contains(st->sleep_rect, st->pend)) st->sleep_rect = st->pend;
	}
	if (sm == SLEEPMODE_GC16)
		flush_x(st, EINKD_GC16, st->pend, 0, CODE_OWN_DITHER, 4);
	else if (compound)
		flush_x(st, fm, st->pend, 0, CODE_FLASH, -1);
	else
		flush(st, st->pend_mode, st->pend);
	if (st->pend_mode == EINKD_GC16) {
		if (rect_contains(st->pend, st->dirty)) { st->dirty = EMPTY; st->since_clean = 0; st->clean_due = 0; }
		if (rect_contains(st->pend, st->fastdirty)) st->fastdirty = EMPTY;
	} else if (!st->pend_follow) {
		st->dirty = rect_union(st->dirty, st->pend);
		if (st->pend_mode == EINKD_FAST || st->pend_mode == EINKD_EXTREME)
			st->fastdirty = rect_union(st->fastdirty, st->pend);
		/* counted as Bigme does (CommitPolicy::countFlushLimit): >= 40 % of the screen, >= 800 ms apart;
		 * menus, the footer and fast series do not count */
		long long a = (long long)(st->pend.x1 - st->pend.x0 + 1) * (st->pend.y1 - st->pend.y0 + 1);
		if (st->pol.clean_every && a * 10 >= (long long)EINKD_W * EINKD_H * 4 && now - st->last_count >= 800) {
			st->last_count = now;
			if (++st->since_clean >= st->pol.clean_every) st->clean_due = 1;
		}
	}
	st->pend_follow = 0;
	st->pend = EMPTY;
	st->last_flush = now;
	/* the follow-up of all GC16 rects merged into this update, as one update (not dirty, not counted).
	 * It used to be queued right behind each GC16 request: the mode switch flushed every rect on its
	 * own, a list page in Settings became ~12 GC16 + 12 REGAL updates (panel log 2026-12-07). */
	if (was_gc16) {
		struct rect f = sm == SLEEPMODE_APP ? st->follow : sent;
		st->follow = EMPTY;
		if (fm >= 0 && !compound) flush(st, fm, f);
	}
}

static void panel_request_one(struct state *st, int mode, struct rect r, long long now);

/* Content mode with its own gray rendering (HD, REGAL): a GC16 there is followed by the same rect in
 * that mode (one update for all GC16 rects sent together, see flush_pending), so a full refresh clears ghosting and the result still looks like the chosen mode
 * (KOReader paints a book's first page and every 6th with "full"; verified on the panel 2026-12-07). */
/* Bigme's image processing (stock SurfaceFlinger, SkiaImageProcesser::createProcessShader; docs/eink-driver.md
 * "Image processing"): a shader over the composed frame with contrast, brightness (0..100 each) and colour
 * enhance ("saturation" 0..100: HSL step, a no-op on grey, then the 64x64x64 colour table g_c001 in 8x8
 * tiles of a 512x512 BMP, nearest samples, linear between two blue tiles). The result is rounded to 8 bit
 * per channel and the stock driver converts to grey with (306 R + 601 G + 117 B + 512) >> 10. The table
 * is Bigme's data: loaded at run time (EINKD_COLOR_TABLE, default below), never in git; without it colour
 * enhance does nothing. */
#define BIGME_TABLE "/usr/share/b6/g_c001"
static uint8_t *bigme_tab;   /* 512 x 512 x RGB, top row first (as stbi_load gives it) */

static int bigme_table_load(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	static uint8_t raw[54 + 512 * 512 * 4];
	size_t n = fread(raw, 1, sizeof raw, f);
	fclose(f);
#define LE32(o) ((uint32_t)raw[o] | (uint32_t)raw[(o) + 1] << 8 | (uint32_t)raw[(o) + 2] << 16 | (uint32_t)raw[(o) + 3] << 24)
	if (n < 54 || raw[0] != 'B' || raw[1] != 'M') return -1;
	uint32_t off = LE32(10), w = LE32(18), h = LE32(22), bpp = raw[28] | raw[29] << 8, comp = LE32(30);
#undef LE32
	if (w != 512 || h != 512 || (bpp != 32 && bpp != 24) || comp != 0 || off + 512 * 512 * (bpp / 8) > n) return -1;
	uint8_t *t = malloc(512 * 512 * 3);
	if (!t) return -1;
	for (int y = 0; y < 512; y++)
		for (int x = 0; x < 512; x++) {
			const uint8_t *q = raw + off + ((size_t)(511 - y) * 512 + x) * (bpp / 8);   /* BMP: bottom-up, BGR */
			uint8_t *d = t + ((size_t)y * 512 + x) * 3;
			d[0] = q[2]; d[1] = q[1]; d[2] = q[0];
		}
	free(bigme_tab);
	bigme_tab = t;
	return 0;
}

static float clamp01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }

/* One grey level through the shader (colorMode 0) and the driver's grey conversion. */
static int bigme_grey(int c, int contrast, int brightness, int enhance)
{
	float v = (float)c / 255.0f, rgb[3];
	if (contrast > 0) {
		float lum = v * 0.2126f + v * 0.7152f + v * 0.0722f;
		float base = fmaxf(0.5f, 1.0f - (float)contrast * 0.01f);
		float g = base * 1.5f + (base - base * 1.5f) * lum;   /* mix(base * 1.5, base, lum) */
		v = clamp01(1.0f - powf(1.0f - v, g));
	}
	if (brightness > 0) v = powf(v, 1.001f - (float)brightness / 100.0f);
	rgb[0] = rgb[1] = rgb[2] = v;
	if (enhance > 0 && bigme_tab) {
		float blue = v * 63.0f, f = blue - floorf(blue);
		float q1y = floorf(floorf(blue) / 8.0f), q1x = floorf(blue) - q1y * 8.0f;
		float q2y = floorf(ceilf(blue) / 8.0f), q2x = ceilf(blue) - q2y * 8.0f;
		int x1 = (int)floorf(q1x * 64.0f + 63.0f * v), y1 = (int)floorf(q1y * 64.0f + 63.0f * v);
		int x2 = (int)floorf(q2x * 64.0f + 63.0f * v), y2 = (int)floorf(q2y * 64.0f + 63.0f * v);
		const uint8_t *a = bigme_tab + ((size_t)y1 * 512 + x1) * 3, *b = bigme_tab + ((size_t)y2 * 512 + x2) * 3;
		for (int k = 0; k < 3; k++) {
			float ca = a[k] / 255.0f, cb = b[k] / 255.0f;
			rgb[k] = clamp01(ca + (cb - ca) * f);
		}
	}
	int o[3];
	for (int k = 0; k < 3; k++) o[k] = (int)(clamp01(rgb[k]) * 255.0f + 0.5f);
	return (306 * o[0] + 601 * o[1] + 117 * o[2] + 512) >> 10;
}

/* Image settings as a lookup table over the 256 gray levels (0 = black), applied to the focused app in
 * blit (step 4b): dark 0..100 = black point 0..150 and bleach 0..100 = white point 255..105 (linear
 * stretch between them; own approximation), then contrast and brightness: 1..100 = Bigme's shader
 * (bigme_grey), -100..-1 = own extension (contrast: slope 0..1 around 128; brightness: v + k*v*(255-v)/255,
 * k = brightness/100), then colour enhance as Bigme: only in HD/REGAL (Bigme zeroes it in refresh modes
 * 178/179). Returns 0 for the identity. */
static int policy_lut(const struct policy *p, uint8_t lut[256])
{
	int bp = p->dark * 150 / 100, wp = 255 - p->bleach * 150 / 100;
	int ce = p->mode == EINKD_HD || p->mode == EINKD_REGAL ? p->color_enhance : 0;
	int bc = p->contrast > 0 ? p->contrast : 0, bb = p->brightness > 0 ? p->brightness : 0;
	int ident = 1;
	if (wp <= bp) wp = bp + 1;
	if (!bigme_tab) ce = 0;
	for (int v = 0; v < 256; v++) {
		int x = (v - bp) * 255 / (wp - bp);
		x = x < 0 ? 0 : x > 255 ? 255 : x;
		if (p->contrast < 0) x = 128 + (x - 128) * (100 + p->contrast) / 100;
		if (p->brightness < 0) x += p->brightness * x * (255 - x) / (100 * 255);
		x = x < 0 ? 0 : x > 255 ? 255 : x;
		if (bc || bb || ce) x = bigme_grey(x, bc, bb, ce);
		lut[v] = (uint8_t)x;
		if (lut[v] != v) ident = 0;
	}
	return !ident;
}

static int gray_content(const struct state *st)
{
	int m = st->pol.mode;
	return m == EINKD_HD || m == EINKD_REGAL;
}

static long long rect_area(struct rect r)
{
	return rect_empty(r) ? 0 : (long long)(r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1);
}

/* Queue a screen rect in a waveform mode (EINKD_AUTO = the profile's mode). */
static void panel_request(struct state *st, int mode, struct rect r, long long now)
{
	panel_request_one(st, mode, r, now);
	if (mode == EINKD_GC16 && gray_content(st)) st->follow = rect_union(st->follow, rect_clip(r, SCREEN));
}

static void panel_request_one(struct state *st, int mode, struct rect r, long long now)
{
	if (mode == EINKD_AUTO) mode = st->pol.mode;
	if (mode <= EINKD_AUTO || mode >= EINKD_NMODES) return;
	r = rect_clip(r, SCREEN);
	if (rect_empty(r)) return;
	if (!rect_empty(st->pend) && st->pend_mode != mode)
		flush_pending(st, now);
	if (!rect_empty(st->pend) && st->pend_mode != mode) {   /* held: keep the better-quality mode */
		st->pend = rect_union(st->pend, r);
		if (mode == EINKD_GC16) st->pend_mode = mode;
		st->pend_follow = 0;
		return;
	}
	/* DU/A2: two areas far apart go out as two updates, not as their bounding box (a key and the text
	 * field 600 px above it made one ~1048x1100 A2 update: typing took ~1 s per key, 2026-12-07) */
	if (!rect_empty(st->pend) && !st->hold && (mode == EINKD_FAST || mode == EINKD_EXTREME)) {
		struct rect u = rect_union(st->pend, r);
		if (rect_area(u) > SPLIT_PX && rect_area(u) > 2 * (rect_area(st->pend) + rect_area(r)))
			flush_pending(st, now);
	}
	if (rect_empty(st->pend)) st->pend_first = now;
	st->pend_mode = mode;
	st->pend = rect_union(st->pend, r);
	st->pend_last = now;
	st->pend_follow = 0;                     /* set again by panel_request for its own follow-up */
}

static void panel_clean(struct state *st, long long now)
{
	flush_pending(st, now);
	panel_request(st, EINKD_GC16, SCREEN, now);
	flush_pending(st, now);
	if (!st->hold) st->dirty = st->fastdirty = EMPTY;
}

/* Run due work; returns the next deadline (LLONG_MAX = none). */
static long long tick(struct state *st, long long now)
{
	if (st->hold) return LLONG_MAX;
	if (!rect_empty(st->pend)) {
		if (now - st->pend_last >= COALESCE_MS || now - st->pend_first >= MAXLAT_MS)
			flush_pending(st, now);
		else {
			long long a = st->pend_last + COALESCE_MS, b = st->pend_first + MAXLAT_MS;
			return a < b ? a : b;
		}
	}
	/* full refresh every N content updates (pol.clean_every) */
	if (st->clean_due && !rect_empty(st->dirty)) {
		struct rect d = st->dirty;
		panel_request(st, EINKD_GC16, d, now);
		flush_pending(st, now);
		st->dirty = EMPTY;
		st->since_clean = st->clean_due = 0;
	}
	/* scroll mode: after the finger is lifted and the app's last frames, the area once in the app's
	 * mode (nothing to do in EXTREME; GC16 first in Magazine/Comic) */
	if (!rect_empty(st->scrolled) && !st->scrolling) {
		if (now >= st->scroll_end + SCROLL_TAIL_MS) {
			struct rect d = st->scrolled;
			st->scrolled = EMPTY;
			if (gray_content(st)) {
				/* Magazine/Comic: HD or REGAL alone leave A2 ghosting around images (panel
				 * 2026-12-07): GC16, then the mode (panel_request adds it) */
				panel_request(st, EINKD_GC16, d, now);
				flush_pending(st, now);
			} else if (st->pol.mode != EINKD_EXTREME) {
				panel_request(st, st->pol.mode, d, now);
				st->pend_follow = 1;     /* a redraw, not an app update (the A2 frames made it dirty) */
				flush_pending(st, now);
			}
		} else {
			return st->scroll_end + SCROLL_TAIL_MS;
		}
	}
	/* auto clean: on the stock kernel the driver's clean_a2 (docs/eink-driver.md "How Bigme cleans the
	 * screen"), set per app in profile_apply. Without it (KMS backend) einkd cleans itself: once nothing was
	 * sent for AUTOCLEAN_MS, the area drawn in FAST/EXTREME since the last clean in GL16 (true greys back, no
	 * flash on white; the stock clean's waveform is not known) */
	if (st->self_clean && st->pol.auto_clean && !st->noclean && !rect_empty(st->fastdirty) &&
	    rect_empty(st->scrolled) && !st->scrolling) {
		if (now - st->last_flush < AUTOCLEAN_MS) return st->last_flush + AUTOCLEAN_MS;
		struct rect d = st->fastdirty;
		st->fastdirty = EMPTY;
		flush_code(st, EINKD_GC16, d, CODE_SELF_CLEAN);
		st->last_flush = now;
	}
	return LLONG_MAX;
}

static void state_profile(struct state *st, int prof, const struct policy *pol)
{
	st->profile = prof;
	st->pol = pol ? *pol : PRESETS[prof];
	st->since_clean = st->clean_due = 0;
	if (!st->pol.scroll) st->scrolling = 0;
}

/* Mode for an update of the focused app (refresh class PARTIAL, UI, AUTO or FAST): EXTREME while a
 * finger scrolls it; after release only for "fast" frames for SCROLL_TAIL_MS (the app's last scrolled
 * frames; a swiped page turn arrives after release as a normal update and keeps the app's mode). */
static int scroll_mode(struct state *st, int mode, int refresh, long long now)
{
	if (!st->pol.scroll) return mode;
	if (st->scrolling) return EINKD_EXTREME;
	if (refresh == EINKD_RF_FAST && now < st->scroll_end + SCROLL_TAIL_MS) return EINKD_EXTREME;
	return mode;
}

static void state_init(struct state *st, uint8_t *screen, uint8_t *b0, uint8_t *b1)
{
	memset(st, 0, sizeof *st);
	st->screen = screen;
	st->buf[0] = b0;
	st->buf[1] = b1;
	st->last_sent = st->pend = st->dirty = st->scrolled = st->follow = st->fastdirty = st->sleep_rect = EMPTY;
	st->pol = PRESETS[EINKD_PROF_DEFAULT];
	copy_rotated(b0, screen, SCREEN);
	copy_rotated(b1, screen, SCREEN);
}

#ifndef EINKD_SELFTEST
/* ======================= server: clients, surfaces, composition ======================= */

#define MAXCL 16
#define SLOTS 10
#define FRAME_MAX 64
#define SLEEP_APP_MS 2000      /* how long the focused app may take to draw its sleep screen */
/* wait after the last update before the display may be switched off. The driver queues: KOReader's two GC16s of
 * the sleep screen (0.63 s each with rails-on) end up to 1.3 s after the last commit; with 1.2 s the display went
 * off during the second and the driver's drain at CRTC disable left the sleep screen broken (2026-12-13). */
#define SLEEP_SETTLE_MS 600    /* was 2000 while the kernel broke an update still running at display off (its
                                * CRTC-disable drain ran with the output already off); it now finishes the
                                * queue first (mtk_crtc_eink_drain), so this only catches an app drawing twice */
static long long sleep_settle_ms = SLEEP_SETTLE_MS;   /* EINKD_SLEEP_SETTLE_MS (tests) */
#define IDLE_OFF_MS 2000
static long long idle_off_ms;      /* EINKD_IDLE_OFF_MS: output off this long after the last update / touch; 0 = never */
#define AUTO_N 4               /* AUTO: a damage after this many earlier ones ... */
#define AUTO_WINDOW_MS 1000    /* ... within this time is sent in EXTREME (A2) */
#define EDGE_PX 40             /* overlay gesture: swipe down starting this close to the top edge ... */
#define SWIPE_PX 120           /* ... and moving at least this far down */
#define PROF_TABLE 64          /* stored per-app profiles */
enum { OWNER_NONE = -1, OWNER_CLOSE = -2, OWNER_BAR = -3, OWNER_EDGE = -4, OWNER_FB = -5 };  /* touch owners besides clients */

struct client {
	int fd;                    /* -1 = free */
	int role, hello;
	uint32_t flags, id;
	char name[32];
	int x, y, w, h;
	uint8_t *mem;
	size_t len;
	char shm[48];
	long long dmg[AUTO_N];
	int dmg_i;
	int prof_cur, prof_saved;  /* refresh profile: temporary (SET_PROFILE), stored for the name; -1 = none */
	int drawn;                 /* sent its first damage */
	unsigned gen;              /* surface file generation (a rotation makes a new one) */
};

struct slot { int id, x, y; };

enum { SLEEP_NONE, SLEEP_WAIT_APP, SLEEP_SETTLE };

/* Soft keys below the panel, left to right (docs/hardware.md) and their default actions. */
#define NKEYS 5
static const int soft_codes[NKEYS] = { KEY_MENU, KEY_HOME, KEY_BACK, KEY_VOLUMEDOWN, KEY_VOLUMEUP };
static const char *const key_defaults[NKEYS] = { "menu", "home", "back", "home", "overlay" };
/* Actions: forwarded to the focused app as a key (menu back next prev ko:ID) or done by the system. */
static const char *const key_simple[] = { "none", "menu", "home", "back", "overlay", "refresh", "sleep",
					   "light", "next", "prev", NULL };
#define KEY_KO_BASE KEY_MACRO1   /* ko:ID on soft key N reaches the app as KEY_MACRO1 + N - 1 */

#define NKBD 4             /* external keyboards at the same time */
#define NKBDKEYS 256

#define START_BAR_MS 1000 /* start: the first app has drawn, the status bar has not: wait this much longer */
#define AWAIT_MS 2000   /* focus refresh of an app that has not drawn yet: wait at most this long */

struct srv {
	struct state p;
	/* rotation (CTL_ROTATE): surfaces are composed in screen coordinates into scr (lw x lh); every request copies
	 * its rect rotated into the portrait screen of the pipeline (p.screen). rot 0: scr is p.screen. */
	int rot, lw, lh, rot_saved;
	uint8_t *scr, *lbuf;
	int await;                 /* focused app without a first frame: the focus GC16 waits for it (-1 = none) */
	struct rect sleep_held;    /* screen area drawn after SLEEP_READY and not sent (srv_request), sent on resume */
	int sleep_held_mode;
	struct rect sleep_draw;    /* screen area the app drew for its sleep screen (PREPARE_SLEEP .. SLEEP_READY): one update */
	int sleep_draw_mode;
	long long await_until;
	struct client cl[MAXCL];
	int stack[MAXCL], nstack;  /* app/launcher clients, focused = last */
	int bar, bar_h, bar_shown; /* status bar client (-1 = none), height, last VISIBLE/HIDDEN sent */
	int ovl, ovl_h, ovl_open;  /* overlay client (-1 = none), its height, shown */
	long long pw_wait;         /* PAGE power sent: the overlay must redraw by then, else the fallback (0 = none) */
	int fb_open;               /* einkd's own power menu shown (Q4) */
	struct font *font;         /* for it (NULL: buttons without text) */
	int def_profile;           /* profile of apps without their own (einkd -p, CTL_PROFILE) */
	int def_stored;            /* def_profile chosen with CTL_PROFILE: kept in the policy file ("*") */
	const char *state_path;    /* stored per-app profiles */
	struct { char name[32]; int prof, has_custom; struct policy custom; } saved[PROF_TABLE];
	int nsaved;
	int g_x, g_y, g_dy;        /* system gesture (bar tap, edge swipe) */
	uint8_t lut[256];          /* image settings of the focused app (policy_lut); lut_on: not identity */
	int lut_on;
	int sharpen;               /* text_enhance of the focused app (0 = off), applied in blit */
	const char *af_path;       /* driver anti-flicker switch (NULL = none); af_cur: last written, -1 */
	int af_cur;
	const char *ca_path;       /* driver auto clean switch clean_a2 (NULL = none); ca_cur as af_cur */
	int ca_cur;
	const char *keys_path;     /* soft key actions (EINKD_KEYS, default /etc/b6-keys.conf) */
	char keys[NKEYS][64];
	int key_swallow[NKEYS];    /* the press ran a system action: drop its repeat/release */
	uint32_t next_id;
	const char *shm_dir;
	/* auto sleep (CTL_IDLE, AUTO_SLEEP) */
	int idle_min;
	long long last_input, idle_unit;   /* idle_unit: ms per minute (60000; EINKD_IDLE_UNIT_MS in tests) */
	/* sleep */
	int sleep_ctl, sleep_phase, asleep;
	long long start_hold;      /* after the start: nothing shown until the first app has drawn, at most until then */
	int sleep_app_dmg;         /* the app in front sent damage while it prepared this sleep (PREPARE_SLEEP .. SLEEP_READY) */
	int sleep_app;             /* this sleep's screen came from an app (PREPARE_SLEEP sent): it repaints on RESUMED */
	int sleep_dim;             /* no sleep screen from the app: einkd shows its own (EINKD_SLEEP_SCREEN, default dim) */
	int sleep_own;             /* this sleep shows einkd's own sleep screen: the screen is composed again on resume */
	int sleep_blur;            /* own sleep screen: blur strength 0..4 (CTL_SLEEP_SCREEN; 2 = default) */
	int sleep_page;            /* after an app's sleep screen: show the screen from before the sleep at once */
	int sleep_opt_stored;      /* the options were set with CTL_SLEEP_SCREEN: kept in the policy file */
	int sleep_frost;           /* cover=frost: einkd's blur, fade and picture also over an app's own sleep screen */
	int sleep_frosted;         /* this sleep: einkd's screen lies over an app's own (wake=page still applies) */
	int sleep_clock;           /* clock=off|charging|always (0..2): the setting b6-suspend reads; einkd only keeps it */
	int sleep_dots;            /* digits=dots: the clock in the lower-power look (clock_dots) */
	int clock_want;            /* this sleep was asked for with the clock (CTL_SLEEP arg 1) */
	int clock_shown;           /* the clock is on the sleep screen; clock_min = the minute it shows (h * 60 + m) */
	int clock_min, clock_ticks;
	int clock_ctl;             /* control client waiting for a clock update (main loop: output off, then the reply) */
	int wake_on;               /* resume: an app repaints now, switch the output on while it does (main loop) */
	long long last_touch;      /* last touch frame (idle output off) */
	int sleep_stored;          /* the sleep-screen mode was set with CTL_SLEEP_MODE: kept in the policy file */
	uint32_t sleep_serial;
	long long sleep_deadline;
	/* input */
	int in_fd, owner;
	int slot;                  /* current ABS_MT_SLOT of the driver stream */
	struct slot cur[SLOTS], sent[SLOTS];
	int keyzone;               /* mainline touch: soft keys arrive as touches below the display */
	int zone[SLOTS];           /* soft key (0..4) held by the finger in this slot, -1 = none */
	struct input_event frame[FRAME_MAX];
	int frame_n;
	/* external keyboards */
	int kbd_fd[NKBD], kbd_watch;       /* -1 = none; inotify on /dev/input */
	char kbd_path[NKBD][64];
	int kbd_layout, kbd_stored, kbd_caps;   /* LAYOUTS index; set with CTL_KEYBOARD: kept in the policy file */
	int kbd_meta;                      /* the Super key is down and no other key was pressed since */
	uint8_t kbd_down[NKBDKEYS];
	uint32_t kbd_to[NKBDKEYS];         /* client id that got the press (0 = none) */
};

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void send_msg(struct client *c, void *m, size_t len)
{
	if (c->fd < 0) return;
	if (send(c->fd, m, len, MSG_NOSIGNAL | MSG_DONTWAIT) < 0 && c->hello)
		fprintf(stderr, "einkd: send to %s: %s\n", c->name, strerror(errno));
}

static void send_simple(struct client *c, int type)
{
	struct einkd_hdr h;
	einkd_hdr_init(&h, type, sizeof h);
	send_msg(c, &h, sizeof h);
}

static int focused(struct srv *s) { return s->nstack ? s->stack[s->nstack - 1] : -1; }

static int bar_visible(struct srv *s)
{
	int f = focused(s);
	return s->bar >= 0 && !(f >= 0 && (s->cl[f].flags & EINKD_FL_FULLSCREEN));
}

static int is_visible(struct srv *s, int i)
{
	if (s->fb_open) return 0;              /* einkd's power menu is modal: surfaces only update their memory */
	if (s->cl[i].role == EINKD_ROLE_OVERLAY) return s->ovl_open;
	return s->cl[i].role == EINKD_ROLE_STATUSBAR ? bar_visible(s) : i == focused(s);
}

/* ---- rotation helpers: screen (lx, ly) <-> portrait (px, py) for rot = EINKD_ROT_* (how the device is turned) ---- */
static void rot_pt(int rot, int lx, int ly, int *px, int *py)
{
	switch (rot) {
	case EINKD_ROT_CW: *px = ly; *py = EINKD_H - 1 - lx; break;
	case EINKD_ROT_UPSIDE_DOWN: *px = EINKD_W - 1 - lx; *py = EINKD_H - 1 - ly; break;
	case EINKD_ROT_CCW: *px = EINKD_W - 1 - ly; *py = lx; break;
	default: *px = lx; *py = ly;
	}
}

static void unrot_pt(int rot, int px, int py, int *lx, int *ly)
{
	switch (rot) {
	case EINKD_ROT_CW: *lx = EINKD_H - 1 - py; *ly = px; break;
	case EINKD_ROT_UPSIDE_DOWN: *lx = EINKD_W - 1 - px; *ly = EINKD_H - 1 - py; break;
	case EINKD_ROT_CCW: *lx = py; *ly = EINKD_W - 1 - px; break;
	default: *lx = px; *ly = py;
	}
}

/* screen rect -> portrait rect (inverse: portrait -> screen) */
static struct rect rot_rect(int rot, struct rect r, int inverse)
{
	if (rect_empty(r) || !rot) return r;
	int ax, ay, bx, by;
	(inverse ? unrot_pt : rot_pt)(rot, r.x0, r.y0, &ax, &ay);
	(inverse ? unrot_pt : rot_pt)(rot, r.x1, r.y1, &bx, &by);
	return (struct rect){ ax < bx ? ax : bx, ay < by ? ay : by, ax > bx ? ax : bx, ay > by ? ay : by };
}

static struct rect lscreen(struct srv *s) { return (struct rect){ 0, 0, s->lw - 1, s->lh - 1 }; }

/* Fullscreen client that rotates itself (FL_ROTATES): surface and touch stay portrait. */
static int selfrot(struct srv *s, struct client *c) { return s->rot && (c->flags & EINKD_FL_ROTATES); }

/* surface rect -> screen rect and back */
static struct rect surf_to_screen(struct srv *s, struct client *c, struct rect r)
{
	if (rect_empty(r)) return EMPTY;
	if (selfrot(s, c)) return rot_rect(s->rot, r, 1);
	return (struct rect){ c->x + r.x0, c->y + r.y0, c->x + r.x1, c->y + r.y1 };
}

static struct rect screen_to_surf(struct srv *s, struct client *c, struct rect r)
{
	if (rect_empty(r)) return EMPTY;
	if (selfrot(s, c)) return rot_rect(s->rot, r, 0);
	return (struct rect){ r.x0 - c->x, r.y0 - c->y, r.x1 - c->x, r.y1 - c->y };
}

/* The screen rect of a client */
static struct rect cl_rect(struct srv *s, struct client *c)
{
	return surf_to_screen(s, c, (struct rect){ 0, 0, c->w - 1, c->h - 1 });
}

/* Row y of a rect, x = x0..x1, maps to dst[base + x * step]: the index of (0, y) and the step per x (from two
 * points, so one loop serves every rotation). fwd: screen -> portrait (stride EINKD_W), else portrait -> screen. */
static void rot_row(struct srv *s, int fwd, int y, long *base, long *step)
{
	int ax, ay, bx, by;
	if (fwd) { rot_pt(s->rot, 0, y, &ax, &ay); rot_pt(s->rot, 1, y, &bx, &by); }
	else { unrot_pt(s->rot, 0, y, &ax, &ay); unrot_pt(s->rot, 1, y, &bx, &by); }
	long w = fwd ? EINKD_W : s->lw;
	*base = (long)ay * w + ax;
	*step = (long)by * w + bx - *base;
}

/* A screen rect into the portrait screen of the pipeline (rotated). */
static void rot_copy(struct srv *s, struct rect r)
{
	for (int y = r.y0; y <= r.y1; y++) {
		long base, step;
		rot_row(s, 1, y, &base, &step);
		const uint8_t *src = s->scr + (size_t)y * s->lw;
		uint8_t *d = s->p.screen + base;
		for (int x = r.x0; x <= r.x1; x++) d[(long)x * step] = src[x];
	}
}

/* A logical screen rect as the pipeline's (portrait) rect; a rotated screen is copied into the pipeline's image. */
static struct rect srv_panel_rect(struct srv *s, struct rect r)
{
	r = rect_clip(r, lscreen(s));
	if (s->rot && !rect_empty(r)) {
		rot_copy(s, r);
		r = rot_rect(s->rot, r, 0);
	}
	return r;
}

/* Does the panel show the pipeline's image in r already, in sleep-screen quality (this sleep's sleep_img)? */
static int sleep_shown(const struct state *st, struct rect r)
{
	r = rect_clip(r, SCREEN);
	if (rect_empty(r) || !rect_contains(st->sleep_rect, r)) return 0;
	for (int y = r.y0; y <= r.y1; y++)
		if (memcmp(st->screen + (size_t)y * EINKD_W + r.x0, sleep_img + (size_t)y * EINKD_W + r.x0,
			   (size_t)(r.x1 - r.x0 + 1)))
			return 0;
	return 1;
}

/* Queue a screen rect for the panel: the pipeline gets it in portrait coordinates.
 * Around a sleep (not in sleep mode "app", which sends the app's own sequence as it comes):
 * - PREPARE_SLEEP .. SLEEP_READY: the app draws its sleep screen. Composed and held; sleep_settle sends the final
 *   image once, in the sleep-screen quality. KOReader sends a white flash, the cover, and with its "extra
 *   redraws" black and the cover again: four full GC16s, 2.2 s until the display was off (the owner 2026-12-20).
 * - after SLEEP_READY and while asleep: the sleep screen is final. Later updates are composed, held and sent on
 *   resume (sleep_resume), unless the panel shows that image already (the extra redraws end with the cover).
 *   On mainline an EXTREME there became the driver's 8-pass Video job over the GC16 sleep screen and left it
 *   half drawn, partly negative (2026-12-13). */
static void srv_request(struct srv *s, int mode, struct rect r, long long now)
{
	int own = s->p.sleep_mode == SLEEPMODE_APP;
	if (s->sleep_phase == SLEEP_WAIT_APP && !own) {
		if (s->p.verbose) fprintf(stderr, "einkd: %s for the sleep screen: held until SLEEP_READY\n", einkd_mode_names[mode]);
		s->sleep_draw = rect_union(s->sleep_draw, rect_clip(r, lscreen(s)));
		s->sleep_draw_mode = mode;
		return;
	}
	if ((s->sleep_phase == SLEEP_SETTLE && (mode != EINKD_GC16 || !own)) || (s->asleep && !own)) {
		if (s->p.verbose) fprintf(stderr, "einkd: %s during sleep: held\n", einkd_mode_names[mode]);
		if (mode == EINKD_GC16 || rect_empty(s->sleep_held) || s->sleep_held_mode != EINKD_GC16)
			s->sleep_held_mode = mode;          /* as the pipeline: the better quality stays */
		s->sleep_held = rect_union(s->sleep_held, rect_clip(r, lscreen(s)));
		return;
	}
	panel_request(&s->p, mode, srv_panel_rect(s, r), now);
}

/* Resume: what was held is sent now, unless the panel shows it (call before st->sleep_rect is reused). */
static void sleep_resume(struct srv *s, long long now)
{
	struct rect h = rect_union(s->sleep_held, s->sleep_draw);
	int mode = rect_empty(s->sleep_held) ? s->sleep_draw_mode : s->sleep_held_mode;
	if (!rect_empty(s->sleep_held) && !rect_empty(s->sleep_draw) && s->sleep_draw_mode == EINKD_GC16) mode = EINKD_GC16;
	s->sleep_held = s->sleep_draw = EMPTY;
	if (rect_empty(h)) return;
	h = srv_panel_rect(s, h);
	if (sleep_shown(&s->p, h)) {
		if (s->p.verbose) fprintf(stderr, "einkd: held update: the panel shows it already, not sent\n");
		return;
	}
	panel_request(&s->p, mode, h, now);
}

/* Copy a surface rect (surface coordinates, clipped) into the screen; returns the screen rect. */
static struct rect blit(struct srv *s, struct client *c, struct rect r)
{
	int app = focused(s) >= 0 && c == &s->cl[focused(s)];
	int a = app ? s->sharpen : 0, lut = app && s->lut_on;
	if (a) r = (struct rect){ r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1 };   /* pixels depend on neighbours */
	r = rect_clip(r, (struct rect){ 0, 0, c->w - 1, c->h - 1 });
	if (rect_empty(r) || !c->mem) return EMPTY;
	size_t n = (size_t)(r.x1 - r.x0 + 1);
	int sr = selfrot(s, c);
	static uint8_t tmp[EINKD_H];   /* a self-rotating surface's row (portrait, <= EINKD_W), then scattered */
	for (int y = r.y0; y <= r.y1; y++) {
		uint8_t *d = sr ? tmp : s->scr + (size_t)(c->y + y) * s->lw + c->x + r.x0;
		const uint8_t *row = c->mem + (size_t)y * c->w, *src = row + r.x0;
		if (a) {
			/* text enhance: 4-neighbour unsharp mask, amount text_enhance/100 (edges clamped) */
			const uint8_t *up = c->mem + (size_t)(y > 0 ? y - 1 : y) * c->w;
			const uint8_t *dn = c->mem + (size_t)(y < c->h - 1 ? y + 1 : y) * c->w;
			for (int x = r.x0; x <= r.x1; x++) {
				int v = row[x], l = row[x > 0 ? x - 1 : x], rr = row[x < c->w - 1 ? x + 1 : x];
				v += (4 * v - l - rr - up[x] - dn[x]) * a / 400;
				v = v < 0 ? 0 : v > 255 ? 255 : v;
				d[x - r.x0] = lut ? s->lut[v] : (uint8_t)v;
			}
		} else if (!lut) memcpy(d, src, n);
		else for (size_t i = 0; i < n; i++) d[i] = s->lut[src[i]];
		if (sr) {
			long base, step;
			rot_row(s, 0, y, &base, &step);
			uint8_t *o = s->scr + base;
			for (int x = r.x0; x <= r.x1; x++) o[(long)x * step] = tmp[x - r.x0];
		}
	}
	return surf_to_screen(s, c, r);
}

/* Recompose the whole screen (focus or layout change) and queue a clean full update. */
/* ---- einkd's own power menu (fallback, Q4): box FB_Y0..FB_Y1, three buttons ---- */
#define PW_WAIT_MS 1000
#define FB_Y0 360
#define FB_Y1 1100
#define FB_BTN_X0 96
#define FB_BTN_X1 975
#define FB_BTN_H 150
static const int fb_btn_y[3] = { 520, 710, 900 };
static const char *const fb_btn_text[3] = { "Power off", "Restart", "Cancel" };
/* Laid out for portrait; in landscape the same layout, centred (offsets FB_DX, FB_DY) */
#define FB_DX(s) (((s)->lw - EINKD_W) / 2)
#define FB_DY(s) (((s)->lh - EINKD_H) / 2)
static struct rect fb_box(struct srv *s) { return (struct rect){ 0, FB_Y0 + FB_DY(s), s->lw - 1, FB_Y1 + FB_DY(s) }; }

static void fb_fill(struct srv *s, int x0, int y0, int x1, int y1, uint8_t v)
{
	for (int y = y0; y <= y1; y++) memset(s->scr + (size_t)y * s->lw + x0, v, (size_t)(x1 - x0 + 1));
}

static void fb_frame(struct srv *s, int x0, int y0, int x1, int y1, int t)
{
	fb_fill(s, x0, y0, x1, y0 + t - 1, 0);
	fb_fill(s, x0, y1 - t + 1, x1, y1, 0);
	fb_fill(s, x0, y0, x0 + t - 1, y1, 0);
	fb_fill(s, x1 - t + 1, y0, x1, y1, 0);
}

static void fb_text(struct srv *s, const char *t, int cx, int y, int scale)
{
	if (!s->font) return;
	struct canvas cv = { s->scr, s->lw, s->lh };
	int w = (int)strlen(t) * s->font->w * scale, x = cx - w / 2;
	for (const char *c = t; *c; c++, x += s->font->w * scale) font_draw(&cv, s->font, x, y, scale, (uint8_t)*c, 0);
}

static void fb_draw(struct srv *s)
{
	int dx = FB_DX(s), dy = FB_DY(s);
	fb_fill(s, 0, FB_Y0 + dy, s->lw - 1, FB_Y1 + dy, 0xff);
	fb_fill(s, 0, FB_Y0 + dy, s->lw - 1, FB_Y0 + dy + 3, 0);
	fb_fill(s, 0, FB_Y1 + dy - 3, s->lw - 1, FB_Y1 + dy, 0);
	fb_text(s, "Power", s->lw / 2, FB_Y0 + dy + 40, 4);
	for (int b = 0; b < 3; b++) {
		fb_frame(s, FB_BTN_X0 + dx, fb_btn_y[b] + dy, FB_BTN_X1 + dx, fb_btn_y[b] + dy + FB_BTN_H - 1, 5);
		fb_text(s, fb_btn_text[b], s->lw / 2, fb_btn_y[b] + dy + (FB_BTN_H - (s->font ? s->font->h : 0) * 4) / 2, 4);
	}
}

static void compose_all(struct srv *s, long long now)
{
	/* An app that has not drawn yet: its surface holds whatever its first, unfinished frame left
	 * there. A GC16 of that (KOReader's start: its UI stretched over the screen) stayed as a ghost under
	 * the app's first real frame in DU (panel 2026-12-07). Keep the screen until that frame comes. */
	int fa = focused(s);
	if (fa >= 0 && !s->cl[fa].drawn) {
		if (s->await != fa) { s->await = fa; s->await_until = now + AWAIT_MS; }
		return;
	}
	s->await = -1;
	memset(s->scr, 0xff, (size_t)s->lw * s->lh);
	if (bar_visible(s)) {
		struct client *b = &s->cl[s->bar];
		blit(s, b, (struct rect){ 0, 0, b->w - 1, b->h - 1 });
	}
	int f = focused(s);
	if (f >= 0) {
		struct client *c = &s->cl[f];
		blit(s, c, (struct rect){ 0, 0, c->w - 1, c->h - 1 });
	}
	if (s->ovl_open) {
		struct client *o = &s->cl[s->ovl];
		blit(s, o, (struct rect){ 0, 0, o->w - 1, o->h - 1 });
	}
	if (s->fb_open) fb_draw(s);
	srv_request(s, EINKD_GC16, lscreen(s), now);
}

/* einkd's own sleep screen, for a focused app that draws none (launcher, Qt apps, KOReader without a
 * screensaver): the screen as it is, lightly blurred and faded, with a small picture at the bottom right
 * (the owner 2026-12-21, as PocketBook does it). It tells a sleeping reader from one that is on, and what is on the
 * page stays recognisable. The picture is a PAM file (GRAYSCALE_ALPHA; tools/b6_sleep_image.py), optional. */
#define SLEEP_BLUR_DEFAULT 2    /* strength 0..4 -> box radius in pixels (0 = no blur, faded only) */
static const int sleep_blur_radius[5] = { 0, 1, 2, 4, 7 };
#define SLEEP_BLUR_RUNS 2       /* box blurs in a row (2 = a triangle filter) */
#define SLEEP_FADE      50      /* per cent of the contrast that stays: black becomes mid grey */
#define SLEEP_PIC_MARGIN 56
#define SLEEP_PIC_MAX   600
static uint8_t sleep_before[EINKD_W * EINKD_H];   /* the screen at CTL_SLEEP: did the app draw a sleep screen? */
static uint8_t sleep_last[EINKD_W * EINKD_H];     /* the last sleep screen an app drew (sleep_settle), of client ... */
static uint32_t sleep_last_id;                    /* ... id; 0 = none */
static uint8_t sleep_tmp[EINKD_W * EINKD_H];
static struct { int w, h; uint8_t *ga; } sleep_pic;

static void sleep_pic_load(const char *path)
{
	static const char want[] = "DEPTH 2\nMAXVAL 255\nTUPLTYPE GRAYSCALE_ALPHA\nENDHDR\n";
	char hdr[128];
	int w = 0, h = 0, n = 0;
	FILE *f = fopen(path, "rb");
	if (!f) return;
	if (fscanf(f, "P7\nWIDTH %d\nHEIGHT %d\n%n", &w, &h, &n) == 2 && n > 0 && w > 0 && h > 0 &&
	    w <= SLEEP_PIC_MAX && h <= SLEEP_PIC_MAX && fread(hdr, 1, sizeof want - 1, f) == sizeof want - 1 &&
	    !memcmp(hdr, want, sizeof want - 1)) {
		uint8_t *ga = malloc((size_t)w * h * 2);
		if (ga && fread(ga, 2, (size_t)w * h, f) == (size_t)w * h) {
			sleep_pic.w = w; sleep_pic.h = h; sleep_pic.ga = ga;
		} else free(ga);
	}
	if (!sleep_pic.ga) fprintf(stderr, "einkd: %s: not a GRAYSCALE_ALPHA PAM up to %d x %d, no sleep picture\n",
				   path, SLEEP_PIC_MAX, SLEEP_PIC_MAX);
	fclose(f);
}

/* One box blur of radius R along x (step 1) or y (step = stride), edges clamped. */
static void sleep_box(uint8_t *dst, const uint8_t *src, int n, int lines, long step, long line_step, int R)
{
	for (int l = 0; l < lines; l++) {
		const uint8_t *a = src + l * line_step;
		uint8_t *d = dst + l * line_step;
		int sum = 0;
		for (int k = -R; k <= R; k++) sum += a[(long)(k < 0 ? 0 : k >= n ? n - 1 : k) * step];
		for (int i = 0; i < n; i++) {
			d[(long)i * step] = (uint8_t)(sum / (2 * R + 1));
			int out = i - R, in = i + R + 1;
			sum += a[(long)(in >= n ? n - 1 : in) * step] - a[(long)(out < 0 ? 0 : out) * step];
		}
	}
}

/* Did the focused app change its part of the screen since CTL_SLEEP (= it drew a sleep screen)? */
static int sleep_app_drew(struct srv *s)
{
	int f = focused(s);
	struct rect r = rect_clip(f >= 0 ? cl_rect(s, &s->cl[f]) : lscreen(s), lscreen(s));
	for (int y = r.y0; y <= r.y1 && !rect_empty(r); y++)
		if (memcmp(s->scr + (size_t)y * s->lw + r.x0, sleep_before + (size_t)y * s->lw + r.x0, (size_t)(r.x1 - r.x0 + 1)))
			return 1;
	return 0;
}

/* ---- Clock on the sleep screen (the owner 2026-12-21; clock=charging|always) ----
 * The time in the upper middle of the screen, laid over the sleep screen (an app's or einkd's own): black digits
 * with a white rim, no box (owner). b6-suspend asks for it: CTL_SLEEP arg 1 (part of the one sleep-screen
 * update), then CTL_SLEEP_CLOCK once a minute (system sleep: by RTC alarm).
 * Digits: the atlas of b6-clockfont (qt/clockfont: "0123456789:" in the UI font, a PGM of 11 cells; file
 * EINKD_CLOCK_FONT, default /run/b6-clock.pgm, read again when it changed). Without it einkd's own: round
 * strokes from lines and elliptic arcs on a 1 x 1.8 cell.
 * Only the changed pixels of the changed digits' box are driven; rims are prepared once per font: until 2026-12-27
 * a minute cost 0.4 s of computing (docs/power-mainline.md "Clock wake"). When all of them turn black or white a DU
 * does (10 frames instead of 29 at 25 C, 16 instead of 24 uAh a minute, measured 2026-12-27). With clock_dots that
 * is every minute: ink and rim have no grey edges, and the sleep screen is shown in black and white dots
 * (Floyd-Steinberg) at the pixels some digit or its rim can cover, so that a pixel a digit leaves is no grey. */
#define CLOCK_DH 150                   /* own digits: height, cell width, stroke */
#define CLOCK_DW (CLOCK_DH * 10 / 18)
#define CLOCK_STROKE 15.0f
#define CLOCK_RIM 6                    /* white rim around the ink, px */
#define CLOCK_FULL_EVERY 60            /* every 60th update of the clock is a GC16 of its area (ghosts) */
#define CLOCK_CELLS 11                 /* 0..9 and the colon */
static struct {
	uint8_t *ink;                      /* CLOCK_CELLS cells side by side: coverage */
	int cw, ch;                        /* cell size */
	int cx0, cx1;                      /* the colon's inked columns in its cell */
	int w, h;                          /* the clock's area on the screen (with the rim) */
	uint8_t *under;                    /* the sleep screen below it, w x h */
	uint8_t *base;                     /* what the digits are drawn over: under, with clock_dots partly in dots */
	uint8_t *prev;                     /* the area as it was before this drawing, w x h */
	uint8_t *rim;                      /* CLOCK_CELLS masks of (cw + 2 rim) x (ch + 2 rim): coverage of the white */
	struct timespec mtime;
	int own;                           /* einkd's own digits are loaded */
} clk;
static int clock_dots;                 /* the loaded digits: black and white only where digits can be (DU) */
static int clock_dots_env = -1;        /* EINKD_CLOCK_DOTS (measurements, tests): instead of the setting digits=fine|dots */
static const char *clock_font = "/run/b6-clock.pgm";
static const char *clock_conf = "/etc/b6-time.conf";   /* CLOCK_FORMAT=12|24 (Settings; EINKD_TIME_CONF) */
static const char *clock_fake;         /* EINKD_CLOCK_FILE: file with the seconds since the epoch (tests) */

/* A stroke: line (x0, y0)-(x1, y1), or with arc set an elliptic arc, centre (x0, y0), radii (x1, y1), from a0
 * to a1 degrees (y down: 0 = right, 90 = bottom, 270 = top). */
struct clock_stroke { int arc; float x0, y0, x1, y1, a0, a1; };
#define CL(x0, y0, x1, y1) { 0, x0, y0, x1, y1, 0, 0 }
#define CA(cx, cy, rx, ry, a0, a1) { 1, cx, cy, rx, ry, a0, a1 }
#define CEND { -1, 0, 0, 0, 0, 0, 0 }
static const struct clock_stroke clock_digit[10][4] = {
	{ CA(.5f, .9f, .5f, .9f, 0, 360), CEND },
	{ CL(.2f, .38f, .58f, 0), CL(.58f, 0, .58f, 1.8f), CEND },
	{ CA(.5f, .5f, .5f, .5f, 180, 405), CL(.854f, .854f, 0, 1.8f), CL(0, 1.8f, 1, 1.8f), CEND },
	{ CA(.5f, .45f, .5f, .45f, 200, 450), CA(.5f, 1.35f, .5f, .45f, 270, 520), CEND },
	{ CL(.75f, 0, 0, 1.25f), CL(0, 1.25f, 1, 1.25f), CL(.75f, 0, .75f, 1.8f), CEND },
	{ CL(.9f, 0, .17f, 0), CL(.17f, 0, .135f, .8f), CA(.45f, 1.25f, .55f, .55f, 235, 505), CEND },
	{ CA(.5f, 1.25f, .5f, .55f, 0, 360), CA(.9f, 1.25f, .9f, 1.25f, 180, 262), CEND },
	{ CL(0, 0, 1, 0), CL(1, 0, .35f, 1.8f), CEND },
	{ CA(.5f, .43f, .43f, .43f, 0, 360), CA(.5f, 1.33f, .5f, .47f, 0, 360), CEND },
	{ CA(.5f, .55f, .5f, .55f, 0, 360), CA(.1f, .55f, .9f, 1.25f, 0, 82), CEND },
};

/* Coverage of a round stroke of width CLOCK_STROKE along (ax, ay)-(bx, by) into a cw x ch buffer */
static void clock_seg(uint8_t *buf, int cw, int ch, int ox, float ax, float ay, float bx, float by)
{
	const float hw = CLOCK_STROKE / 2;
	int x0 = (int)((ax < bx ? ax : bx) - hw - 1), x1 = (int)((ax > bx ? ax : bx) + hw + 2);
	int y0 = (int)((ay < by ? ay : by) - hw - 1), y1 = (int)((ay > by ? ay : by) + hw + 2);
	float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
	for (int y = y0 < 0 ? 0 : y0; y <= y1 && y < ch; y++)
		for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < cw; x++) {
			float px = (float)x + .5f - ax, py = (float)y + .5f - ay, t = l2 > 0 ? (px * dx + py * dy) / l2 : 0;
			t = t < 0 ? 0 : t > 1 ? 1 : t;
			float ex = px - t * dx, ey = py - t * dy, c = hw + .5f - sqrtf(ex * ex + ey * ey);
			if (c <= 0) continue;
			uint8_t *d = buf + (size_t)y * cw * CLOCK_CELLS + ox + x, v = (uint8_t)(c >= 1 ? 255 : (int)(c * 255));
			if (v > *d) *d = v;
		}
}

static void clock_own_digits(void)
{
	const int cw = CLOCK_DW, ch = CLOCK_DH;
	const float in = CLOCK_STROKE / 2, sx = (float)cw - 2 * in - 8, sy = ((float)ch - 2 * in) / 1.8f, x = in + 4;
	uint8_t *buf = calloc((size_t)cw * CLOCK_CELLS, (size_t)ch);
	if (!buf) return;
	for (int g = 0; g < 10; g++)
		for (const struct clock_stroke *k = clock_digit[g]; k->arc >= 0; k++) {
			if (!k->arc) {
				clock_seg(buf, cw, ch, g * cw, x + k->x0 * sx, in + k->y0 * sy, x + k->x1 * sx, in + k->y1 * sy);
				continue;
			}
			float px = 0, py = 0;
			for (int i = 0; i <= 40; i++) {
				float a = (k->a0 + (k->a1 - k->a0) * (float)i / 40) * 3.14159265f / 180;
				float qx = x + (k->x0 + k->x1 * cosf(a)) * sx, qy = in + (k->y0 + k->y1 * sinf(a)) * sy;
				if (i) clock_seg(buf, cw, ch, g * cw, px, py, qx, qy);
				px = qx; py = qy;
			}
		}
	for (int k = 0; k < 2; k++)
		clock_seg(buf, cw, ch, 10 * cw, (float)cw / 2, (float)ch * (k ? .74f : .32f), (float)cw / 2, (float)ch * (k ? .74f : .32f) + .01f);
	free(clk.ink);
	clk.ink = buf; clk.cw = cw; clk.ch = ch; clk.own = 1;
}

/* The rims: the ink spread by CLOCK_RIM (a disc). With clock_dots ink and rims are made 1 bit. */
static void clock_rims(void)
{
	const int R = CLOCK_RIM, rw = clk.cw + 2 * R, rh = clk.ch + 2 * R, pitch = clk.cw * CLOCK_CELLS;
	free(clk.rim);
	clk.rim = calloc((size_t)rw * rh, CLOCK_CELLS);
	if (!clk.rim) return;
	for (int g = 0; g < CLOCK_CELLS; g++) {
		uint8_t *m = clk.rim + (size_t)g * rw * rh;
		int c0 = g == 10 ? clk.cx0 : 0, c1 = g == 10 ? clk.cx1 : clk.cw - 1;
		for (int y = 0; y < clk.ch; y++)
			for (int x = c0; x <= c1; x++) {
				int v = clk.ink[(size_t)y * pitch + g * clk.cw + x];
				if (!v) continue;
				for (int dy = -R; dy <= R; dy++)
					for (int dx = -R; dx <= R; dx++) {
						uint8_t *d = m + (size_t)(y + R + dy) * rw + x + R + dx;
						if (dx * dx + dy * dy <= R * R + R && *d < v) *d = (uint8_t)v;
					}
			}
	}
	for (size_t i = 0; clock_dots && i < (size_t)rw * rh * CLOCK_CELLS; i++) clk.rim[i] = clk.rim[i] >= 128 ? 255 : 0;
	for (size_t i = 0; clock_dots && i < (size_t)pitch * clk.ch; i++) clk.ink[i] = clk.ink[i] >= 128 ? 255 : 0;
}

/* The digits: the atlas if there is one (again when the file changed), else einkd's own. Sets the area's size. */
static void clock_font_load(int dots)
{
	if (dots != clock_dots) {               /* the other look: ink and rims from the start */
		clock_dots = dots;
		free(clk.ink); clk.ink = NULL; clk.own = 0;
		memset(&clk.mtime, 0, sizeof clk.mtime);
	}
	struct stat st;
	uint8_t *had = clk.ink;
	FILE *f = NULL;
	int w = 0, h = 0, max = 0;
	if (stat(clock_font, &st)) {            /* no atlas (any more): einkd's own digits */
		if (!clk.own) { free(clk.ink); clk.ink = NULL; }
		memset(&clk.mtime, 0, sizeof clk.mtime);
	} else if (st.st_mtim.tv_sec != clk.mtime.tv_sec || st.st_mtim.tv_nsec != clk.mtime.tv_nsec) {
		f = fopen(clock_font, "rb");
		clk.mtime = st.st_mtim;             /* read once per version of the file, good or not */
	}
	if (f) {
		uint8_t *buf = NULL;
		if (fscanf(f, "P5 %d %d %d", &w, &h, &max) == 3 && fgetc(f) != EOF && max == 255 && w % CLOCK_CELLS == 0 &&
		    w >= 8 * CLOCK_CELLS && w <= 300 * CLOCK_CELLS && h >= 16 && h <= 500 && (buf = malloc((size_t)w * h)) &&
		    fread(buf, 1, (size_t)w * h, f) == (size_t)w * h) {
			free(clk.ink);
			clk.ink = buf; clk.cw = w / CLOCK_CELLS; clk.ch = h; clk.own = 0;
		} else {
			fprintf(stderr, "einkd: %s: not a clock atlas (PGM, 11 cells): own digits\n", clock_font);
			free(buf);
			if (!clk.own) { free(clk.ink); clk.ink = NULL; }
		}
		fclose(f);
	}
	if (!clk.ink) clock_own_digits();
	if (!clk.ink) return;
	if (clk.ink == had && clk.rim && !f) return;            /* the same digits as before */
	clk.cx0 = clk.cw; clk.cx1 = -1;
	for (int y = 0; y < clk.ch; y++)
		for (int x = 0; x < clk.cw; x++)
			if (clk.ink[(size_t)y * clk.cw * CLOCK_CELLS + 10 * clk.cw + x] > 64) {
				if (x < clk.cx0) clk.cx0 = x;
				if (x > clk.cx1) clk.cx1 = x;
			}
	if (clk.cx1 < 0) { clk.cx0 = 0; clk.cx1 = clk.cw / 4; }
	int w2 = 4 * clk.cw + (clk.cx1 - clk.cx0 + 1) + 2 * (clk.cw / 6) + 2 * CLOCK_RIM, h2 = clk.ch + 2 * CLOCK_RIM;
	if (w2 != clk.w || h2 != clk.h || !clk.under || !clk.prev || !clk.base) {
		free(clk.under);
		free(clk.base);
		free(clk.prev);
		clk.under = malloc((size_t)w2 * h2);
		clk.base = malloc((size_t)w2 * h2);
		clk.prev = malloc((size_t)w2 * h2);
		clk.w = w2; clk.h = h2;
	}
	clock_rims();
}

static struct rect clock_rect(struct srv *s)
{
	int x0 = (s->lw - clk.w) / 2, y0 = s->lh * 12 / 100;
	return (struct rect){ x0, y0, x0 + clk.w - 1, y0 + clk.h - 1 };
}

/* One glyph over scr: its columns c0..c1 at (x, y); the white rim, then the ink in black. */
static void clock_glyph(struct srv *s, int g, int c0, int c1, int x, int y)
{
	const int R = CLOCK_RIM, rw = clk.cw + 2 * R, pitch = clk.cw * CLOCK_CELLS;
	const uint8_t *rim = clk.rim + (size_t)g * rw * (clk.ch + 2 * R);
	for (int gy = -R; gy < clk.ch + R; gy++) {
		int sy = y + gy;
		if (sy < 0 || sy >= s->lh) continue;
		for (int gx = c0 - R; gx <= c1 + R; gx++) {
			int sx = x + gx - c0, a = rim[(size_t)(gy + R) * rw + gx + R];
			if (!a || sx < 0 || sx >= s->lw) continue;
			uint8_t *d = s->scr + (size_t)sy * s->lw + sx;
			*d = (uint8_t)(*d + (255 - *d) * a / 255);
			if (gy < 0 || gy >= clk.ch || gx < c0 || gx > c1) continue;
			a = clk.ink[(size_t)gy * pitch + g * clk.cw + gx];
			if (a) *d = (uint8_t)(*d * (255 - a) / 255);
		}
	}
}

/* The minute of now as h * 60 + m (local time); *h12 = CLOCK_FORMAT=12 in the time settings */
static int clock_now(int *h12)
{
	time_t t = time(NULL);
	struct tm tm;
	char line[64];
	FILE *ff = clock_fake ? fopen(clock_fake, "r") : NULL;
	if (ff) {
		if (fgets(line, sizeof line, ff)) t = (time_t)atoll(line);
		fclose(ff);
	}
	tzset();
	localtime_r(&t, &tm);
	*h12 = 0;
	FILE *f = fopen(clock_conf, "r");
	while (f && fgets(line, sizeof line, f))
		if (!strncmp(line, "CLOCK_FORMAT=", 13)) *h12 = atoi(line + 13) == 12;
	if (f) fclose(f);
	return tm.tm_hour * 60 + tm.tm_min;
}

/* clk.base from clk.under: with clock_dots the pixels some digit or its rim can cover in black and white dots */
static void clock_base(void)
{
	const int R = CLOCK_RIM, rw = clk.cw + 2 * R, rh = clk.ch + 2 * R, gap = clk.cw / 6;
	const int place[4] = { 0, clk.cw, 2 * clk.cw + 2 * gap + clk.cx1 - clk.cx0 + 1, 3 * clk.cw + 2 * gap + clk.cx1 - clk.cx0 + 1 };
	memcpy(clk.base, clk.under, (size_t)clk.w * clk.h);
	if (!clock_dots) return;
	int16_t *e = calloc((size_t)(clk.w + 2) * 2, sizeof *e);
	uint8_t *can = calloc((size_t)rw, (size_t)rh);
	for (int g = 0; can && g < 10; g++)
		for (size_t i = 0; i < (size_t)rw * rh; i++) can[i] |= clk.rim[(size_t)g * rw * rh + i];
	for (int y = 0; e && can && y < clk.h; y++) {
		int16_t *cur = e + (y & 1) * (clk.w + 2) + 1, *next = e + (~y & 1) * (clk.w + 2) + 1;
		int d = y & 1 ? -1 : 1;                      /* serpentine */
		memset(next - 1, 0, (size_t)(clk.w + 2) * sizeof *next);
		for (int k = 0, x = d > 0 ? 0 : clk.w - 1; k < clk.w; k++, x += d) {
			int v = clk.under[(size_t)y * clk.w + x] + cur[x] / 16, o = v >= 128 ? 255 : 0, q = v - o;
			cur[x + d] = (int16_t)(cur[x + d] + q * 7);
			next[x - d] = (int16_t)(next[x - d] + q * 3);
			next[x] = (int16_t)(next[x] + q * 5);
			next[x + d] = (int16_t)(next[x + d] + q);
			for (int p = 0; p < 4; p++)
				if (y < rh && x >= place[p] && x < place[p] + rw && can[(size_t)y * rw + x - place[p]])
					clk.base[(size_t)y * clk.w + x] = (uint8_t)o;
		}
	}
	free(e);
	free(can);
}

/* The time of now over the sleep screen in scr. The first time the screen below is kept (clk.under); later
 * the digits before are taken away with it. Returns the area (empty: no digits, nothing drawn). */
static struct rect clock_draw(struct srv *s)
{
	if (!s->clock_shown) clock_font_load(clock_dots_env >= 0 ? clock_dots_env : s->sleep_dots);
	if (!clk.ink || !clk.under || !clk.base || !clk.prev || !clk.rim || clk.w > s->lw || clk.h > s->lh) return EMPTY;
	struct rect r = clock_rect(s);
	int h12, min = clock_now(&h12), h = min / 60, m = min % 60;
	for (int y = 0; y < clk.h; y++) {
		const uint8_t *scr = s->scr + (size_t)(r.y0 + y) * s->lw + r.x0;
		memcpy(clk.prev + (size_t)y * clk.w, scr, (size_t)clk.w);
		if (!s->clock_shown) memcpy(clk.under + (size_t)y * clk.w, scr, (size_t)clk.w);
	}
	if (!s->clock_shown) clock_base();
	for (int y = 0; y < clk.h; y++)
		memcpy(s->scr + (size_t)(r.y0 + y) * s->lw + r.x0, clk.base + (size_t)y * clk.w, (size_t)clk.w);
	if (h12) h = h % 12 ? h % 12 : 12;
	int x = r.x0 + CLOCK_RIM, y = r.y0 + CLOCK_RIM;
	if (h >= 10 || !h12) clock_glyph(s, h / 10, 0, clk.cw - 1, x, y);     /* 12 h: no leading zero */
	x += clk.cw;
	clock_glyph(s, h % 10, 0, clk.cw - 1, x, y);
	x += clk.cw + clk.cw / 6;
	clock_glyph(s, 10, clk.cx0, clk.cx1, x, y);
	x += clk.cx1 - clk.cx0 + 1 + clk.cw / 6;
	clock_glyph(s, m / 10, 0, clk.cw - 1, x, y);
	x += clk.cw;
	clock_glyph(s, m % 10, 0, clk.cw - 1, x, y);
	s->clock_shown = 1;
	s->clock_min = min;
	return r;
}

/* What the last clock_draw changed: the box of the changed pixels (r = its area; empty: nothing); *bw = all of them
 * are black or white now */
static struct rect clock_changed(struct srv *s, struct rect r, int *bw)
{
	struct rect c = EMPTY;
	*bw = 1;
	for (int y = 0; y < clk.h; y++) {
		const uint8_t *scr = s->scr + (size_t)(r.y0 + y) * s->lw + r.x0, *p = clk.prev + (size_t)y * clk.w;
		if (!memcmp(scr, p, (size_t)clk.w)) continue;
		for (int x = 0; x < clk.w; x++) {
			if (scr[x] == p[x]) continue;
			if (scr[x] != 0 && scr[x] != 255) *bw = 0;
			c = rect_union(c, (struct rect){ r.x0 + x, r.y0 + y, r.x0 + x, r.y0 + y });
		}
	}
	return c;
}

/* Take the clock out of scr: what the visible surfaces show there (wake: einkd's own sleep screen is composed
 * anew anyway), or with under the sleep screen kept below it (clock off during the sleep). Returns its area. */
static struct rect clock_erase(struct srv *s, int under)
{
	if (!s->clock_shown) return EMPTY;
	struct rect r = clock_rect(s);
	s->clock_shown = 0;
	if (under) {
		for (int y = 0; y < clk.h; y++)
			memcpy(s->scr + (size_t)(r.y0 + y) * s->lw + r.x0, clk.under + (size_t)y * clk.w, (size_t)clk.w);
		return r;
	}
	fb_fill(s, r.x0, r.y0, r.x1, r.y1, 0xff);
	int order[2] = { bar_visible(s) ? s->bar : -1, focused(s) };
	for (int k = 0; k < 2; k++)
		if (order[k] >= 0) blit(s, &s->cl[order[k]], screen_to_surf(s, &s->cl[order[k]], r));
	return r;
}

static void sleep_own_screen(struct srv *s)
{
	int w = s->lw, h = s->lh, R = sleep_blur_radius[s->sleep_blur];
	for (int k = 0; k < SLEEP_BLUR_RUNS && R > 0; k++) {
		sleep_box(sleep_tmp, s->scr, w, h, 1, w, R);
		sleep_box(s->scr, sleep_tmp, h, w, w, 1, R);
	}
	for (size_t i = 0; i < (size_t)w * h; i++) s->scr[i] = (uint8_t)(255 - (255 - s->scr[i]) * SLEEP_FADE / 100);
	if (sleep_pic.ga && sleep_pic.w + 2 * SLEEP_PIC_MARGIN <= w && sleep_pic.h + 2 * SLEEP_PIC_MARGIN <= h) {
		int x0 = w - SLEEP_PIC_MARGIN - sleep_pic.w, y0 = h - SLEEP_PIC_MARGIN - sleep_pic.h;
		for (int y = 0; y < sleep_pic.h; y++) {
			const uint8_t *p = sleep_pic.ga + (size_t)y * sleep_pic.w * 2;
			uint8_t *d = s->scr + (size_t)(y0 + y) * w + x0;
			for (int x = 0; x < sleep_pic.w; x++, p += 2) d[x] = (uint8_t)((p[0] * p[1] + d[x] * (255 - p[1]) + 127) / 255);
		}
	}
	s->sleep_draw = lscreen(s);
	s->sleep_own = 1;
}

/* End of a sleep (or of its preparation): einkd's own sleep screen is replaced by the composed screen, an app's
 * held updates are sent. Returns 1 when a full update of the screen follows from here. */
static int sleep_wake(struct srv *s, long long now)
{
	/* the clock goes first: the comparisons below and the next sleep's see the screen without it. Nobody
	 * repaints its box when the app drew no sleep screen (Qt apps do nothing on RESUMED): it is sent with what
	 * was held (not for wake=page and einkd's own screen: the whole screen follows) */
	struct rect ck = clock_erase(s, 0);
	if (!rect_empty(ck) && !s->sleep_own) {
		if (rect_empty(s->sleep_held)) s->sleep_held_mode = EINKD_GC16;
		s->sleep_held = rect_union(s->sleep_held, ck);
	}
	s->clock_want = 0;
	if (s->sleep_own && s->sleep_frosted && s->sleep_page && s->sleep_app) {   /* wake=page, as without the frost */
		s->sleep_own = s->sleep_frosted = 0;
		memcpy(s->scr, sleep_before, (size_t)s->lw * s->lh);
		s->sleep_held = s->sleep_draw = EMPTY;
		srv_request(s, EINKD_HD, lscreen(s), now);
		return 0;
	}
	s->sleep_frosted = 0;
	if (!s->sleep_own) {
		if (s->sleep_page && s->sleep_app && sleep_app_drew(s)) {
			/* wake=page: the screen from before the sleep goes back on the panel now, as a page turn is
			 * drawn (no flash); the app's own redraw follows when it has woken up (about 1 s later) */
			memcpy(s->scr, sleep_before, (size_t)s->lw * s->lh);
			s->sleep_held = s->sleep_draw = EMPTY;
			srv_request(s, EINKD_HD, lscreen(s), now);
			return 0;
		}
		sleep_resume(s, now);
		return 0;
	}
	s->sleep_own = 0;
	s->sleep_held = s->sleep_draw = EMPTY;
	compose_all(s, now);
	return 1;
}

/* Recompose one screen rect from the visible surfaces (overlay open/close). */
static void compose_rect(struct srv *s, struct rect r, int mode, long long now)
{
	r = rect_clip(r, lscreen(s));
	if (rect_empty(r)) return;
	for (int y = r.y0; y <= r.y1; y++) memset(s->scr + (size_t)y * s->lw + r.x0, 0xff, (size_t)(r.x1 - r.x0 + 1));
	int order[3] = { bar_visible(s) ? s->bar : -1, focused(s), s->ovl_open ? s->ovl : -1 };
	for (int k = 0; k < 3; k++) {
		if (order[k] < 0) continue;
		struct client *c = &s->cl[order[k]];
		blit(s, c, screen_to_surf(s, c, r));
	}
	if (s->fb_open) fb_draw(s);
	srv_request(s, mode, r, now);
}

static struct rect ovl_rect(struct srv *s)
{
	struct client *o = &s->cl[s->ovl];
	return (struct rect){ 0, o->y, o->w - 1, o->y + o->h - 1 };
}

/* ---- per-app refresh profiles ---- */

static int prof_find(struct srv *s, const char *name)
{
	for (int k = 0; k < s->nsaved; k++)
		if (!strcmp(s->saved[k].name, name)) return k;
	return -1;
}

static int prof_add(struct srv *s, const char *name)
{
	int k = prof_find(s, name);
	if (k >= 0 || s->nsaved >= PROF_TABLE) return k;
	k = s->nsaved++;
	memset(&s->saved[k], 0, sizeof s->saved[k]);
	snprintf(s->saved[k].name, sizeof s->saved[0].name, "%s", name);
	s->saved[k].prof = -1;
	s->saved[k].custom = PRESETS[EINKD_PROF_CUSTOM];
	return k;
}

/* CTL_SLEEP_SCREEN options: "screen=dim|keep blur=0..4 wake=app|page clock=off|charging|always cover=keep|frost
 * digits=fine|dots" (any subset). 0 = all taken, -1 = a bad word (nothing changed). */
static int sleep_opts_set(struct srv *s, const char *text)
{
	int dim = s->sleep_dim, blur = s->sleep_blur, page = s->sleep_page, ck = s->sleep_clock, frost = s->sleep_frost;
	int dots = s->sleep_dots;
	char buf[128], *save = NULL;
	snprintf(buf, sizeof buf, "%s", text);
	for (char *w = strtok_r(buf, " \t\n", &save); w; w = strtok_r(NULL, " \t\n", &save)) {
		if (!strcmp(w, "screen=dim")) dim = 1;
		else if (!strcmp(w, "screen=keep")) dim = 0;
		else if (!strcmp(w, "wake=app")) page = 0;
		else if (!strcmp(w, "wake=page")) page = 1;
		else if (!strcmp(w, "cover=keep")) frost = 0;
		else if (!strcmp(w, "cover=frost")) frost = 1;
		else if (!strcmp(w, "digits=fine")) dots = 0;
		else if (!strcmp(w, "digits=dots")) dots = 1;
		else if (!strcmp(w, "clock=off")) ck = 0;
		else if (!strcmp(w, "clock=charging")) ck = 1;
		else if (!strcmp(w, "clock=always")) ck = 2;
		else if (!strncmp(w, "blur=", 5) && w[5] >= '0' && w[5] <= '4' && !w[6]) blur = w[5] - '0';
		else return -1;
	}
	s->sleep_dim = dim; s->sleep_blur = blur; s->sleep_page = page; s->sleep_clock = ck; s->sleep_frost = frost;
	s->sleep_dots = dots;
	return 0;
}

static void sleep_opts_text(const struct srv *s, char *out, size_t n)
{
	static const char *const ck[3] = { "off", "charging", "always" };
	snprintf(out, n, "screen=%s blur=%d wake=%s clock=%s cover=%s digits=%s", s->sleep_dim ? "dim" : "keep", s->sleep_blur,
		 s->sleep_page ? "page" : "app", ck[s->sleep_clock], s->sleep_frost ? "frost" : "keep",
		 s->sleep_dots ? "dots" : "fine");
}

/* State file: "NAME<TAB>PRESET[<TAB>custom policy]" per app (PRESET "-" = none). Without it, the
 * file "profiles" next to it (format until 2026-12-07: "PROFILE<TAB>NAME") is read. */
static void prof_load(struct srv *s)
{
	char line[512], old[300];
	int legacy = 0;
	FILE *f = fopen(s->state_path, "r");
	if (!f) {
		snprintf(old, sizeof old, "%s", s->state_path);
		char *sl = strrchr(old, '/');
		snprintf(sl ? sl + 1 : old, sizeof old - (size_t)(sl ? sl + 1 - old : 0), "profiles");
		if (strcmp(old, s->state_path) && (f = fopen(old, "r"))) legacy = 1;
	}
	if (!f) return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		if (line[0] == '#') continue;
		char *a = strchr(line, '\t');
		if (!a) continue;
		*a++ = 0;
		char *name = legacy ? a : line, *pr = legacy ? line : a, *cust = legacy ? NULL : strchr(a, '\t');
		if (cust) *cust++ = 0;
		int p = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, pr);
		if (!name[0]) continue;
		if (!legacy && !strcmp(name, "!sleep")) {      /* sleep-screen mode (CTL_SLEEP_MODE) */
			int m = einkd_lookup(sleep_mode_names, 4, pr);
			if (m >= 0) { s->p.sleep_mode = m; s->sleep_stored = 1; }
			continue;
		}
		if (!legacy && !strcmp(name, "!sleepscreen")) {   /* sleep-screen options (CTL_SLEEP_SCREEN) */
			if (!sleep_opts_set(s, pr)) s->sleep_opt_stored = 1;
			continue;
		}
		if (!legacy && !strcmp(name, "!keyboard")) {   /* external keyboard's layout (CTL_KEYBOARD) */
			int l = layout_find(pr);
			if (l >= 0) { s->kbd_layout = l; s->kbd_stored = 1; }
			continue;
		}
		if (!legacy && !strcmp(name, "!rotation")) {   /* system rotation (CTL_ROTATE) */
			int r = atoi(pr);
			if (r >= 0 && r <= 3) s->rot_saved = r;
			continue;
		}
		if (!legacy && !strcmp(name, "*")) {      /* default for apps without their own */
			if (p >= 0 && p < EINKD_NPRESETS) { s->def_profile = p; s->def_stored = 1; }
			continue;
		}
		int k = prof_add(s, name);
		if (k < 0) break;
		s->saved[k].prof = p;
		int dummy;
		char err[80];
		if (cust && *cust) {
			struct policy c = PRESETS[EINKD_PROF_CUSTOM];
			if (policy_parse(&c, cust, &dummy, err, sizeof err) >= 0) {
				s->saved[k].custom = c;
				s->saved[k].has_custom = 1;
			} else {
				fprintf(stderr, "einkd: %s: custom policy ignored: %s\n", name, err);
			}
		}
		if (s->saved[k].prof < 0 && !s->saved[k].has_custom) s->saved[k] = s->saved[--s->nsaved];
	}
	fclose(f);
}

static void prof_write(struct srv *s)
{
	char tmp[300], dir[256], pol[256];
	snprintf(dir, sizeof dir, "%s", s->state_path);
	char *sl = strrchr(dir, '/');
	if (sl && sl != dir) { *sl = 0; mkdir(dir, 0755); }
	snprintf(tmp, sizeof tmp, "%s.tmp", s->state_path);
	FILE *f = fopen(tmp, "w");
	if (!f) { fprintf(stderr, "einkd: %s: %s\n", tmp, strerror(errno)); return; }
	fprintf(f, "# einkd: display policy per app (name<TAB>preset<TAB>custom values; docs/eink-center.md)\n");
	if (s->def_stored) fprintf(f, "*\t%s\n", einkd_profile_names[s->def_profile]);   /* default for other apps */
	if (s->rot) fprintf(f, "!rotation\t%d\n", s->rot);
	if (s->kbd_stored) fprintf(f, "!keyboard\t%s\n", LAYOUTS[s->kbd_layout].name);
	if (s->sleep_stored) fprintf(f, "!sleep\t%s\n", sleep_mode_names[s->p.sleep_mode]);
	if (s->sleep_opt_stored) {
		char o[64];
		sleep_opts_text(s, o, sizeof o);
		fprintf(f, "!sleepscreen\t%s\n", o);
	}
	for (int j = 0; j < s->nsaved; j++) {
		const char *pr = s->saved[j].prof >= 0 ? einkd_profile_names[s->saved[j].prof] : "-";
		if (s->saved[j].has_custom) {
			policy_format(&s->saved[j].custom, pol, sizeof pol);
			fprintf(f, "%s\t%s\t%s\n", s->saved[j].name, pr, pol);
		} else {
			fprintf(f, "%s\t%s\n", s->saved[j].name, pr);
		}
	}
	if (fclose(f) == 0) rename(tmp, s->state_path);
}

/* Stored preset of an app (-1 = none). */
static void prof_store(struct srv *s, const char *name, int prof)
{
	int k = prof >= 0 ? prof_add(s, name) : prof_find(s, name);
	if (k < 0) return;
	s->saved[k].prof = prof;
	if (prof < 0 && !s->saved[k].has_custom) s->saved[k] = s->saved[--s->nsaved];
	prof_write(s);
}

/* The app's Custom values: stored, else the Custom preset. */
static struct policy custom_of(struct srv *s, const char *name)
{
	int k = prof_find(s, name);
	return k >= 0 && s->saved[k].has_custom ? s->saved[k].custom : PRESETS[EINKD_PROF_CUSTOM];
}

static int eff_profile(struct srv *s, int i)
{
	if (i < 0) return s->def_profile;
	struct client *c = &s->cl[i];
	return c->prof_cur >= 0 ? c->prof_cur : c->prof_saved >= 0 ? c->prof_saved : s->def_profile;
}

/* Policy of client i (-1 = none): its preset's, or its Custom values. */
static struct policy eff_policy(struct srv *s, int i, int *prof)
{
	*prof = eff_profile(s, i);
	if (*prof != EINKD_PROF_CUSTOM) return PRESETS[*prof];
	return i >= 0 ? custom_of(s, s->cl[i].name) : PRESETS[EINKD_PROF_CUSTOM];
}

/* Make the panel policy the focused app's; returns 1 if it changed. */
/* A driver debugfs switch (0/1), written only on a change (*cur: last written, -1 = unknown):
 * anti_flicker (dithering of the 1-bit updates DU/A2, as Bigme's hwcomposer writes it) and clean_a2
 * (the driver's auto clean of DU/A2 updates, as Bigme's nativeSetAutoCleanEnable writes it). */
static void dbg_switch(const char *path, int *cur, int on)
{
	on = !!on;
	if (!path || on == *cur) return;
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0 || write(fd, on ? "1\n" : "0\n", 2) != 2)
		fprintf(stderr, "einkd: %s: %s\n", path, strerror(errno));
	else *cur = on;
	if (fd >= 0) close(fd);
}

/* the same switches for the KMS backend's "eink stock" requests (no debugfs there) */
static int kms_af, kms_ca;
static void af_write(struct srv *s, int on) { kms_af = !!on; dbg_switch(s->af_path, &s->af_cur, on); }
static void ca_write(struct srv *s, int on) { kms_ca = !!on; dbg_switch(s->ca_path, &s->ca_cur, on); }

static int profile_apply(struct srv *s, long long now)
{
	int p;
	struct policy pol = eff_policy(s, focused(s), &p);
	if (p == s->p.profile && !memcmp(&pol, &s->p.pol, sizeof pol)) return 0;
	flush_pending(&s->p, now);
	state_profile(&s->p, p, &pol);
	s->lut_on = policy_lut(&pol, s->lut);
	s->sharpen = pol.text_enhance;
	af_write(s, pol.anti_flicker);
	ca_write(s, pol.auto_clean);
	if (p == EINKD_PROF_CUSTOM) {
		char t[256];
		policy_format(&pol, t, sizeof t);
		fprintf(stderr, "einkd: profile custom %s\n", t);
	} else {
		fprintf(stderr, "einkd: profile %s\n", einkd_profile_names[p]);
	}
	return 1;
}

/* Tell the status bar when a full-screen app hides it or it shows again. */
static void bar_update(struct srv *s)
{
	int v = bar_visible(s);
	if (s->bar >= 0 && v != s->bar_shown) send_simple(&s->cl[s->bar], v ? EINKD_VISIBLE : EINKD_HIDDEN);
	s->bar_shown = s->bar >= 0 && v;
}

/* Tell the status bar and the overlay which app is in front and its profile. */
#define TO_BAR 1
#define TO_OVL 2
static void focus_info(struct srv *s, int to)
{
	struct einkd_focus m;
	memset(&m, 0, sizeof m);
	einkd_hdr_init(&m.h, EINKD_FOCUS, sizeof m);
	int f = focused(s);
	if (f >= 0) {
		m.surface = s->cl[f].id;
		m.role = (uint16_t)s->cl[f].role;
		m.flags = (uint16_t)s->cl[f].flags;
		memcpy(m.name, s->cl[f].name, sizeof m.name);
	}
	m.profile = (uint16_t)eff_profile(s, f);
	if ((to & TO_BAR) && s->bar >= 0) send_msg(&s->cl[s->bar], &m, sizeof m);
	if ((to & TO_OVL) && s->ovl >= 0) send_msg(&s->cl[s->ovl], &m, sizeof m);
}

static void bar_focus(struct srv *s) { focus_info(s, TO_BAR | TO_OVL); }

static void ovl_close(struct srv *s, long long now, int recompose)
{
	if (s->ovl < 0 || !s->ovl_open) return;
	s->ovl_open = 0;
	send_simple(&s->cl[s->ovl], EINKD_HIDDEN);
	if (recompose) compose_rect(s, ovl_rect(s), EINKD_GC16, now);
}

/* A profile request (user or app): apply it; if the mode changed, close the overlay and refresh the
 * whole screen at once: GC16 (always visible, clears the old mode's ghosting), then the content in
 * the new mode, which is not cleaned again (DU/A2 leave an unchanged image as it is, so the GC16 is
 * what shows the switch; HD/REGAL redraw their own grays). */
/* keep: the request came from the overlay's settings, which stay open (redrawn with the screen). The
 * screen is only refreshed when the waveform changes (other values show in later updates). */
static void profile_switch(struct srv *s, long long now, int keep)
{
	int old_mode = s->p.pol.mode, old_on = s->lut_on, old_sh = s->sharpen, old_af = s->p.pol.anti_flicker;
	uint8_t old_lut[256];
	memcpy(old_lut, s->lut, sizeof old_lut);
	if (!profile_apply(s, now)) {
		bar_focus(s);
		return;
	}
	if (s->p.pol.mode == old_mode && (s->lut_on != old_on || (s->lut_on && memcmp(old_lut, s->lut, sizeof old_lut)) ||
					  s->sharpen != old_sh || s->p.pol.anti_flicker != old_af)) {
		/* only the image settings changed: the screen again in the app's mode, the overlay stays */
		compose_rect(s, lscreen(s), s->p.pol.mode, now);
		flush_pending(&s->p, now);
		if (!s->p.hold) s->p.dirty = EMPTY;
		s->p.since_clean = s->p.clean_due = 0;
	} else if (s->p.pol.mode != old_mode) {
		if (!keep) ovl_close(s, now, 0);
		compose_rect(s, lscreen(s), EINKD_GC16, now);              /* HD/REGAL: + the new mode */
		if (!gray_content(&s->p)) srv_request(s, s->p.pol.mode, lscreen(s), now);
		flush_pending(&s->p, now);
		if (!s->p.hold) s->p.dirty = EMPTY;
		s->p.since_clean = s->p.clean_due = 0;   /* the switch's redraw is not an app update */
	}
	bar_focus(s);
}

static void ovl_open(struct srv *s, long long now)
{
	if (s->ovl < 0 || s->ovl_open || s->asleep || s->sleep_phase != SLEEP_NONE) return;
	struct client *o = &s->cl[s->ovl];
	o->y = bar_visible(s) ? s->bar_h : 0;
	focus_info(s, TO_OVL);
	s->ovl_open = 1;
	send_simple(o, EINKD_VISIBLE);
	/* GC16: the app's mode (HD/REGAL/DU) over the page below left the page visible in the overlay's
	 * black areas (panel 2026-12-07) */
	compose_rect(s, ovl_rect(s), EINKD_GC16, now);
}

static const char *env_or(const char *name, const char *def);
static void spawn(const char *cmd);

static void fb_show(struct srv *s, long long now)
{
	s->pw_wait = 0;
	if (s->fb_open || s->asleep || s->sleep_phase != SLEEP_NONE) return;
	fprintf(stderr, "einkd: power menu: %s, showing einkd's own\n", s->ovl < 0 ? "no overlay client" : "overlay did not answer");
	ovl_close(s, now, 0);
	s->fb_open = 1;
	fb_draw(s);
	srv_request(s, EINKD_GC16, fb_box(s), now);
}

static void fb_close(struct srv *s, long long now)
{
	if (!s->fb_open) return;
	s->fb_open = 0;
	compose_rect(s, fb_box(s), EINKD_GC16, now);
}

/* a tap released at screen (x, y) while the menu is open (touch-down position) */
static void fb_tap(struct srv *s, int x, int y, long long now)
{
	x -= FB_DX(s);
	y -= FB_DY(s);
	if (y < FB_Y0 || y > FB_Y1) { fb_close(s, now); return; }       /* outside: close */
	int b = -1;
	for (int k = 0; k < 3; k++)
		if (x >= FB_BTN_X0 && x <= FB_BTN_X1 && y >= fb_btn_y[k] && y < fb_btn_y[k] + FB_BTN_H) b = k;
	if (b < 0) return;
	fb_close(s, now);
	if (b == 2) return;
	char cmd[300];
	snprintf(cmd, sizeof cmd, "%s %s", env_or("EINKD_POWER_CMD", "/usr/local/sbin/b6-power"),
		 b == 0 ? "shutdown" : "reboot");
	fprintf(stderr, "einkd: power menu: %s\n", cmd);
	spawn(cmd);                       /* its message screen comes as an app */
}

static void focus_changed(struct srv *s, int old, long long now)
{
	int f = focused(s);
	if (f == old) return;
	if (old >= 0 && s->cl[old].fd >= 0) send_simple(&s->cl[old], EINKD_HIDDEN);
	if (f >= 0) send_simple(&s->cl[f], EINKD_VISIBLE);
	ovl_close(s, now, 0);                   /* compose_all below covers it */
	bar_update(s);
	profile_apply(s, now);
	bar_focus(s);
	s->owner = -1;                          /* a touch in progress ends with the old app */
	compose_all(s, now);
}

static void raise_client(struct srv *s, int i, long long now)
{
	int old = focused(s), k;
	for (k = 0; k < s->nstack && s->stack[k] != i; k++) ;
	if (k == s->nstack) return;
	memmove(&s->stack[k], &s->stack[k + 1], (size_t)(s->nstack - k - 1) * sizeof s->stack[0]);
	s->stack[s->nstack - 1] = i;
	focus_changed(s, old, now);
}

static int find_role(struct srv *s, int role)
{
	for (int i = 0; i < MAXCL; i++)
		if (s->cl[i].fd >= 0 && s->cl[i].hello && s->cl[i].role == role) return i;
	return -1;
}

/* Home: launcher to the front. Returns 0 if there is no launcher. */
static int go_home(struct srv *s, long long now)
{
	int l = find_role(s, EINKD_ROLE_LAUNCHER);
	if (l < 0) return 0;
	raise_client(s, l, now);
	return 1;
}

static int key_valid(const char *a)
{
	for (int i = 0; key_simple[i]; i++)
		if (!strcmp(a, key_simple[i])) return 1;
	if ((!strncmp(a, "app:", 4) || !strncmp(a, "ko:", 3)) && a[a[0] == 'a' ? 4 : 3]) {
		for (const char *c = a; *c; c++)
			if ((unsigned char)*c < ' ') return 0;
		return strlen(a) < 64;
	}
	return 0;
}

/* "N=ACTION" lines; returns 0, or -1 for a bad line (nothing changed then). */
static int keys_parse(struct srv *s, const char *text, int strict)
{
	char k[NKEYS][64];
	memcpy(k, s->keys, sizeof k);
	const char *l = text;
	while (l && *l) {
		const char *e = strchr(l, '\n');
		size_t n = e ? (size_t)(e - l) : strlen(l);
		char line[96];
		if (n >= sizeof line) { if (strict) return -1; goto next; }
		memcpy(line, l, n);
		line[n] = 0;
		while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
		if (!line[0] || line[0] == '#') goto next;
		if (line[0] >= '1' && line[0] < '1' + NKEYS && line[1] == '=' && key_valid(line + 2))
			snprintf(k[line[0] - '1'], sizeof k[0], "%.63s", line + 2);
		else if (strict) return -1;
		else fprintf(stderr, "einkd: keys: ignored \"%s\"\n", line);
	next:
		l = e ? e + 1 : NULL;
	}
	memcpy(s->keys, k, sizeof k);
	return 0;
}

static void keys_load(struct srv *s)
{
	for (int i = 0; i < NKEYS; i++) snprintf(s->keys[i], sizeof s->keys[i], "%s", key_defaults[i]);
	FILE *f = s->keys_path ? fopen(s->keys_path, "r") : NULL;
	if (!f) return;
	char buf[2048];
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	keys_parse(s, buf, 0);
}

static void keys_save(struct srv *s)
{
	if (!s->keys_path) return;
	char tmp[PATH_MAX];
	snprintf(tmp, sizeof tmp, "%s.tmp", s->keys_path);
	FILE *f = fopen(tmp, "w");
	if (!f) { fprintf(stderr, "einkd: %s: %s\n", tmp, strerror(errno)); return; }
	fprintf(f, "# Soft keys below the screen, left to right (written by einkd; docs/user-environment.md).\n"
		   "# Actions: none menu home back overlay refresh sleep light next prev app:NAME ko:ACTION\n");
	for (int i = 0; i < NKEYS; i++) fprintf(f, "%d=%s\n", i + 1, s->keys[i]);
	if (fclose(f) == 0) rename(tmp, s->keys_path);
}

static void keys_format(struct srv *s, char *out, size_t n)
{
	size_t o = 0;
	out[0] = 0;
	for (int i = 0; i < NKEYS && o < n; i++) {
		int w = snprintf(out + o, n - o, "%d=%s\n", i + 1, s->keys[i]);
		if (w < 0) break;
		o += (size_t)w;
	}
}

/* Runs cmd detached (/bin/sh -c; second fork, so no zombie stays). */
static void spawn(const char *cmd)
{
	pid_t p = fork();
	if (p < 0) { fprintf(stderr, "einkd: fork: %s\n", strerror(errno)); return; }
	if (p == 0) {
		setsid();
		if (fork() != 0) _exit(0);
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); }
		for (int fd = 3; fd < 1024; fd++) close(fd);
		signal(SIGPIPE, SIG_DFL);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);   /* the main loop blocks TERM/INT/USR1 outside ppoll */
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	waitpid(p, NULL, 0);
}

static const char *env_or(const char *name, const char *def)
{
	const char *v = getenv(name);
	return v && *v ? v : def;
}

/* LAUNCH name to the launcher (start or focus that app); 0 if there is no launcher. */
static int launch(struct srv *s, const char *name)
{
	int l = find_role(s, EINKD_ROLE_LAUNCHER);
	if (l < 0) return 0;
	struct einkd_launch m;
	memset(&m, 0, sizeof m);
	einkd_hdr_init(&m.h, EINKD_LAUNCH, sizeof m);
	snprintf(m.app, sizeof m.app, "%.47s", name);
	send_msg(&s->cl[l], &m, sizeof m);
	return 1;
}

/* A press of soft key i with a system action: done here. Returns 0 if the key goes to the app. */
static int key_system(struct srv *s, int i, long long now)
{
	const char *a = s->keys[i];
	if (s->p.verbose) fprintf(stderr, "einkd: soft key %d: %s\n", i + 1, a);
	if (!strcmp(a, "none")) return 1;
	if (!strcmp(a, "home")) return go_home(s, now);   /* no launcher: Home to the app */
	if (!strcmp(a, "overlay")) {
		if (s->ovl < 0) return 1;
		if (s->ovl_open) ovl_close(s, now, 1); else ovl_open(s, now);
		return 1;
	}
	if (!strcmp(a, "refresh")) { panel_clean(&s->p, now); return 1; }
	if (!strcmp(a, "sleep")) { spawn(env_or("EINKD_SLEEP_CMD", "/usr/local/sbin/b6-power-key")); return 1; }
	if (!strcmp(a, "light")) { spawn(env_or("EINKD_LIGHT_CMD", "/usr/local/bin/b6light toggle")); return 1; }
	if (!strncmp(a, "app:", 4)) { launch(s, a + 4); return 1; }
	return 0;
}

/* Key code soft key i sends to the app for a forwarded action (0: none). */
static int key_code(struct srv *s, int i)
{
	const char *a = s->keys[i];
	if (!strcmp(a, "menu")) return KEY_MENU;
	if (!strcmp(a, "back")) return KEY_BACK;
	if (!strcmp(a, "home")) return KEY_HOME;
	if (!strcmp(a, "next")) return KEY_PAGEDOWN;
	if (!strcmp(a, "prev")) return KEY_PAGEUP;
	if (!strncmp(a, "ko:", 3)) return KEY_KO_BASE + i;
	return 0;
}

static int kbd_connected(struct srv *s);

static void ctl_reply(struct client *c, int status, const char *text)
{
	struct einkd_ctl_reply r;
	memset(&r, 0, sizeof r);
	einkd_hdr_init(&r.h, EINKD_CTL_REPLY, sizeof r);
	r.status = status;
	if (text) snprintf(r.text, sizeof r.text, "%s", text);
	send_msg(c, &r, sizeof r);
}

static void sleep_finish(struct srv *s, int status)
{
	if (s->sleep_ctl >= 0 && s->cl[s->sleep_ctl].fd >= 0)
		ctl_reply(&s->cl[s->sleep_ctl], status, status ? "sleep cancelled" : "ready for sleep");
	s->sleep_ctl = -1;
	s->sleep_phase = SLEEP_NONE;
	if (status) s->p.sleeping = 0;
}

static void sleep_settle(struct srv *s, long long now)
{
	s->p.noclean = 1;
	/* einkd's own sleep screen only when the app in front draws none for this sleep ("Leave screen as is" in
	 * KOReader: the owner 2026-12-21). It drew one when the screen differs from the one at CTL_SLEEP, or when it
	 * sent damage while it prepared (the same picture again). And it still shows one when the screen is the last
	 * sleep screen it drew: after presses back to back KOReader's cover from the sleep before was still up, it
	 * drew nothing, and einkd blurred and faded the cover (2026-12-21). */
	int f = focused(s), drew = sleep_app_drew(s);
	size_t all = (size_t)s->lw * s->lh;
	int still = s->sleep_app && f >= 0 && sleep_last_id && sleep_last_id == s->cl[f].id && !memcmp(s->scr, sleep_last, all);
	if (drew && s->sleep_app && f >= 0) {
		memcpy(sleep_last, s->scr, all);
		sleep_last_id = s->cl[f].id;
	}
	int app_screen = drew || s->sleep_app_dmg || still;
	s->sleep_frosted = 0;
	if (s->sleep_dim && !s->fb_open && !app_screen) sleep_own_screen(s);
	else if (s->sleep_frost && !s->fb_open && app_screen) {   /* cover=frost: the app's picture, frosted (the owner 2026-12-22) */
		sleep_own_screen(s);
		s->sleep_frosted = 1;
	}
	if (s->clock_want && !s->fb_open) {     /* the clock: part of the sleep screen's one update */
		s->clock_shown = 0;
		s->clock_ticks = 0;
		s->sleep_draw = rect_union(s->sleep_draw, clock_draw(s));
	}
	if (!rect_empty(s->sleep_draw)) {       /* the app's sleep screen (or einkd's own): its final image, one update */
		struct rect d = s->sleep_draw;
		s->sleep_draw = EMPTY;
		panel_request(&s->p, EINKD_GC16, srv_panel_rect(s, d), now);
	}
	flush_pending(&s->p, now);
	s->sleep_phase = SLEEP_SETTLE;
	long long t = s->p.last_flush + sleep_settle_ms;
	s->sleep_deadline = t > now ? t : now;
	if (s->p.verbose)
		fprintf(stderr, "einkd: sleep settle at %lld, last flush %lld, off at %lld\n", now, s->p.last_flush,
			s->sleep_deadline);
}

static void remove_client(struct srv *s, int i, long long now)
{
	struct client *c = &s->cl[i];
	if (c->fd < 0) return;
	if (c->hello && c->role != EINKD_ROLE_CONTROL)
		fprintf(stderr, "einkd: client %u (%s) gone\n", c->id, c->name);
	close(c->fd);
	c->fd = -1;
	if (s->await == i) s->await = -1;
	if (s->owner == i) s->owner = -1;
	if (s->clock_ctl == i) s->clock_ctl = -1;
	if (s->sleep_ctl == i) {                /* the requester is gone: no sleep, what was held goes out */
		s->sleep_ctl = -1; s->sleep_phase = SLEEP_NONE; s->p.noclean = 0; s->p.sleeping = 0;
		sleep_wake(s, now);
	}
	else if (s->sleep_phase == SLEEP_WAIT_APP && i == focused(s)) sleep_settle(s, now);
	if (s->ovl == i) {
		int was_open = s->ovl_open;
		struct rect r = ovl_rect(s);
		s->ovl_open = 0;
		s->ovl = -1;
		if (was_open) compose_rect(s, r, EINKD_GC16, now);
	}
	int was_bar_visible = bar_visible(s);
	if (s->bar == i) {
		s->bar = -1;
		s->bar_shown = 0;
		if (was_bar_visible) compose_all(s, now);
	}
	int old = focused(s);
	for (int k = 0; k < s->nstack; k++)
		if (s->stack[k] == i) {
			memmove(&s->stack[k], &s->stack[k + 1], (size_t)(s->nstack - k - 1) * sizeof s->stack[0]);
			s->nstack--;
			focus_changed(s, old == i ? -2 : old, now);
			break;
		}
	if (c->mem) munmap(c->mem, c->len);
	if (c->shm[0]) unlink(c->shm);
	memset(c, 0, sizeof *c);
	c->fd = -1;
}

/* Overlay surface height: einkd -o, at most the screen below the status bar (landscape: less) */
static int ovl_max(struct srv *s) { return s->ovl_h < s->lh - s->bar_h ? s->ovl_h : s->lh - s->bar_h; }

static int make_surface(struct srv *s, struct client *c)
{
	if (c->role == EINKD_ROLE_STATUSBAR) {
		c->x = 0; c->y = 0; c->w = s->lw; c->h = s->bar_h;
	} else if (c->role == EINKD_ROLE_OVERLAY) {
		c->x = 0; c->y = s->bar_h; c->w = s->lw; c->h = ovl_max(s);   /* y set when opened */
	} else if (c->flags & EINKD_FL_ROTATES) {
		c->x = 0; c->y = 0; c->w = EINKD_W; c->h = EINKD_H;        /* portrait in every rotation */
	} else if (c->flags & EINKD_FL_FULLSCREEN) {
		c->x = 0; c->y = 0; c->w = s->lw; c->h = s->lh;
	} else {
		c->x = 0; c->y = s->bar_h; c->w = s->lw; c->h = s->lh - s->bar_h;
	}
	c->len = (size_t)c->w * (size_t)c->h;
	int n = c->gen ? snprintf(c->shm, sizeof c->shm, "%s/einkd-%d-%u-%u", s->shm_dir, (int)getpid(), c->id, c->gen)
		       : snprintf(c->shm, sizeof c->shm, "%s/einkd-%d-%u", s->shm_dir, (int)getpid(), c->id);
	if (n < 0 || n >= (int)sizeof c->shm) { c->shm[0] = 0; errno = ENAMETOOLONG; return -1; }
	int fd = open(c->shm, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) { c->shm[0] = 0; return -1; }
	struct ucred cr;
	socklen_t crl = sizeof cr;
	if (getsockopt(c->fd, SOL_SOCKET, SO_PEERCRED, &cr, &crl) == 0 && fchown(fd, cr.uid, cr.gid) < 0)
		fprintf(stderr, "einkd: chown %s: %s\n", c->shm, strerror(errno));
	if (ftruncate(fd, (off_t)c->len) < 0) { close(fd); return -1; }
	void *m = mmap(NULL, c->len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (m == MAP_FAILED) return -1;
	c->mem = m;
	memset(c->mem, 0xff, c->len);
	return 0;
}

static void send_orient(struct srv *s, struct client *c);

/* CONFIGURE (the surface) and ORIENT (the rotation) to a client */
static void send_configure(struct srv *s, struct client *c)
{
	struct einkd_configure cf;
	memset(&cf, 0, sizeof cf);
	einkd_hdr_init(&cf.h, EINKD_CONFIGURE, sizeof cf);
	cf.surface = c->id;
	cf.x = (uint16_t)c->x; cf.y = (uint16_t)c->y; cf.w = (uint16_t)c->w; cf.h_ = (uint16_t)c->h;
	cf.stride = (uint16_t)c->w;
	memcpy(cf.shm, c->shm, sizeof cf.shm);
	send_msg(c, &cf, sizeof cf);
	send_orient(s, c);
}

static void send_orient(struct srv *s, struct client *c)
{
	struct einkd_orient o;
	memset(&o, 0, sizeof o);
	einkd_hdr_init(&o.h, EINKD_ORIENT, sizeof o);
	o.rotation = (uint16_t)s->rot;
	send_msg(c, &o, sizeof o);
}

static void on_hello(struct srv *s, int i, const struct einkd_hello *h, long long now)
{
	struct client *c = &s->cl[i];
	if (c->hello || h->version != EINKD_PROTO_VERSION || h->role < EINKD_ROLE_APP ||
	    h->role > EINKD_ROLE_OVERLAY || (h->role == EINKD_ROLE_STATUSBAR && s->bar >= 0) ||
	    (h->role == EINKD_ROLE_OVERLAY && s->ovl >= 0) ||
	    (h->role == EINKD_ROLE_LAUNCHER && find_role(s, EINKD_ROLE_LAUNCHER) >= 0)) {
		fprintf(stderr, "einkd: HELLO refused (version %u, role %u)\n", h->version, h->role);
		remove_client(s, i, now);
		return;
	}
	c->role = h->role;
	c->flags = h->flags;
	memcpy(c->name, h->name, sizeof c->name);
	c->name[sizeof c->name - 1] = 0;
	c->id = ++s->next_id;
	c->hello = 1;
	c->prof_cur = -1;
	int sp = prof_find(s, c->name);
	c->prof_saved = sp >= 0 ? s->saved[sp].prof : -1;
	if (c->role == EINKD_ROLE_CONTROL) return;
	if (c->role == EINKD_ROLE_STATUSBAR || c->role == EINKD_ROLE_OVERLAY) c->flags &= ~(uint32_t)EINKD_FL_FULLSCREEN;
	if (!(c->flags & EINKD_FL_FULLSCREEN)) c->flags &= ~(uint32_t)EINKD_FL_ROTATES;   /* only full-screen apps */
	if (make_surface(s, c) < 0) {
		fprintf(stderr, "einkd: surface for %s: %s\n", c->name, strerror(errno));
		remove_client(s, i, now);
		return;
	}
	send_configure(s, c);
	fprintf(stderr, "einkd: client %u (%s) role %u %dx%d+%d+%d\n", c->id, c->name, c->role, c->w, c->h,
		c->x, c->y);
	if (c->role == EINKD_ROLE_STATUSBAR) {
		s->bar = i;
		s->bar_shown = 0;
		bar_update(s);
		bar_focus(s);
		return;
	}
	if (c->role == EINKD_ROLE_OVERLAY) {
		s->ovl = i;
		s->ovl_open = 0;
		send_simple(c, EINKD_HIDDEN);
		focus_info(s, TO_OVL);
		return;
	}
	int old = focused(s);
	s->stack[s->nstack++] = i;
	focus_changed(s, old, now);
}

/* Refresh class -> waveform mode */
static int resolve_mode(struct srv *s, struct client *c, int refresh, long long now)
{
	int content = s->p.pol.mode;
	switch (refresh) {
	case EINKD_RF_FULL: return EINKD_GC16;
	case EINKD_RF_PARTIAL:
	case EINKD_RF_UI: return content;
	case EINKD_RF_FAST: return content == EINKD_EXTREME ? EINKD_EXTREME : EINKD_FAST;  /* Video: A2 is faster */
	case EINKD_RF_A2: return EINKD_EXTREME;
	default: {
		long long oldest = c->dmg[c->dmg_i];
		c->dmg[c->dmg_i] = now;
		c->dmg_i = (c->dmg_i + 1) % AUTO_N;
		return oldest && now - oldest < AUTO_WINDOW_MS ? EINKD_EXTREME : content;
	}
	}
}

static void on_damage(struct srv *s, int i, const struct einkd_damage *d, long long now)
{
	struct client *c = &s->cl[i];
	if (c->role == EINKD_ROLE_CONTROL || !c->mem) return;
	if (!c->drawn) {
		c->drawn = 1;
		if (s->await == i) { compose_all(s, now); return; }   /* the waiting focus GC16, with this frame */
	}
	if (i == s->ovl) s->pw_wait = 0;        /* the overlay answers (power page drawn) */
	int refresh = d->refresh < EINKD_RF_N ? d->refresh : EINKD_RF_AUTO;
	int mode = resolve_mode(s, c, refresh, now), base = mode;
	if (!is_visible(s, i)) return;          /* content stays in the surface for later */
	/* scroll mode: content and "fast" (KOReader pans with fast) go out in A2; explicit FULL/A2 kept */
	if (i == focused(s) && (refresh == EINKD_RF_PARTIAL || refresh == EINKD_RF_UI || refresh == EINKD_RF_AUTO ||
				refresh == EINKD_RF_FAST))
		mode = scroll_mode(&s->p, mode, refresh, now);
	struct rect r = d->w == 0 && d->h_ == 0 ? (struct rect){ 0, 0, c->w - 1, c->h - 1 }
		: (struct rect){ d->x, d->y, d->x + d->w - 1, d->y + d->h_ - 1 };
	/* the open overlay lies above every other surface: damage under it stays in the surface (an app
	 * clock ticking under the quick menu drew through it, panel 2026-12-13) */
	struct rect orr = EMPTY;
	if (s->ovl_open && s->ovl >= 0 && i != s->ovl) {
		orr = ovl_rect(s);
		struct rect cr = rect_clip(r, (struct rect){ 0, 0, c->w - 1, c->h - 1 });
		if (!rect_empty(cr) && rect_contains(orr, surf_to_screen(s, c, cr))) return;
	}
	if (s->sleep_phase == SLEEP_WAIT_APP && i == focused(s)) s->sleep_app_dmg = 1;
	struct rect sr = blit(s, c, r);
	if (rect_empty(sr)) return;
	if (!rect_empty(orr)) {
		struct rect in = rect_clip(sr, orr);
		if (!rect_empty(in)) {
			struct client *o = &s->cl[s->ovl];
			blit(s, o, screen_to_surf(s, o, in));
		}
	}
	if (s->p.verbose) {
		long long us = mono_us();
		fprintf(stderr, "einkd: %lld.%03lld damage %s %s -> %s (%d,%d)-(%d,%d)\n", us / 1000000, us / 1000 % 1000,
			c->name, einkd_refresh_names[refresh], einkd_mode_names[mode], sr.x0, sr.y0, sr.x1, sr.y1);
	}
	if (mode != base) s->p.scrolled = rect_union(s->p.scrolled, rot_rect(s->rot, sr, 0));   /* pipeline: portrait */
	srv_request(s, mode, sr, now);
}

static void list_clients(struct srv *s, char *out, size_t n)
{
	size_t o = 0;
	int f = focused(s);
	out[0] = 0;
	for (int i = 0; i < MAXCL && o < n; i++) {
		struct client *c = &s->cl[i];
		if (c->fd < 0 || !c->hello || c->role == EINKD_ROLE_CONTROL) continue;
		static const char *const roles[] = { "?", "app", "launcher", "statusbar", "control", "overlay" };
		int app = c->role == EINKD_ROLE_APP || c->role == EINKD_ROLE_LAUNCHER;
		int w = snprintf(out + o, n - o, "%u %s %s %dx%d+%d+%d%s%s%s%s%s\n", c->id, roles[c->role], c->name,
				 c->w, c->h, c->x, c->y, (c->flags & EINKD_FL_FULLSCREEN) ? " fullscreen" : "",
				 i == f ? " focused" : "", is_visible(s, i) ? " visible" : "",
				 app ? " profile=" : "", app ? einkd_profile_names[eff_profile(s, i)] : "");
		if (w < 0) break;
		o += (size_t)w;
	}
	if (o < n) snprintf(out + o, n - o, "profile %s%s\n", einkd_profile_names[s->p.profile],
			    s->asleep ? ", asleep" : "");
}

/* The user chose profile prof for app f (overlay, einkctl): FL_PROFILE apps get PROFILE and keep it
 * themselves (KOReader per book), for the others einkd stores it. Applied at once. */
static void app_choose(struct srv *s, int f, int prof, int keep, long long now)
{
	struct client *a = &s->cl[f];
	a->prof_cur = prof;
	if (a->flags & EINKD_FL_PROFILE) {
		struct einkd_profile m;
		memset(&m, 0, sizeof m);
		einkd_hdr_init(&m.h, EINKD_PROFILE, sizeof m);
		m.profile = (uint16_t)prof;
		send_msg(a, &m, sizeof m);
	} else {
		a->prof_cur = -1;
		a->prof_saved = prof;
		prof_store(s, a->name, prof);
	}
	profile_switch(s, now, keep);
}

/* CTL_APP_POLICY: no text = report, else change the focused app's Custom values / preset. */
static void app_policy(struct srv *s, struct client *c, const char *text, int keep, long long now)
{
	int f = focused(s);
	if (f < 0) { ctl_reply(c, ENOENT, "no app"); return; }
	struct client *a = &s->cl[f];
	char out[512], err[96];
	if (!text || !*text) {
		int prof;
		struct policy pol = eff_policy(s, f, &prof);
		int o = snprintf(out, sizeof out, "app=%s preset=%s ", a->name, einkd_profile_names[prof]);
		policy_format(&pol, out + o, sizeof out - (size_t)o);
		ctl_reply(c, 0, out);
		return;
	}
	/* the app's Custom values; the first time a copy of what it uses now */
	int k0 = prof_find(s, a->name), cur;
	struct policy cu = k0 >= 0 && s->saved[k0].has_custom ? s->saved[k0].custom : eff_policy(s, f, &cur);
	int preset, nkeys = policy_parse(&cu, text, &preset, err, sizeof err);
	if (nkeys < 0) { ctl_reply(c, EINVAL, err); return; }
	if (nkeys > 0) {                  /* policy keys: the app's Custom values change, Custom is selected */
		int k = prof_add(s, a->name);
		if (k < 0) { ctl_reply(c, ENOSPC, "policy table full"); return; }
		s->saved[k].custom = cu;
		s->saved[k].has_custom = 1;
		prof_write(s);
		if (preset < 0) preset = EINKD_PROF_CUSTOM;
	}
	if (preset >= 0) app_choose(s, f, preset, keep, now);
	else profile_switch(s, now, keep);
	eff_policy(s, f, &preset);
	ctl_reply(c, 0, einkd_profile_names[preset]);
}

/* Screen size and canvas for a rotation (no clients touched) */
static void rot_set(struct srv *s, int rot)
{
	s->rot = rot & 3;
	s->lw = s->rot & 1 ? EINKD_H : EINKD_W;
	s->lh = s->rot & 1 ? EINKD_W : EINKD_H;
	s->scr = s->rot ? s->lbuf : s->p.screen;
}

/* CTL_ROTATE: on a size change (portrait <-> landscape) every surface client gets a new surface and CONFIGURE, and
 * the screen is recomposed when the focused app has drawn (await, compose_all). Between the two landscapes (or
 * portraits) the layout is the same: surfaces and their content stay, only ORIENT (an app that kept its surface
 * would not redraw it: Qt saw no size change, panel 2026-12-13). A self-rotating app keeps its portrait surface
 * and redraws after ORIENT. */
static void rotate_to(struct srv *s, int rot, long long now)
{
	if ((rot & 3) == s->rot) return;
	int resize = ((rot ^ s->rot) & 1) != 0;
	ovl_close(s, now, 0);
	s->fb_open = 0;
	s->pw_wait = 0;
	rot_set(s, rot);
	memset(s->scr, 0xff, (size_t)s->lw * s->lh);
	for (int i = 0; i < MAXCL; i++) {
		struct client *c = &s->cl[i];
		if (c->fd < 0 || !c->hello || c->role == EINKD_ROLE_CONTROL || !c->mem) continue;
		if (!(c->flags & EINKD_FL_ROTATES) && !resize) {
			send_orient(s, c);              /* same layout: surface and content stay */
			continue;
		}
		if (!(c->flags & EINKD_FL_ROTATES)) {
			munmap(c->mem, c->len);
			if (c->shm[0]) unlink(c->shm);
			c->mem = NULL;
			c->gen++;
			if (make_surface(s, c) < 0) {
				fprintf(stderr, "einkd: surface for %s: %s\n", c->name, strerror(errno));
				remove_client(s, i, now);
				continue;
			}
		}
		c->drawn = 0;                   /* the focus GC16 waits for the app's frame in the new layout */
		send_configure(s, c);
	}
	fprintf(stderr, "einkd: rotation %d (%dx%d)\n", s->rot, s->lw, s->lh);
	compose_all(s, now);
	prof_write(s);
}

static void on_ctl(struct srv *s, int i, const struct einkd_ctl *q, const char *ctext, long long now)
{
	struct client *c = &s->cl[i];
	char text[1024];
	switch (q->op) {
	case EINKD_CTL_PROFILE:
		if (q->arg == EINKD_PROFILE_BACK) { ctl_reply(c, 0, einkd_profile_names[s->def_profile]); return; }
		if (q->arg >= EINKD_NPRESETS) { ctl_reply(c, EINVAL, "bad profile"); return; }
		s->def_profile = q->arg;
		s->def_stored = 1;
		prof_write(s);
		fprintf(stderr, "einkd: default profile %s\n", einkd_profile_names[s->def_profile]);
		profile_switch(s, now, 0);
		ctl_reply(c, 0, einkd_profile_names[s->def_profile]);
		return;
	case EINKD_CTL_APP_PROFILE: {
		int f = focused(s);
		if (q->arg >= EINKD_NPROFILES) { ctl_reply(c, EINVAL, "bad profile"); return; }
		if (f < 0) { ctl_reply(c, ENOENT, "no app"); return; }
		app_choose(s, f, q->arg, 0, now);
		ctl_reply(c, 0, NULL);
		return;
	}
	case EINKD_CTL_APP_POLICY:
		app_policy(s, c, ctext, q->arg & EINKD_POLICY_KEEP_OVERLAY, now);
		return;
	case EINKD_CTL_OVERLAY:
		if (q->arg == 2 && s->ovl < 0) { fb_show(s, now); ctl_reply(c, 0, NULL); return; }
		if (s->ovl < 0) { ctl_reply(c, ENOENT, "no overlay"); return; }
		if (q->arg == 2) {               /* power menu: the overlay switches to that page, then opens */
			struct einkd_page pg = { .page = EINKD_PAGE_POWER };
			einkd_hdr_init(&pg.h, EINKD_PAGE, sizeof pg);
			send_msg(&s->cl[s->ovl], &pg, sizeof pg);
			/* from closed it must redraw (page change); no frame in time: hung or gone -> own menu */
			if (!s->ovl_open && !s->fb_open) s->pw_wait = now + PW_WAIT_MS;
		}
		if (q->arg) ovl_open(s, now); else ovl_close(s, now, 1);
		ctl_reply(c, 0, NULL);
		return;
	case EINKD_CTL_OVERLAY_HEIGHT: {
		if (s->ovl < 0) { ctl_reply(c, ENOENT, "no overlay"); return; }
		struct client *o = &s->cl[s->ovl];
		int max = o->w ? (int)(o->len / (size_t)o->w) : 64;   /* the surface's own height */
		int h = q->arg < 64 ? 64 : q->arg > max ? max : q->arg, old = o->h;
		o->h = h;                       /* rows below h are neither shown nor touchable */
		if (s->ovl_open && h < old)
			compose_rect(s, (struct rect){ 0, o->y + h, o->w - 1, o->y + old - 1 }, EINKD_GC16, now);
		/* growing: the overlay's own redraw of its new page follows as damage */
		ctl_reply(c, 0, NULL);
		return;
	}
	case EINKD_CTL_CLEAN:
		panel_clean(&s->p, now);
		ctl_reply(c, 0, NULL);
		return;
	case EINKD_CTL_SLEEP: {
		if (s->sleep_phase != SLEEP_NONE) { ctl_reply(c, EBUSY, "sleep already in progress"); return; }
		if (s->asleep) { ctl_reply(c, 0, "already asleep"); return; }
		ovl_close(s, now, 1);
		flush_pending(&s->p, now);      /* what is queued is not sleep screen yet */
		s->p.sleeping = 1;
		s->p.sleep_rect = EMPTY;
		s->sleep_own = 0;
		s->sleep_app_dmg = 0;
		s->clock_want = q->arg == 1;
		memcpy(sleep_before, s->scr, (size_t)s->lw * s->lh);
		s->sleep_ctl = i;
		s->sleep_serial++;
		int f = focused(s);
		s->sleep_app = f >= 0 && (s->cl[f].flags & EINKD_FL_SLEEP);
		if (s->sleep_app) {
			struct einkd_sleep m;
			memset(&m, 0, sizeof m);
			einkd_hdr_init(&m.h, EINKD_PREPARE_SLEEP, sizeof m);
			m.serial = s->sleep_serial;
			m.deadline_ms = SLEEP_APP_MS;
			send_msg(&s->cl[f], &m, sizeof m);
			s->sleep_phase = SLEEP_WAIT_APP;
			s->sleep_deadline = now + SLEEP_APP_MS;
		} else {
			sleep_settle(s, now);
		}
		return;
	}
	case EINKD_CTL_ROTATE:
		if (q->arg != EINKD_PROFILE_BACK) {
			if (q->arg > 3) { ctl_reply(c, EINVAL, "rotation 0..3"); return; }
			rotate_to(s, q->arg, now);
		}
		snprintf(text, sizeof text, "%d", s->rot);
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_SLEEP_CLOCK: {
		if (!s->asleep) { ctl_reply(c, EAGAIN, "not asleep"); return; }
		if (s->clock_ctl >= 0) { ctl_reply(c, EBUSY, "clock update in progress"); return; }
		struct rect r;
		int mode = EINKD_HD, h12;
		if (!q->arg) {
			if (!s->clock_shown) { ctl_reply(c, 0, "off"); return; }
			r = clock_erase(s, 1);
			mode = EINKD_GC16;
		} else {
			if (s->clock_shown && s->clock_min == clock_now(&h12)) { ctl_reply(c, 0, "same"); return; }
			if (!s->clock_shown) { mode = EINKD_GC16; s->clock_ticks = 0; }
			else if (++s->clock_ticks % CLOCK_FULL_EVERY == 0) mode = EINKD_GC16;
			r = clock_draw(s);
			if (rect_empty(r)) { ctl_reply(c, ENOENT, "no clock digits"); return; }
			int bw;
			struct rect ch = clock_changed(s, r, &bw);
			if (mode == EINKD_HD && rect_empty(s->p.pend)) {
				if (rect_empty(ch)) { ctl_reply(c, 0, "same"); return; }
				ch = srv_panel_rect(s, ch);
				flush_x(&s->p, bw ? EINKD_FAST : EINKD_HD, ch, 0, CODE_CHANGED, bw ? 3 : 4);
				s->p.dirty = rect_union(s->p.dirty, ch);
				s->p.last_flush = now;
				s->clock_ctl = i;
				return;
			}
		}
		/* asleep = the pipeline holds everything: this one update goes out now. Not panel_request: no
		 * follow-up pass is left behind for the wake. */
		s->p.hold = 0;
		panel_request_one(&s->p, mode, srv_panel_rect(s, r), now);
		flush_pending(&s->p, now);
		s->p.hold = 1;
		s->clock_ctl = i;               /* main loop: output off (the driver finishes the update), then the reply */
		return;
	}
	case EINKD_CTL_SLEEP_MODE:
		if (q->arg != EINKD_PROFILE_BACK) {
			if (q->arg > SLEEPMODE_REGAL) { ctl_reply(c, EINVAL, "sleep mode 0..3"); return; }
			s->p.sleep_mode = (int)q->arg;
			s->sleep_stored = 1;
			prof_write(s);
			fprintf(stderr, "einkd: sleep screen mode %s\n", sleep_mode_names[s->p.sleep_mode]);
		}
		ctl_reply(c, 0, sleep_mode_names[s->p.sleep_mode]);
		return;
	case EINKD_CTL_SLEEP_SCREEN:
		if (ctext && *ctext) {
			if (sleep_opts_set(s, ctext) < 0) {
				ctl_reply(c, EINVAL, "screen=dim|keep blur=0..4 wake=app|page clock=off|charging|always cover=keep|frost "
					  "digits=fine|dots");
				return;
			}
			s->sleep_opt_stored = 1;
			prof_write(s);
		}
		sleep_opts_text(s, text, sizeof text);
		if (ctext && *ctext) fprintf(stderr, "einkd: sleep screen %s\n", text);
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_KEYBOARD:
		if (ctext && *ctext) {
			int l = layout_find(ctext);
			if (l < 0) { ctl_reply(c, EINVAL, "keyboard layout us|de"); return; }
			s->kbd_layout = l;
			s->kbd_stored = 1;
			prof_write(s);
		}
		snprintf(text, sizeof text, "layout=%s connected=%d", LAYOUTS[s->kbd_layout].name, kbd_connected(s));
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_IDLE:
		if (q->arg != EINKD_PROFILE_BACK) {
			if (q->arg > 1440) { ctl_reply(c, EINVAL, "0..1440 minutes"); return; }
			s->idle_min = q->arg;
			s->last_input = now;
		}
		snprintf(text, sizeof text, "%d", s->idle_min);
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_RESUME:
		s->last_input = now;
		if (s->sleep_phase != SLEEP_NONE) sleep_finish(s, ECANCELED);
		s->asleep = s->p.hold = s->p.noclean = s->p.sleeping = 0;
		int own = sleep_wake(s, now);
		for (int k = 0; k < MAXCL; k++)
			if (s->cl[k].fd >= 0 && s->cl[k].hello && (s->cl[k].flags & EINKD_FL_SLEEP))
				send_simple(&s->cl[k], EINKD_RESUMED);
		/* "redraw": an app drew this sleep's screen and repaints now, or einkd's own sleep screen is replaced
		 * by the screen: an update follows (b6-suspend waits for it before the frontlight comes back; without
		 * one it would wait for nothing) */
		ctl_reply(c, 0, s->sleep_app || own ? "redraw" : NULL);
		s->wake_on = s->sleep_app || own;
		s->sleep_app = 0;
		return;
	case EINKD_CTL_LAUNCH:
		if (!ctext || !*ctext) { ctl_reply(c, EINVAL, "no app name"); return; }
		ovl_close(s, now, 1);
		ctl_reply(c, launch(s, ctext) ? 0 : ENOENT, NULL);
		return;
	case EINKD_CTL_KEYS:
		if (ctext && *ctext) {
			if (keys_parse(s, ctext, 1) < 0) { ctl_reply(c, EINVAL, "bad key setting"); return; }
			keys_save(s);
		}
		keys_format(s, text, sizeof text);
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_LIST:
		list_clients(s, text, sizeof text);
		ctl_reply(c, 0, text);
		return;
	case EINKD_CTL_HOME:
		ctl_reply(c, go_home(s, now) ? 0 : ENOENT, NULL);
		return;
	case EINKD_CTL_FOCUS:
		for (int k = 0; k < s->nstack; k++)
			if (s->cl[s->stack[k]].id == q->arg) {
				raise_client(s, s->stack[k], now);
				ctl_reply(c, 0, NULL);
				return;
			}
		ctl_reply(c, ENOENT, "no such app surface");
		return;
	default:
		ctl_reply(c, EINVAL, "bad op");
	}
}

static void on_set_profile(struct srv *s, int i, const struct einkd_profile *p, long long now)
{
	struct client *c = &s->cl[i];
	int persist = p->flags & EINKD_PROFILE_PERSIST;
	if (p->profile == EINKD_PROFILE_BACK) {
		c->prof_cur = -1;
		if (persist) { c->prof_saved = -1; prof_store(s, c->name, -1); }
	} else if (p->profile < EINKD_NPROFILES) {
		if (persist) { c->prof_cur = -1; c->prof_saved = p->profile; prof_store(s, c->name, p->profile); }
		else c->prof_cur = p->profile;
	} else {
		return;
	}
	if (i == focused(s)) profile_switch(s, now, 0);
}

static void on_message(struct srv *s, int i, const union einkd_msg *m, ssize_t n, long long now)
{
	struct client *c = &s->cl[i];
	if (n < (ssize_t)sizeof m->h || m->h.magic != EINKD_MAGIC2) {
		fprintf(stderr, "einkd: malformed message from client %u\n", c->id);
		return;
	}
	if (!c->hello && m->h.type != EINKD_HELLO) { remove_client(s, i, now); return; }
	switch (m->h.type) {
	case EINKD_HELLO:
		if (n >= (ssize_t)sizeof m->hello) on_hello(s, i, &m->hello, now);
		break;
	case EINKD_DAMAGE:
		if (n >= (ssize_t)sizeof m->damage) on_damage(s, i, &m->damage, now);
		break;
	case EINKD_SLEEP_READY:
		if (n >= (ssize_t)sizeof m->sleep && s->sleep_phase == SLEEP_WAIT_APP && i == focused(s) &&
		    m->sleep.serial == s->sleep_serial)
			sleep_settle(s, now);
		break;
	case EINKD_CTL:
		if (n >= (ssize_t)sizeof m->ctl) {
			char text[EINKD_CTL_TEXT_MAX] = "";
			size_t tl = (size_t)n - sizeof m->ctl;   /* text after op/arg, NUL-terminated here */
			if (tl > sizeof text - 1) tl = sizeof text - 1;
			memcpy(text, m->ctl_text.text, tl);
			text[tl] = 0;
			on_ctl(s, i, &m->ctl, text, now);
		}
		break;
	case EINKD_SET_PROFILE:
		if (n >= (ssize_t)sizeof m->profile && (c->role == EINKD_ROLE_APP || c->role == EINKD_ROLE_LAUNCHER))
			on_set_profile(s, i, &m->profile, now);
		break;
	default:
		fprintf(stderr, "einkd: unknown message %u from client %u\n", m->h.type, c->id);
	}
}

/* ======================= input ======================= */

struct outbuf { struct einkd_input m; struct client *to; };

static void out_flush(struct outbuf *o)
{
	if (o->to && o->m.count) {
		einkd_hdr_init(&o->m.h, EINKD_INPUT, sizeof o->m);
		send_msg(o->to, &o->m, sizeof o->m);
	}
	o->m.count = 0;
}

static void out_ev(struct outbuf *o, const struct timeval *t, int type, int code, int value)
{
	if (!o->to) return;
	if (o->m.count == EINKD_INPUT_MAX) out_flush(o);
	struct einkd_event *e = &o->m.ev[o->m.count++];
	e->sec = (uint32_t)t->tv_sec;
	e->usec = (uint32_t)t->tv_usec;
	e->type = (uint16_t)type;
	e->code = (uint16_t)code;
	e->value = value;
}

static int count_fingers(const struct slot *sl)
{
	int n = 0;
	for (int k = 0; k < SLOTS; k++) n += sl[k].id >= 0;
	return n;
}

/* Touch owner for a contact starting at screen (x, y): overlay (modal while open), the system
 * gestures that open it (while an overlay client exists), status bar or the focused app. */
static int touch_target(struct srv *s, int x, int y)
{
	if (s->ovl_open) {
		struct client *o = &s->cl[s->ovl];
		return y >= o->y && y < o->y + o->h ? s->ovl : OWNER_CLOSE;
	}
	if (s->ovl >= 0) {
		if (bar_visible(s) && y < s->bar_h) return OWNER_BAR;
		if (!bar_visible(s) && y < EDGE_PX) return OWNER_EDGE;
	}
	if (bar_visible(s)) {
		struct client *b = &s->cl[s->bar];
		if (y >= b->y && y < b->y + b->h) return s->bar;
	}
	int f = focused(s);
	if (f >= 0) {
		struct rect c = cl_rect(s, &s->cl[f]);
		if (x >= c.x0 && x <= c.x1 && y >= c.y0 && y <= c.y1) return f;
	}
	return -1;
}

/* AUTO_SLEEP=N from the power config (shell syntax, quotes allowed); missing file 0, missing line 10 */
static int idle_load(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	char l[256];
	int v = 10;
	while (fgets(l, sizeof l, f)) {
		const char *p = l;
		while (*p == ' ' || *p == '\t') p++;
		if (strncmp(p, "AUTO_SLEEP=", 11)) continue;
		p += 11;
		if (*p == '"' || *p == '\'') p++;
		v = atoi(p);
	}
	fclose(f);
	return v < 0 ? 0 : v > 1440 ? 1440 : v;
}

static void process_frame(struct srv *s, long long now)
{
	s->last_input = now;
	s->last_touch = now;
	if (!s->asleep) s->wake_on = 1;    /* output off at idle: on again while the app reacts */
	struct timeval t = s->frame_n ? s->frame[s->frame_n - 1].time : (struct timeval){ 0, 0 };
	int before = count_fingers(s->sent);
	/* 1. apply the driver's MT protocol B state; soft-key zone (mainline): a finger that goes down below
	 * the display is a soft key until it is lifted, never a touch */
	int newdown[SLOTS] = { 0 }, nkev = 0;
	struct input_event kev[2 * SLOTS];
	for (int k = 0; k < s->frame_n; k++) {
		struct input_event *e = &s->frame[k];
		if (e->type != EV_ABS) continue;
		if (e->code == ABS_MT_SLOT) s->slot = e->value >= 0 && e->value < SLOTS ? e->value : 0;
		else if (e->code == ABS_MT_TRACKING_ID) {
			if (s->zone[s->slot] >= 0) {     /* a soft-key finger: only its lift counts */
				if (e->value >= 0) continue;
				kev[nkev++] = (struct input_event){ .time = t, .type = EV_KEY,
					.code = (uint16_t)soft_codes[s->zone[s->slot]], .value = 0 };
				s->zone[s->slot] = -1;
				continue;
			}
			s->cur[s->slot].id = e->value < 0 ? -1 : e->value;
			if (e->value >= 0) newdown[s->slot] = 1;
		}
		else if (e->code == ABS_MT_POSITION_X) s->cur[s->slot].x = e->value;
		else if (e->code == ABS_MT_POSITION_Y) s->cur[s->slot].y = e->value;
	}
	for (int k = 0; s->keyzone && k < SLOTS; k++)
		if (newdown[k] && s->cur[k].id >= 0 && s->cur[k].y >= KEYZONE_Y) {
			s->zone[k] = keyzone_key(s->cur[k].x);
			s->cur[k].id = -1;
			kev[nkev++] = (struct input_event){ .time = t, .type = EV_KEY,
				.code = (uint16_t)soft_codes[s->zone[k]], .value = 1 };
		}
	for (int k = 0; k < nkev && s->frame_n < FRAME_MAX; k++) s->frame[s->frame_n++] = kev[k];
	int after = count_fingers(s->cur);
	/* screen off (asleep or going to sleep): input goes nowhere. A finger still down at resume stays
	 * without owner until it is lifted (before > 0 below, so no new owner). */
	if (s->asleep || s->sleep_phase != SLEEP_NONE) {
		memcpy(s->sent, s->cur, sizeof s->sent);
		s->owner = -1;
		s->frame_n = 0;
		return;
	}
	/* 2. touch: new owner when the first finger goes down; clean stream to the owner. The driver reports
	 * portrait coordinates (cur, sent); l = screen coordinates (rotation). A self-rotating app gets portrait. */
	struct slot l[SLOTS];
	for (int k = 0; k < SLOTS; k++) {
		l[k] = s->cur[k];
		if (s->rot && l[k].id >= 0) unrot_pt(s->rot, s->cur[k].x, s->cur[k].y, &l[k].x, &l[k].y);
	}
	int first = -1;
	for (int k = 0; k < SLOTS && first < 0; k++)
		if (s->cur[k].id >= 0) first = k;
	if (before == 0 && after > 0) {
		s->owner = s->fb_open ? OWNER_FB : touch_target(s, l[first].x, l[first].y);
		s->g_x = l[first].x;
		s->g_y = l[first].y;
		s->g_dy = 0;
		if (s->owner == OWNER_CLOSE) ovl_close(s, now, 1);
	}
	if (first >= 0 && l[first].y - s->g_y > s->g_dy) s->g_dy = l[first].y - s->g_y;
	/* scroll mode (policy scroll): the finger on the app in front moved far enough */
	if (first >= 0 && !s->p.scrolling && s->p.pol.scroll && s->owner >= 0 && s->owner == focused(s) &&
	    (abs(l[first].x - s->g_x) > SCROLL_PX || abs(l[first].y - s->g_y) > SCROLL_PX))
		s->p.scrolling = 1;
	struct outbuf o = { .to = s->owner >= 0 ? &s->cl[s->owner] : NULL };
	int ox = o.to ? o.to->x : 0, oy = o.to ? o.to->y : 0, changed = 0, portrait = o.to && selfrot(s, o.to);
	for (int k = 0; k < SLOTS; k++) {
		struct slot *c = &s->cur[k], *p = &s->sent[k];
		if (c->id == p->id && (c->id < 0 || (c->x == p->x && c->y == p->y))) continue;
		out_ev(&o, &t, EV_ABS, ABS_MT_SLOT, k);
		if (c->id != p->id) out_ev(&o, &t, EV_ABS, ABS_MT_TRACKING_ID, c->id);
		if (c->id >= 0) {
			out_ev(&o, &t, EV_ABS, ABS_MT_POSITION_X, portrait ? c->x : l[k].x - ox);
			out_ev(&o, &t, EV_ABS, ABS_MT_POSITION_Y, portrait ? c->y : l[k].y - oy);
		}
		*p = *c;
		changed = 1;
	}
	if (before == 0 && after > 0) out_ev(&o, &t, EV_KEY, BTN_TOUCH, 1);
	if (before > 0 && after == 0) out_ev(&o, &t, EV_KEY, BTN_TOUCH, 0);
	if (changed) out_ev(&o, &t, EV_SYN, SYN_REPORT, 0);
	out_flush(&o);
	if (before > 0 && after == 0 && s->owner == OWNER_FB) fb_tap(s, s->g_x, s->g_y, now);
	if (before > 0 && after == 0) {
		if (s->owner == OWNER_BAR || (s->owner == OWNER_EDGE && s->g_dy >= SWIPE_PX)) {
			ovl_open(s, now);
		} else if (s->owner == OWNER_EDGE && focused(s) >= 0) {
			/* a tap at the top edge, not a swipe: give it to the app (late, as one tap) */
			struct client *a = &s->cl[focused(s)];
			struct outbuf r = { .to = a };
			int ax = s->g_x - a->x, ay = s->g_y - a->y;
			if (selfrot(s, a)) rot_pt(s->rot, s->g_x, s->g_y, &ax, &ay);
			out_ev(&r, &t, EV_ABS, ABS_MT_SLOT, 0);
			out_ev(&r, &t, EV_ABS, ABS_MT_TRACKING_ID, 1);
			out_ev(&r, &t, EV_ABS, ABS_MT_POSITION_X, ax);
			out_ev(&r, &t, EV_ABS, ABS_MT_POSITION_Y, ay);
			out_ev(&r, &t, EV_KEY, BTN_TOUCH, 1);
			out_ev(&r, &t, EV_SYN, SYN_REPORT, 0);
			out_ev(&r, &t, EV_ABS, ABS_MT_TRACKING_ID, -1);
			out_ev(&r, &t, EV_KEY, BTN_TOUCH, 0);
			out_ev(&r, &t, EV_SYN, SYN_REPORT, 0);
			out_flush(&r);
		}
	}
	if (before > 0 && after == 0 && s->p.scrolling) {
		s->p.scrolling = 0;
		s->p.scroll_end = now;
	}
	if (after == 0) s->owner = OWNER_NONE;
	/* 3. keys: Home to the system if there is a launcher, the rest to the focused app */
	int f = focused(s);
	struct outbuf k = { .to = f >= 0 ? &s->cl[f] : NULL };
	for (int n = 0; n < s->frame_n; n++) {
		struct input_event *e = &s->frame[n];
		if (e->type != EV_KEY || e->code == BTN_TOUCH || (e->code >= BTN_MISC && e->code < KEY_OK)) continue;
		int code = e->code, i = 0;
		while (i < NKEYS && soft_codes[i] != code) i++;
		if (i < NKEYS) {                /* soft key: its configured action */
			if (e->value != 1 && s->key_swallow[i]) { if (e->value == 0) s->key_swallow[i] = 0; continue; }
			code = key_code(s, i);
			if (s->fb_open || (e->value == 1 && s->pw_wait)) {   /* own power menu: Back closes, the rest waits */
				if (e->value == 1 && code == KEY_BACK) { fb_close(s, now); s->pw_wait = 0; }
				if (e->value == 1) s->key_swallow[i] = 1;
				continue;
			}
			if (e->value == 1) {
				/* Back (any key set to back) closes an open overlay instead */
				if (code == KEY_BACK && s->ovl_open) { ovl_close(s, now, 1); s->key_swallow[i] = 1; continue; }
				if (code != KEY_BACK && code != KEY_MENU && code != KEY_PAGEDOWN && code != KEY_PAGEUP &&
				    !(code >= KEY_KO_BASE && code < KEY_KO_BASE + NKEYS) && key_system(s, i, now)) {
					s->key_swallow[i] = 1;
					continue;
				}
			}
			if (!code) continue;
		}
		out_ev(&k, &e->time, EV_KEY, code, e->value);
		out_ev(&k, &e->time, EV_SYN, SYN_REPORT, 0);
	}
	out_flush(&k);
	s->frame_n = 0;
}

static void read_input(struct srv *s, long long now)
{
	struct input_event ev[32];
	ssize_t n;
	while ((n = read(s->in_fd, ev, sizeof ev)) > 0) {
		for (size_t k = 0; k < (size_t)n / sizeof ev[0]; k++) {
			if (ev[k].type == EV_SYN && ev[k].code == SYN_DROPPED) { s->frame_n = 0; continue; }
			if (ev[k].type == EV_SYN && ev[k].code == SYN_REPORT) { process_frame(s, now); continue; }
			if (s->frame_n < FRAME_MAX) s->frame[s->frame_n++] = ev[k];
		}
	}
}

/* touch device: stock fts_ts_b6, or mainline edt-ft5x06 ("generic ft5x06 (NN)": soft keys as touches) */
static int open_input(const char *path, int *keyzone)
{
	*keyzone = 0;
	if (path) {
		int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);   /* RDWR: a FIFO never sees EOF */
		if (fd < 0) fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		return fd;
	}
	glob_t g;
	int found = -1;
	if (glob("/dev/input/event*", 0, NULL, &g) != 0) return -1;
	for (size_t i = 0; i < g.gl_pathc && found < 0; i++) {
		char name[64] = "";
		int fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 &&
		    (!strcmp(name, "fts_ts_b6") || !strncmp(name, "generic ft5x06", 14))) {
			found = fd;
			*keyzone = name[0] == 'g';
		} else {
			close(fd);
		}
	}
	globfree(&g);
	return found;
}

/* ======================= external keyboard ======================= */

/* Bluetooth (or any other) keyboards: every evdev device with letters, Enter and space is taken (EVIOCGRAB: the
 * kernel console and logind must not act on its keys) as soon as it appears in /dev/input (inotify). Keys go to
 * the app in front as KEY messages with their text; done here: Esc closes an open overlay, the Super key alone is
 * Home. EINKD_KBD (tests): a path pattern used instead of the event devices, without the ioctls. */
static int kbd_is_keyboard(int fd)
{
	unsigned char bits[KEY_CNT / 8 + 1] = { 0 };
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof bits), bits) < 0) return 0;
	static const int need[] = { KEY_A, KEY_Z, KEY_ENTER, KEY_SPACE };
	for (size_t i = 0; i < sizeof need / sizeof need[0]; i++)
		if (!(bits[need[i] / 8] & 1 << need[i] % 8)) return 0;
	return 1;
}

static void kbd_scan(struct srv *s)
{
	glob_t g;
	const char *test = getenv("EINKD_KBD");
	if (glob(test ? test : "/dev/input/event*", 0, NULL, &g) != 0) return;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		int slot = -1, known = 0;
		for (int k = 0; k < NKBD; k++) {
			if (s->kbd_fd[k] < 0) { if (slot < 0) slot = k; }
			else if (!strcmp(s->kbd_path[k], g.gl_pathv[i])) known = 1;
		}
		if (known || slot < 0 || strlen(g.gl_pathv[i]) >= sizeof s->kbd_path[0]) continue;
		int fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) continue;
		if (!test && (!kbd_is_keyboard(fd) || ioctl(fd, EVIOCGRAB, 1) < 0)) { close(fd); continue; }
		s->kbd_fd[slot] = fd;
		strcpy(s->kbd_path[slot], g.gl_pathv[i]);
		fprintf(stderr, "einkd: keyboard connected (%s)\n", g.gl_pathv[i]);
	}
	globfree(&g);
}

static int kbd_connected(struct srv *s)
{
	for (int k = 0; k < NKBD; k++) if (s->kbd_fd[k] >= 0) return 1;
	return 0;
}

static int kbd_mods(struct srv *s)
{
	const uint8_t *d = s->kbd_down;
	return (d[KEY_LEFTSHIFT] | d[KEY_RIGHTSHIFT] ? EINKD_MOD_SHIFT : 0) | (d[KEY_LEFTCTRL] | d[KEY_RIGHTCTRL] ? EINKD_MOD_CTRL : 0) |
	       (d[KEY_LEFTALT] ? EINKD_MOD_ALT : 0) |
	       (d[KEY_RIGHTALT] ? (LAYOUTS[s->kbd_layout].altgr ? EINKD_MOD_ALTGR : EINKD_MOD_ALT) : 0) |
	       (d[KEY_LEFTMETA] | d[KEY_RIGHTMETA] ? EINKD_MOD_META : 0) | (s->kbd_caps ? EINKD_MOD_CAPS : 0);
}

static void kbd_key(struct srv *s, int code, int value, long long now)
{
	if (code <= 0 || code >= NKBDKEYS || value < 0 || value > 2) return;
	int meta = code == KEY_LEFTMETA || code == KEY_RIGHTMETA, awake = !s->asleep && s->sleep_phase == SLEEP_NONE;
	s->last_input = s->last_touch = now;
	s->kbd_down[code] = value != 0;
	if (awake) s->wake_on = 1;                  /* output off at idle: on again while the app reacts */
	if (value == 1) {
		s->kbd_to[code] = 0;
		s->kbd_meta = meta;                 /* any other key: the Super key is part of a combination */
		if (code == KEY_CAPSLOCK) s->kbd_caps ^= 1;
		if (!awake) { s->kbd_meta = 0; return; }
		if (s->fb_open || s->pw_wait) {     /* einkd's own power menu, as with the soft keys */
			if (code == KEY_ESC) { fb_close(s, now); s->pw_wait = 0; }
			return;
		}
		if (s->ovl_open) {                  /* the overlay covers the app: no typing into it */
			if (code == KEY_ESC) ovl_close(s, now, 1);
			return;
		}
		int f = focused(s);
		if (f >= 0 && (s->cl[f].flags & EINKD_FL_KEYS)) s->kbd_to[code] = s->cl[f].id;
	} else if (value == 0 && meta && s->kbd_meta) {
		s->kbd_meta = 0;
		if (awake && !s->fb_open) {
			if (s->ovl_open) ovl_close(s, now, 1);
			go_home(s, now);
		}
	}
	if (!s->kbd_to[code]) return;
	for (int i = 0; i < MAXCL; i++) {           /* the release goes where the press went */
		if (s->cl[i].fd < 0 || s->cl[i].id != s->kbd_to[code]) continue;
		if (value == 2 && (i != focused(s) || !awake || s->ovl_open)) break;
		struct einkd_key m;
		memset(&m, 0, sizeof m);
		einkd_hdr_init(&m.h, EINKD_KEY, sizeof m);
		m.code = (uint16_t)code;
		m.value = (uint16_t)value;
		m.mods = (uint16_t)kbd_mods(s);
		key_text(s->kbd_layout, code, m.mods, m.text);
		send_msg(&s->cl[i], &m, sizeof m);
		break;
	}
	if (value == 0) s->kbd_to[code] = 0;
}

static void kbd_read(struct srv *s, int k, long long now)
{
	struct input_event ev[32];
	ssize_t n;
	while ((n = read(s->kbd_fd[k], ev, sizeof ev)) > 0)
		for (size_t i = 0; i < (size_t)n / sizeof ev[0]; i++) {
			if (ev[i].type == EV_KEY) kbd_key(s, ev[i].code, ev[i].value, now);
			else if (ev[i].type == EV_SYN && ev[i].code == SYN_DROPPED)    /* releases may be lost */
				for (int c = 1; c < NKBDKEYS; c++) if (s->kbd_down[c]) kbd_key(s, c, 0, now);
		}
	if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
	close(s->kbd_fd[k]);                        /* disconnected */
	s->kbd_fd[k] = -1;
	fprintf(stderr, "einkd: keyboard gone\n");
	s->kbd_meta = 0;
	for (int c = 1; c < NKBDKEYS; c++) if (s->kbd_down[c]) kbd_key(s, c, 0, now);
	s->kbd_caps = 0;
}

static void kbd_init(struct srv *s)
{
	char dir[128];
	snprintf(dir, sizeof dir, "%s", env_or("EINKD_KBD", "/dev/input/event*"));
	char *sl = strrchr(dir, '/');
	if (sl) *sl = 0;
	s->kbd_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (s->kbd_watch >= 0 && inotify_add_watch(s->kbd_watch, dir, IN_CREATE | IN_ATTRIB) < 0)
		fprintf(stderr, "einkd: %s: %s\n", dir, strerror(errno));
	kbd_scan(s);
}

static void kbd_changed(struct srv *s)
{
	char buf[4096];
	while (read(s->kbd_watch, buf, sizeof buf) > 0) ;
	kbd_scan(s);
}

/* ======================= hardware ======================= */

struct hw {
	int ion, disp, fd[2];
	int32_t handle[2];
	uint8_t *map[2];
	size_t len;
	int fake;
	const char *dump;
	const uint8_t *screen;
	int kms;                   /* mainline e-ink driver (einkd_kms.h); else the stock driver */
	struct kms k;
	pthread_t wake_th;         /* the enabling commit runs beside the main loop (bridge: about 0.2 s) */
	int waking, wake_err;      /* thread started and not joined: k belongs to it */
	int fake_off;              /* -F with EINKD_IDLE_OFF_MS: the output state the test sees */
};

/* Wait for a running enabling commit: after this the main loop owns hw->k again. */
static void hw_join(struct hw *hw)
{
	if (!hw->waking) return;
	pthread_join(hw->wake_th, NULL);
	hw->waking = 0;
	if (hw->wake_err) fprintf(stderr, "einkd: display on: %s\n", strerror(hw->wake_err));
}

static void *hw_wake_run(void *p)
{
	struct hw *hw = p;
	hw->wake_err = kms_enable(&hw->k) < 0 ? errno : 0;
	return NULL;
}

static int hw_is_on(struct hw *hw)
{
	if (hw->fake) return !hw->fake_off;
	return hw->kms && (hw->waking || hw->k.active);
}

/*
 * Output off while nothing is shown anew (idle, EINKD_IDLE_OFF_MS; also the sleep path): the bridge and the
 * display path cost about 20 mA with the scanout paused (docs/power-mainline.md "Awake budget"). The driver
 * finishes its queue first; the panel keeps its image and the driver its knowledge of it.
 */
static int hw_off(struct hw *hw)
{
	hw_join(hw);
	if (hw->fake) {
		if (!hw->fake_off) { hw->fake_off = 1; printf("output off\n"); fflush(stdout); }
		return 0;
	}
	if (!hw->kms || !hw->k.active) return 0;
	return kms_commit(&hw->k, 0, 0, 0, 0, 0, 0, 0);
}

static int hw_send(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect p)
{
	struct hw *hw = ctx;
	if (hw->fake) {
		if (hw->fake_off) { hw->fake_off = 0; printf("output on\n"); }
		if (hw->dump) {
			FILE *f = fopen(hw->dump, "wb");
			if (f) { fwrite(hw->screen, 1, (size_t)EINKD_W * EINKD_H, f); fclose(f); }
		}
		printf("update buf=%d mode=0x%x dither=%u area=(%d,%d)~(%d,%d)\n", buf, code, dither,
		       p.x0, p.y0, p.x1, p.y1);
		fflush(stdout);
		return 0;
	}
	if (hw->kms) {
		uint32_t fl = code & (CODE_FLASH | CODE_OWN_DITHER | CODE_CHANGED);
		code &= ~fl;
		int changed = (fl & CODE_CHANGED) && (hw->k.stock_max & KMS_STOCK_CHANGED);
		if ((fl & CODE_CHANGED) && !changed) { code = MODES[EINKD_HD].code; dither = MODES[EINKD_HD].dither; }
		int wf = kms_wf(code);
		/* changed pixels only: not a stock request, the area stays (kms_stock widens some modes to the screen) */
		uint64_t stock = changed ? KMS_STOCK_CHANGED : kms_stock(hw->k.P.stock != 0, code, dither, kms_ca, kms_af, &p);
		if (stock && !changed && (fl & CODE_FLASH)) stock |= 1ull << 20;
		if (stock && !changed && (fl & CODE_OWN_DITHER)) stock |= 1ull << 21;
		struct rect c = to_screen(p);
		hw_join(hw);
		if (!hw->k.active) {           /* after a sleep: output on first (nothing shown), then this update as it is */
			/* the clock's minute: the buffer has everything sent before (every update went through here) */
			if (!changed) kms_fill(hw->k.map, hw->k.pitch, hw->screen, SCREEN);
			if (kms_enable(&hw->k) < 0) return -1;
		}
		if (!hw->k.active || stock)    /* enabling commit: whole plane; stock: the driver dithers, true greys */
			kms_fill(hw->k.map, hw->k.pitch, hw->screen, hw->k.active ? c : SCREEN);
		else if ((wf == KWF_DU || wf == KWF_A2) && dither == 3)   /* as the stock driver (anti_flicker: not modelled) */
			kms_dither3(hw->k.map, hw->k.pitch, hw->screen, p);
		else
			kms_fill(hw->k.map, hw->k.pitch, hw->screen, c);
		return kms_commit(&hw->k, 1, wf, stock, c.x0, c.y0, c.x1, c.y1);
	}
	struct eink_update_config cfg = {
		.mode = code, .x0 = (uint32_t)p.x0, .y0 = (uint32_t)p.y0, .x1 = (uint32_t)p.x1,
		.y1 = (uint32_t)p.y1, .dither = dither, .fd = hw->fd[buf], .format = 1,
		.layer_w = PANEL_W, .layer_h = PANEL_H, .one = 1,
	};
	return ioctl(hw->disp, DISP_IOCTL_EINK_UPDATE, &cfg);
}

/* A repaint is likely (resume with an app that redraws, a touch): the output goes on (bridge, about 0.2 s;
 * nothing shown) in a thread, while the app reacts and draws; the update's commit then waits for the rest in
 * the kernel. Kernels without KMS_STOCK_KEEP and the first commit after the start: nothing, the update's own
 * commit enables the output. */
static void hw_wake(struct hw *hw)
{
	if (hw->fake) {
		if (hw->fake_off) { hw->fake_off = 0; printf("output on\n"); fflush(stdout); }
		return;
	}
	if (!hw->kms || hw->waking || hw->k.active) return;
	if (!hw->k.commits || !(hw->k.stock_max & KMS_STOCK_KEEP)) return;
	kms_fill(hw->k.map, hw->k.pitch, hw->screen, SCREEN);
	if (!pthread_create(&hw->wake_th, NULL, hw_wake_run, hw)) hw->waking = 1;
	else if (kms_enable(&hw->k) < 0) fprintf(stderr, "einkd: display on: %s\n", strerror(errno));
}

static int hw_open(struct hw *hw, int fake)
{
	memset(hw, 0, sizeof *hw);
	hw->fake = fake;
	hw->len = ((size_t)PANEL_W * PANEL_H + 4095) & ~(size_t)4095;
	if (!fake) {               /* mainline e-ink KMS driver first; EINKD_DRM= (empty) skips it */
		const char *dev = getenv("EINKD_DRM") ? getenv("EINKD_DRM") : "/dev/dri/card0";
		int r = *dev ? kms_open(&hw->k, dev, EINKD_W, EINKD_H) : 1;
		if (r < 0) return -1;
		hw->kms = r == 0;
	}
	if (fake || hw->kms) {     /* the panel logic keeps its two layer images in plain memory */
		hw->dump = fake ? getenv("EINKD_DUMP") : NULL;
		for (int i = 0; i < 2; i++)
			if (!(hw->map[i] = calloc(1, hw->len))) return -1;
		return 0;
	}
	if ((hw->ion = open("/dev/ion", O_RDWR | O_CLOEXEC)) < 0) { perror("einkd: /dev/ion"); return -1; }
	for (int i = 0; i < 2; i++) {
		struct ion_allocation_data al = { .len = hw->len, .align = 4096,
			.heap_id_mask = ION_HEAP_MASK, .flags = ION_FLAGS };
		if (ioctl(hw->ion, ION_IOC_ALLOC, &al) < 0) { perror("einkd: ION_IOC_ALLOC"); return -1; }
		struct ion_fd_data sh = { .handle = al.handle };
		if (ioctl(hw->ion, ION_IOC_SHARE, &sh) < 0) { perror("einkd: ION_IOC_SHARE"); return -1; }
		hw->handle[i] = al.handle;
		hw->fd[i] = sh.fd;
		hw->map[i] = mmap(NULL, hw->len, PROT_READ | PROT_WRITE, MAP_SHARED, sh.fd, 0);
		if (hw->map[i] == MAP_FAILED) { perror("einkd: mmap"); return -1; }
	}
	if ((hw->disp = open("/dev/mtk_disp_mgr", O_RDWR | O_CLOEXEC)) < 0) {
		perror("einkd: /dev/mtk_disp_mgr");
		return -1;
	}
	return 0;
}

/* ======================= main ======================= */

static volatile sig_atomic_t stop, shot;
static void on_signal(int sig) { (void)sig; stop = 1; }
static void on_shot(int sig) { (void)sig; shot = 1; }

/* SIGUSR1: the panel image (portrait, what the driver got last) as EINKD_SHOT (default /run/einkd/screen.pgm) */
static void write_shot(const uint8_t *scr)
{
	const char *path = getenv("EINKD_SHOT") ? getenv("EINKD_SHOT") : "/run/einkd/screen.pgm";
	char tmp[256];
	snprintf(tmp, sizeof tmp, "%s.new", path);
	FILE *f = fopen(tmp, "wb");
	if (!f) { fprintf(stderr, "einkd: shot %s: %s\n", tmp, strerror(errno)); return; }
	fprintf(f, "P5\n%d %d\n255\n", EINKD_W, EINKD_H);
	int ok = fwrite(scr, 1, (size_t)EINKD_W * EINKD_H, f) == (size_t)EINKD_W * EINKD_H;
	ok = fclose(f) == 0 && ok && rename(tmp, path) == 0;
	fprintf(stderr, "einkd: shot %s%s\n", path, ok ? "" : " failed");
}

static int listen_socket(const char *path)
{
	char dir[sizeof ((struct sockaddr_un *)0)->sun_path];
	snprintf(dir, sizeof dir, "%s", path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) { *slash = 0; mkdir(dir, 0755); }
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strncpy(a.sun_path, path, sizeof a.sun_path - 1);
	int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	unlink(path);
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 8) < 0) return -1;
	chmod(path, 0666);
	return s;
}

int main(int argc, char **argv)
{
	int profile = EINKD_PROF_DEFAULT, no_init = 0, verbose = 0, fake = 0, no_input = 0, bar_h = 64, ovl_h = 1100, c;
	const char *input = NULL;
	while ((c = getopt(argc, argv, "p:b:o:i:InvF")) != -1) {
		switch (c) {
		case 'p':
			if ((profile = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, optarg)) < 0) {
				fprintf(stderr, "einkd: unknown profile %s\n", optarg);
				return 2;
			}
			break;
		case 'b': bar_h = atoi(optarg); break;
		case 'o': ovl_h = atoi(optarg); break;
		case 'i': input = optarg; break;
		case 'I': no_input = 1; break;
		case 'n': no_init = 1; break;
		case 'v': verbose = 1; break;
		case 'F': fake = 1; break;
		default: fprintf(stderr, "usage: see source header\n"); return 2;
		}
	}
	if (bar_h < 16 || bar_h > EINKD_H / 4) { fprintf(stderr, "einkd: bar height 16..%d\n", EINKD_H / 4); return 2; }
	static uint8_t screen[EINKD_W * EINKD_H];
	memset(screen, 0xff, sizeof screen);
	struct hw hw;
	if (hw_open(&hw, fake) < 0) return 1;
	hw.screen = screen;

	static struct srv s;
	static uint8_t lbuf[EINKD_W * EINKD_H];   /* screen in landscape / upside down */
	state_init(&s.p, screen, hw.map[0], hw.map[1]);
	s.lbuf = lbuf;
	rot_set(&s, 0);
	s.p.send = hw_send;
	s.p.ctx = &hw;
	state_profile(&s.p, profile, NULL);
	s.p.verbose = verbose;
	s.p.regal_ok = hw.kms || access(REGAL_KEY, R_OK) == 0;   /* mainline: GLR16 from the file, no key */
	s.p.flash_ok = hw.kms && (hw.k.stock_max >> 20 & 1);
	s.p.own_ok = hw.kms && (hw.k.stock_max >> 21 & 1);
	{
		/* sleep screen: app = as the app sends it; a mode stored by CTL_SLEEP_MODE (prof_load) wins */
		int m = einkd_lookup(sleep_mode_names, 4, env_or("EINKD_SLEEP_MODE", "gc16"));
		s.p.sleep_mode = m >= 0 ? m : SLEEPMODE_GC16;
	}
	s.p.self_clean = hw.kms && !hw.k.P.stock;   /* the driver's stock pipeline cleans (clean passes) */
	s.bar = -1;
	s.bar_h = bar_h;
	s.ovl = -1;
	s.ovl_h = ovl_h >= 64 && ovl_h <= EINKD_H - bar_h ? ovl_h : 1100;
	const char *ctp = env_or("EINKD_COLOR_TABLE", BIGME_TABLE);
	if (bigme_table_load(ctp)) fprintf(stderr, "einkd: no colour table %s: colour enhance off\n", ctp);
	s.def_profile = profile;
	s.state_path = getenv("EINKD_STATE") && *getenv("EINKD_STATE") ? getenv("EINKD_STATE") : "/var/lib/einkd/policies";
	/* EINKD_ANTI_FLICKER: other file (tests) or "" = never; default the driver's switch (not with -F) */
	s.af_path = getenv("EINKD_ANTI_FLICKER") ? (*getenv("EINKD_ANTI_FLICKER") ? getenv("EINKD_ANTI_FLICKER") : NULL)
		    : fake || hw.kms ? NULL : "/sys/kernel/debug/eink_debug/anti_flicker";
	s.af_cur = -1;
	af_write(&s, s.p.pol.anti_flicker);
	s.ca_path = getenv("EINKD_CLEAN_A2") ? (*getenv("EINKD_CLEAN_A2") ? getenv("EINKD_CLEAN_A2") : NULL)
		    : fake || hw.kms ? NULL : "/sys/kernel/debug/eink_debug/clean_a2";
	s.ca_cur = -1;
	ca_write(&s, s.p.pol.auto_clean);
	s.idle_min = idle_load(env_or("EINKD_POWER_CONF", "/etc/b6-power.conf"));
	s.idle_unit = atoll(env_or("EINKD_IDLE_UNIT_MS", "60000"));
	if (s.idle_unit <= 0) s.idle_unit = 60000;
	s.last_input = now_ms();
	s.keys_path = env_or("EINKD_KEYS", "/etc/b6-keys.conf");
	keys_load(&s);
	s.sleep_dim = 1;
	s.sleep_blur = SLEEP_BLUR_DEFAULT;
	prof_load(&s);
	if (s.rot_saved) {                 /* stored rotation; the screen is white until the first compose */
		rot_set(&s, s.rot_saved);
		memset(s.scr, 0xff, (size_t)s.lw * s.lh);
	}
	s.sleep_ctl = s.clock_ctl = -1;
	clock_conf = env_or("EINKD_TIME_CONF", clock_conf);
	clock_font = env_or("EINKD_CLOCK_FONT", clock_font);
	clock_fake = getenv("EINKD_CLOCK_FILE");
	s.owner = -1;
	s.await = -1;
	s.sleep_held = s.sleep_draw = EMPTY;
	idle_off_ms = getenv("EINKD_IDLE_OFF_MS") ? atoll(getenv("EINKD_IDLE_OFF_MS")) : fake ? 0 : IDLE_OFF_MS;
	hw.fake_off = fake && idle_off_ms > 0;     /* as KMS: the output is off until the first update */
	if (getenv("EINKD_CLOCK_DOTS")) clock_dots_env = atoi(getenv("EINKD_CLOCK_DOTS")) != 0;
	if (getenv("EINKD_SLEEP_SETTLE_MS") && atoll(getenv("EINKD_SLEEP_SETTLE_MS")) > 0)
		sleep_settle_ms = atoll(getenv("EINKD_SLEEP_SETTLE_MS"));
	/* start value only: options stored by CTL_SLEEP_SCREEN (prof_load) win */
	if (!s.sleep_opt_stored)
		s.sleep_dim = !(getenv("EINKD_SLEEP_SCREEN") && !strcmp(getenv("EINKD_SLEEP_SCREEN"), "keep"));
	sleep_pic_load(getenv("EINKD_SLEEP_IMAGE") && *getenv("EINKD_SLEEP_IMAGE") ? getenv("EINKD_SLEEP_IMAGE")
											   : "/usr/share/b6/sleep.pam");
	s.shm_dir = getenv("EINKD_SHM_DIR") && *getenv("EINKD_SHM_DIR") ? getenv("EINKD_SHM_DIR") : "/dev/shm";
	for (int i = 0; i < MAXCL; i++) s.cl[i].fd = -1;
	for (int k = 0; k < SLOTS; k++) s.cur[k].id = s.sent[k].id = -1, s.zone[k] = -1;

	s.in_fd = no_input ? -1 : open_input(input, &s.keyzone);
	if (getenv("EINKD_KEYZONE") && *getenv("EINKD_KEYZONE")) s.keyzone = atoi(getenv("EINKD_KEYZONE"));
	if (!no_input && s.in_fd < 0)
		fprintf(stderr, "einkd: no touch input (%s)\n", input ? input : "fts_ts_b6 / generic ft5x06");
	else if (s.in_fd >= 0 && !input && ioctl(s.in_fd, EVIOCGRAB, 1) < 0)
		fprintf(stderr, "einkd: EVIOCGRAB: %s\n", strerror(errno));

	for (int k = 0; k < NKBD; k++) s.kbd_fd[k] = -1;
	s.kbd_watch = -1;
	if (!no_input && (!fake || getenv("EINKD_KBD"))) kbd_init(&s);   /* never the host's keyboard in tests */

	const char *path = einkd_sock_path();
	int ls = listen_socket(path);
	if (ls < 0) { perror("einkd: socket"); return 1; }
	fprintf(stderr, "einkd: ready, %s, profile %s, regal %s, bar %d px, soft-key zone %s, socket %s\n",
		fake ? "fake panel" : hw.kms ? "KMS backend" : "stock backend", einkd_profile_names[profile],
		s.p.regal_ok ? "on" : "off (no " REGAL_KEY ")", bar_h, s.keyzone ? "on" : "off", path);
	if (!no_init) panel_clean(&s.p, now_ms());
	/* The panel is cleared at once (the driver has to: its content is unknown after a boot); then nothing is
	 * shown until the first app and the status bar are there, and both appear in one update. */
	int start_hold_ms = atoi(env_or("EINKD_START_HOLD", "0"));
	if (start_hold_ms > 0) { s.start_hold = now_ms() + start_hold_ms; s.p.hold = 1; }
	static struct font fb_font;   /* power menu fallback (Q4); without it the buttons have no labels */
	const char *fp = env_or("EINKD_FONT", "/usr/share/einkd/font.psf");
	if (font_load(&fb_font, fp) == 0) s.font = &fb_font;
	else fprintf(stderr, "einkd: no font %s: power menu fallback without labels\n", fp);

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGUSR1, on_shot);
	/* Signals arrive only inside ppoll. With poll, a SIGTERM during the loop body (einkd recomposes as its
	 * clients go at shutdown) set stop, and the poll after it waited forever: every reboot and power-off took
	 * systemd's 90 s stop timeout (journal 2026-12-18). */
	sigset_t sigs, sigs_poll;
	sigemptyset(&sigs);
	sigaddset(&sigs, SIGTERM); sigaddset(&sigs, SIGINT); sigaddset(&sigs, SIGUSR1);
	sigprocmask(SIG_BLOCK, &sigs, &sigs_poll);
	sigdelset(&sigs_poll, SIGTERM); sigdelset(&sigs_poll, SIGINT); sigdelset(&sigs_poll, SIGUSR1);
	while (!stop) {
		if (shot) { shot = 0; write_shot(s.p.screen); }
		long long now = now_ms();
		if (s.wake_on) { s.wake_on = 0; hw_wake(&hw); s.last_touch = now; }   /* a redraw is coming: no idle off yet */
		if (s.start_hold) {
			int f = focused(&s), app = f >= 0 && s.cl[f].drawn;
			int bar = s.bar >= 0 && s.cl[s.bar].drawn;
			if (app && !bar && s.start_hold > now + START_BAR_MS)
				s.start_hold = now + START_BAR_MS;       /* the app is there: a little longer for the bar */
			if (now >= s.start_hold || s.sleep_phase != SLEEP_NONE || s.asleep || s.ovl_open || s.fb_open ||
			    (app && bar)) {
				s.start_hold = 0;
				if (!s.asleep) s.p.hold = 0;
				flush_pending(&s.p, now);
			}
		}
		long long next = tick(&s.p, now);
		if (s.start_hold && s.start_hold < next) next = s.start_hold;
		if (s.sleep_phase == SLEEP_WAIT_APP && now >= s.sleep_deadline) {
			fprintf(stderr, "einkd: no SLEEP_READY from the focused app, going on\n");
			sleep_settle(&s, now);
		}
		if (s.sleep_phase == SLEEP_SETTLE && s.p.last_flush + sleep_settle_ms > s.sleep_deadline)
			s.sleep_deadline = s.p.last_flush + sleep_settle_ms;   /* the app drew again */
		if (s.sleep_phase == SLEEP_SETTLE && rect_empty(s.p.pend) && now >= s.sleep_deadline) {
			s.asleep = s.p.hold = 1;
			if (hw.kms && hw_is_on(&hw)) { /* CRTC off: the driver shows what is queued, then rails off */
				long long t0 = now_ms();
				if (hw_off(&hw) < 0)
					fprintf(stderr, "einkd: display off: %s\n", strerror(errno));
				else if (s.p.verbose)
					fprintf(stderr, "einkd: display off after %lld ms\n", now_ms() - t0);
			}
			if (s.p.verbose) fprintf(stderr, "einkd: display off at %lld, last flush %lld\n", now, s.p.last_flush);
			sleep_finish(&s, 0);
		}
		if (s.clock_ctl >= 0) {         /* a clock update while asleep: on the panel when the output is off */
			if (s.asleep && hw_is_on(&hw) && hw_off(&hw) < 0)
				fprintf(stderr, "einkd: display off: %s\n", strerror(errno));
			if (s.cl[s.clock_ctl].fd >= 0) ctl_reply(&s.cl[s.clock_ctl], 0, s.clock_shown ? "shown" : "off");
			s.clock_ctl = -1;
		}
		if (s.sleep_phase != SLEEP_NONE && s.sleep_deadline < next) next = s.sleep_deadline;
		if (s.pw_wait) {
			if (now >= s.pw_wait) { fb_show(&s, now); next = now; }
			else if (s.pw_wait < next) next = s.pw_wait;
		}
		if (s.await >= 0) {
			if (now >= s.await_until) {
				s.cl[s.await].drawn = 1;         /* no frame in time: show what is there */
				compose_all(&s, now);
				next = now;                      /* queued after tick(): send it in the next pass */
			} else if (s.await_until < next) {
				next = s.await_until;
			}
		}
		if (s.idle_min > 0 && !s.asleep && s.sleep_phase == SLEEP_NONE) {
			long long due = s.last_input + s.idle_min * s.idle_unit;
			if (now >= due) {
				spawn(env_or("EINKD_AUTOSLEEP_CMD", "/usr/local/sbin/b6-suspend auto"));
				s.last_input = now;              /* not taken (USB): next try a period later */
				due = now + s.idle_min * s.idle_unit;
			}
			if (due < next) next = due;
		}
		if (idle_off_ms > 0 && !s.asleep && s.sleep_phase == SLEEP_NONE && hw_is_on(&hw) &&
		    rect_empty(s.p.pend) && s.await < 0 && !s.pw_wait && !count_fingers(s.sent)) {
			long long due = (s.p.last_flush > s.last_touch ? s.p.last_flush : s.last_touch) + idle_off_ms;
			if (now >= due) {
				long long t0 = now_ms();
				if (hw_off(&hw) < 0) fprintf(stderr, "einkd: idle output off: %s\n", strerror(errno));
				else if (s.p.verbose) fprintf(stderr, "einkd: idle output off (%lld ms)\n", now_ms() - t0);
			} else if (due < next) {
				next = due;
			}
		}
		int timeout = next == LLONG_MAX ? -1 : (int)(next - now < 0 ? 0 : next - now);

		struct pollfd pfd[MAXCL + 3 + NKBD];
		int map[MAXCL + 3 + NKBD], n = 0;
		pfd[n] = (struct pollfd){ ls, POLLIN, 0 }; map[n++] = -1;
		if (s.in_fd >= 0) { pfd[n] = (struct pollfd){ s.in_fd, POLLIN, 0 }; map[n++] = -2; }
		if (s.kbd_watch >= 0) { pfd[n] = (struct pollfd){ s.kbd_watch, POLLIN, 0 }; map[n++] = -3; }
		for (int i = 0; i < NKBD; i++)
			if (s.kbd_fd[i] >= 0) { pfd[n] = (struct pollfd){ s.kbd_fd[i], POLLIN, 0 }; map[n++] = -10 - i; }
		for (int i = 0; i < MAXCL; i++)
			if (s.cl[i].fd >= 0) { pfd[n] = (struct pollfd){ s.cl[i].fd, POLLIN, 0 }; map[n++] = i; }
		struct timespec pto = { timeout / 1000, (long)(timeout % 1000) * 1000000L };
		if (ppoll(pfd, (nfds_t)n, timeout < 0 ? NULL : &pto, &sigs_poll) < 0) {
			if (errno == EINTR) continue;
			perror("einkd: poll");
			break;
		}
		now = now_ms();
		for (int k = 0; k < n; k++) {
			if (!pfd[k].revents) continue;
			if (map[k] == -1) {
				int fd;
				while ((fd = accept4(ls, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
					int i;
					for (i = 0; i < MAXCL && s.cl[i].fd >= 0; i++) ;
					if (i == MAXCL) { fprintf(stderr, "einkd: too many clients\n"); close(fd); continue; }
					memset(&s.cl[i], 0, sizeof s.cl[i]);
					s.cl[i].fd = fd;
				}
			} else if (map[k] == -2) {
				read_input(&s, now);
			} else if (map[k] == -3) {
				kbd_changed(&s);
			} else if (map[k] <= -10) {
				kbd_read(&s, -10 - map[k], now);
			} else {
				int i = map[k];
				union einkd_msg m;
				ssize_t r = -1;
				while (s.cl[i].fd >= 0 && (r = recv(s.cl[i].fd, &m, sizeof m, 0)) != 0) {
					if (r < 0) {
						if (errno != EAGAIN && errno != EINTR) remove_client(&s, i, now);
						break;
					}
					on_message(&s, i, &m, r, now);
				}
				if (r == 0) remove_client(&s, i, now);
			}
		}
	}
	for (int i = 0; i < MAXCL; i++) {           /* no recomposition: the last image stays */
		if (s.cl[i].fd < 0) continue;
		close(s.cl[i].fd);
		if (s.cl[i].shm[0]) unlink(s.cl[i].shm);
	}
	hw_join(&hw);
	flush_pending(&s.p, now_ms());              /* nothing while asleep (hold) */
	unlink(path);
	fprintf(stderr, "einkd: stopped\n");
	return 0;
}

#else
/* ======================= self-test (host): panel logic, fake send ======================= */
#include <assert.h>

static struct { int n, buf; uint32_t code, dither; struct rect p; } sent;
static int fake_send(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect p)
{
	(void)ctx;
	sent.n++; sent.buf = buf; sent.code = code; sent.dither = dither; sent.p = p;
	return 0;
}

static void req(struct state *st, int mode, int x, int y, int w, int h, long long now)
{
	panel_request(st, mode, (struct rect){ x, y, x + w - 1, y + h - 1 }, now);
}

static int panel_matches_screen(struct state *st)
{
	for (int cy = 0; cy < EINKD_H; cy++)
		for (int cx = 0; cx < EINKD_W; cx++)
			if (st->buf[st->cur][(size_t)(PANEL_H - 1 - cx) * PANEL_W + cy] !=
			    st->screen[(size_t)cy * EINKD_W + cx])
				return 0;
	return 1;
}

int main(int argc, char **argv)
{
	static uint8_t screen[EINKD_W * EINKD_H], b0[PANEL_W * PANEL_H], b1[PANEL_W * PANEL_H];
	if (argc == 6 && !strcmp(argv[1], "bigme")) {   /* bigme TABLE|- CONTRAST BRIGHTNESS ENHANCE: vs Python */
		if (strcmp(argv[2], "-") && bigme_table_load(argv[2])) return 2;
		for (int c = 0; c < 256; c++)
			printf("%d%c", bigme_grey(c, atoi(argv[3]), atoi(argv[4]), atoi(argv[5])), c == 255 ? '\n' : ' ');
		return 0;
	}
	if (argc == 5 && !strcmp(argv[1], "dither3")) {   /* dither3 SCREEN.raw OUT.raw X0,Y0,X1,Y1 (layer): vs Python */
		static uint8_t out[EINKD_W * EINKD_H];
		struct rect p;
		FILE *f = fopen(argv[2], "rb");
		if (!f || fread(screen, 1, sizeof screen, f) != sizeof screen ||
		    sscanf(argv[4], "%d,%d,%d,%d", &p.x0, &p.y0, &p.x1, &p.y1) != 4) return 2;
		fclose(f);
		memcpy(out, screen, sizeof out);
		kms_dither3(out, EINKD_W, screen, p);
		f = fopen(argv[3], "wb");
		return !f || fwrite(out, 1, sizeof out, f) != sizeof out || fclose(f);
	}
	struct state st;
	long long t;
	memset(screen, 0xff, sizeof screen);
	state_init(&st, screen, b0, b1);
	st.send = fake_send;

	/* orientation: screen top-left -> layer (0, 1071); screen bottom-right -> layer (1447, 0) */
	struct rect p = to_panel((struct rect){ 10, 20, 19, 39 });
	assert(p.x0 == 20 && p.y0 == 1052 && p.x1 == 39 && p.y1 == 1061);

	/* KMS backend helpers: inverse rotation, waveform map, Bayer dither, soft-key zone */
	for (int i = 0; i < 3; i++) {
		struct rect c = i == 0 ? (struct rect){ 10, 20, 19, 39 } : i == 1 ? SCREEN : (struct rect){ 1071, 0, 1071, 1447 };
		struct rect b = to_screen(to_panel(c));
		assert(b.x0 == c.x0 && b.y0 == c.y0 && b.x1 == c.x1 && b.y1 == c.y1);
	}
	{       /* "eink stock" values: code | dither << 8 | clean << 16 | af << 17; Fast/Extreme + clean: whole layer */
		struct rect p = { 10, 20, 30, 40 }, q = p;
		assert(kms_stock(1, 0xb3, 3, 1, 1, &p) == (0xb3 | 3 << 8 | 1 << 16 | 1 << 17));
		assert(p.x0 == 0 && p.y0 == 0 && p.x1 == PANEL_W - 1 && p.y1 == PANEL_H - 1);
		p = q;
		assert(kms_stock(1, 0xb2, 3, 0, 1, &p) == (0xb2 | 3 << 8 | 1 << 17) && p.x1 == 30);   /* no clean: partial */
		assert(kms_stock(1, 0xb1, 4, 1, 0, &p) == (0xb1 | 4 << 8 | 1 << 16) && p.x1 == 30);   /* HD stays partial */
		assert(kms_stock(0, 0xb1, 4, 1, 0, &p) == 0 && kms_stock(1, CODE_SELF_CLEAN, 0, 1, 0, &p) == 0);
	}
	assert(kms_wf(0xb2) == KWF_DU && kms_wf(0xb3) == KWF_A2 && kms_wf(0xb1) == KWF_GC16 &&
	       kms_wf(0xb4) == KWF_GLR16 && kms_wf(0x04) == KWF_GC16 && kms_wf(CODE_SELF_CLEAN) == KWF_GL16);
	{
		/* stock dither 3: black stays 0, white becomes 240, grey 128 about half white; only the area is written
		 * (layer area x 100..163 = screen rows, y 500..563 = screen columns 508..571) */
		static uint8_t src[EINKD_W * EINKD_H], dst[EINKD_W * EINKD_H];
		for (int y = 0; y < EINKD_H; y++)
			for (int x = 0; x < EINKD_W; x++) src[y * EINKD_W + x] = (uint8_t)(x < 540 ? (y & 1 ? 0 : 255) : 128);
		memset(dst, 0x55, sizeof dst);
		struct rect p = { 100, 500, 163, 563 }, c = to_screen(p);
		assert(c.x0 == 508 && c.x1 == 571 && c.y0 == 100 && c.y1 == 163);
		kms_dither3(dst, EINKD_W, src, p);
		int white = 0, grey = 0;
		for (int y = 0; y < EINKD_H; y++)
			for (int x = 0; x < EINKD_W; x++) {
				uint8_t d = dst[y * EINKD_W + x], v = src[y * EINKD_W + x];
				if (x < c.x0 || x > c.x1 || y < c.y0 || y > c.y1) { assert(d == 0x55); continue; }
				assert(d == 0 || d == 240);
				if (v != 128) assert(d == (v ? 240 : 0));
				else { grey++; white += d == 240; }
			}
		assert(grey == 64 * 32 && white > grey * 2 / 5 && white < grey * 3 / 5);
		kms_fill(dst, EINKD_W, src, (struct rect){ 600, 0, 603, 3 });
		assert(dst[601] == 128);                                                          /* no dither: true grey */
	}
	{       /* keyboard layouts */
		static const struct { int l, code, mods; const char *want; } K[] = {
			{ 0, KEY_Y, 0, "y" }, { 0, KEY_Y, EINKD_MOD_SHIFT, "Y" }, { 0, KEY_Y, EINKD_MOD_CAPS, "Y" },
			{ 0, KEY_Y, EINKD_MOD_CAPS | EINKD_MOD_SHIFT, "y" }, { 0, KEY_2, EINKD_MOD_SHIFT, "@" },
			{ 0, KEY_2, EINKD_MOD_CAPS, "2" }, { 0, KEY_GRAVE, EINKD_MOD_SHIFT, "~" }, { 0, KEY_APOSTROPHE, 0, "'" },
			{ 0, KEY_SLASH, EINKD_MOD_SHIFT, "?" }, { 0, KEY_BACKSLASH, EINKD_MOD_SHIFT, "|" }, { 0, KEY_EQUAL, 0, "=" },
			{ 0, KEY_SPACE, 0, " " }, { 0, KEY_ENTER, 0, "" }, { 0, KEY_BACKSPACE, 0, "" }, { 0, KEY_LEFTCTRL, 0, "" },
			{ 0, KEY_F1, 0, "" }, { 0, KEY_LEFTSHIFT, 0, "" }, { 0, KEY_KP5, 0, "5" }, { 0, KEY_KPDOT, 0, "." },
			{ 0, KEY_NUMLOCK, 0, "" }, { 0, KEY_LEFTALT, 0, "" }, { 0, KEY_CAPSLOCK, 0, "" }, { 0, KEY_C, EINKD_MOD_CTRL, "c" },
			{ 1, KEY_Y, 0, "z" }, { 1, KEY_Z, 0, "y" }, { 1, KEY_SEMICOLON, 0, "ö" }, { 1, KEY_SEMICOLON, EINKD_MOD_CAPS, "Ö" },
			{ 1, KEY_MINUS, 0, "ß" }, { 1, KEY_MINUS, EINKD_MOD_CAPS, "ß" }, { 1, KEY_MINUS, EINKD_MOD_SHIFT, "?" },
			{ 1, KEY_Q, EINKD_MOD_ALTGR, "@" }, { 1, KEY_E, EINKD_MOD_ALTGR, "€" }, { 1, KEY_W, EINKD_MOD_ALTGR, "" },
			{ 1, KEY_7, EINKD_MOD_ALTGR, "{" }, { 1, KEY_0, EINKD_MOD_ALTGR, "}" }, { 1, KEY_MINUS, EINKD_MOD_ALTGR, "\\" },
			{ 1, KEY_RIGHTBRACE, EINKD_MOD_ALTGR, "~" }, { 1, KEY_M, EINKD_MOD_ALTGR, "µ" }, { 1, KEY_3, EINKD_MOD_SHIFT, "§" },
			{ 1, KEY_102ND, EINKD_MOD_ALTGR, "|" }, { 1, KEY_KPDOT, 0, "," }, { 1, KEY_A, EINKD_MOD_ALTGR, "" },
		};
		for (size_t i = 0; i < sizeof K / sizeof K[0]; i++) {
			char x[8];
			key_text(K[i].l, K[i].code, K[i].mods, x);
			if (strcmp(x, K[i].want)) fprintf(stderr, "layout %d key %d mods %d: \"%s\"\n", K[i].l, K[i].code, K[i].mods, x);
			assert(!strcmp(x, K[i].want));
		}
		assert(layout_find("de") == 1 && layout_find("fr") < 0);
	}
	assert(keyzone_key(0) == 0 && keyzone_key(160) == 0 && keyzone_key(352) == 1 && keyzone_key(562) == 2 &&
	       keyzone_key(739) == 3 && keyzone_key(970) == 4 && keyzone_key(1071) == 4 && keyzone_key(255) == 0 &&
	       keyzone_key(256) == 1);
	screen[0] = 1;
	screen[(size_t)(EINKD_H - 1) * EINKD_W + EINKD_W - 1] = 2;
	panel_clean(&st, 0);
	assert(sent.n == 1 && sent.code == 0x04);
	assert(st.buf[st.cur][(size_t)(PANEL_H - 1) * PANEL_W + 0] == 1);
	assert(st.buf[st.cur][PANEL_W - 1] == 2);

	/* coalescing: two auto (= fast) requests 5 ms apart -> one update with the union */
	sent.n = 0;
	req(&st, EINKD_AUTO, 0, 0, 10, 10, 2000);
	req(&st, EINKD_AUTO, 100, 200, 10, 10, 2005);
	assert(tick(&st, 2010) == 2025 && sent.n == 0);
	tick(&st, 2025);
	assert(sent.n == 1 && sent.code == 0xb2 && sent.dither == 3);
	p = to_panel((struct rect){ 0, 0, 109, 209 });
	assert(sent.p.x0 == p.x0 && sent.p.y0 == p.y0 && sent.p.x1 == p.x1 && sent.p.y1 == p.y1);

	/* a different mode flushes the pending one first */
	sent.n = 0;
	req(&st, EINKD_FAST, 0, 0, 5, 5, 2100);
	req(&st, EINKD_HD, 0, 0, 5, 5, 2101);
	assert(sent.n == 1 && sent.code == 0xb2);
	tick(&st, 2200);
	assert(sent.n == 2 && sent.code == 0xb1 && sent.dither == 4);

	/* REGAL without key falls back to HD */
	req(&st, EINKD_REGAL, 0, 0, 5, 5, 2300);
	tick(&st, 2400);
	assert(sent.code == 0xb1);
	st.regal_ok = 1;
	req(&st, EINKD_REGAL, 0, 0, 5, 5, 2410);
	tick(&st, 2500);
	assert(sent.code == 0xb4 && sent.dither == 0);

	/* mainline request flags: a GC16 in a grey content mode is one request (flash + mode); the sleep screen is
	 * one GC16 with its own dither 4, or a flash + HD / REGAL; without the flags two updates as before */
	{
		int km = st.pol.mode, kd = st.pol.dither;
		st.pol.mode = EINKD_HD; st.pol.dither = 0;
		st.flash_ok = 1; sent.n = 0;
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2510); flush_pending(&st, 2520);
		assert(sent.n == 1 && sent.code == (0xb1 | CODE_FLASH) && sent.dither == 4 && rect_empty(st.follow));
		st.pol.mode = EINKD_FAST;
		st.sleeping = 1; st.sleep_mode = SLEEPMODE_GC16; st.own_ok = 1; sent.n = 0;
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2530); flush_pending(&st, 2540);
		assert(sent.n == 1 && sent.code == (0x04 | CODE_OWN_DITHER) && sent.dither == 4);
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2542); flush_pending(&st, 2544);   /* the same again: not sent */
		req(&st, EINKD_GC16, 1, 1, 2, 2, 2545); flush_pending(&st, 2546);   /* nor a part of it */
		assert(sent.n == 1 && rect_empty(st.pend) && rect_empty(st.follow));
		screen[2 * EINKD_W + 2] ^= 0x80;                  /* changed content is sent */
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2547); flush_pending(&st, 2548);
		assert(sent.n == 2 && sent.code == (0x04 | CODE_OWN_DITHER));
		screen[2 * EINKD_W + 2] ^= 0x80;
		st.sleep_rect = EMPTY;
		st.own_ok = st.flash_ok = 0; sent.n = 0;          /* older kernel: GC16, then an HD pass */
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2550); flush_pending(&st, 2560);
		assert(sent.n == 2 && sent.code == 0xb1 && sent.dither == 4);
		st.sleep_rect = EMPTY;
		st.sleep_mode = SLEEPMODE_REGAL; st.flash_ok = 1; sent.n = 0;
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2570); flush_pending(&st, 2580);
		assert(sent.n == 1 && sent.code == (0xb4 | CODE_FLASH) && sent.dither == 0);
		st.sleep_rect = EMPTY;
		st.sleep_mode = SLEEPMODE_APP; sent.n = 0;        /* app: as sent (Fast: no follow-up) */
		req(&st, EINKD_GC16, 0, 0, 5, 5, 2585); flush_pending(&st, 2590);
		assert(sent.n == 1 && sent.code == 0x04);
		st.sleeping = st.flash_ok = 0; st.sleep_mode = SLEEPMODE_GC16;
		st.pol.mode = km; st.pol.dither = kd;
		st.dirty = st.fastdirty = EMPTY; st.since_clean = st.clean_due = 0;
	}

	/* no delayed GC16 (Bigme's auto clean is the driver's clean_a2) */
	sent.n = 0;
	assert(tick(&st, 2600) == LLONG_MAX && tick(&st, 9000) == LLONG_MAX && sent.n == 0);

	/* hold (asleep): requests queue up, nothing is sent; after release one update */
	sent.n = 0;
	st.hold = 1;
	req(&st, EINKD_FAST, 0, 0, 5, 5, 9100);
	req(&st, EINKD_GC16, 50, 50, 5, 5, 9101);
	assert(tick(&st, 20000) == LLONG_MAX && sent.n == 0);
	st.hold = 0;
	tick(&st, 20001);
	assert(sent.n == 1 && sent.code == 0x04);

	/* comic profile: no delayed clean */
	state_profile(&st, EINKD_PROF_COMIC, NULL);
	req(&st, EINKD_AUTO, 0, 0, 5, 5, 40000);
	tick(&st, 40100);
	assert(sent.code == 0xb4 && tick(&st, 50000) == LLONG_MAX);

	/* clean_every 3 (magazine values), counted as Bigme: only updates >= 40 % of the screen and
	 * >= 800 ms apart; the 3rd is followed by GC16 of the dirty union, then the mode again */
	struct policy pol = PRESETS[EINKD_PROF_MAGAZINE];
	pol.clean_every = 3;
	state_profile(&st, EINKD_PROF_CUSTOM, &pol);
	t = 41000;
	req(&st, EINKD_AUTO, 0, 0, 500, 500, t);             /* 17 %: a menu, not counted */
	tick(&st, t + 50);
	assert(st.since_clean == 0);
	t += 1000;
	for (int i = 0; i < 2; i++) {
		sent.n = 0;
		req(&st, EINKD_AUTO, 0, 0, EINKD_W, EINKD_H, t);
		tick(&st, t + 50);
		assert(sent.n == 1 && sent.code == 0xb1 && st.since_clean == i + 1);
		req(&st, EINKD_AUTO, 0, 0, EINKD_W, EINKD_H, t + 300);   /* < 800 ms later: not counted */
		tick(&st, t + 350);
		assert(st.since_clean == i + 1);
		t += 1000;
	}
	sent.n = 0;
	req(&st, EINKD_AUTO, 0, 0, EINKD_W, 700, t);         /* 48 % */
	tick(&st, t + 50);                        /* 3rd update, then the clean in the same tick */
	assert(sent.n == 3 && sent.code == 0xb1 && st.since_clean == 0 && rect_empty(st.dirty));
	assert(tick(&st, t + 5000) == LLONG_MAX);

	/* image settings: identity at 0, black/white points, contrast around 128, brightness keeps ends */
	{
		uint8_t l[256];
		struct policy q = PRESETS[EINKD_PROF_DEFAULT];
		assert(!policy_lut(&q, l) && l[0] == 0 && l[128] == 128 && l[255] == 255);
		q.dark = 100;                                     /* black point 150 */
		assert(policy_lut(&q, l) && l[150] == 0 && l[255] == 255 && l[200] > 100);
		q.dark = 0; q.bleach = 100;                       /* white point 105 */
		assert(policy_lut(&q, l) && l[105] == 255 && l[0] == 0);
		q.bleach = 0; q.contrast = 60;                    /* Bigme's shader (tools/bigme_image.py) */
		assert(policy_lut(&q, l) && l[100] == 71 && l[128] == 90 && l[160] == 113 && l[255] == 255);
		q.contrast = 0; q.color_enhance = 80;             /* no colour table loaded: off */
		assert(!policy_lut(&q, l));
		q.color_enhance = 0;
		q.contrast = -100;                                /* flat */
		policy_lut(&q, l);
		assert(l[0] == 128 && l[255] == 128);
		q.contrast = 0; q.brightness = 100;
		assert(policy_lut(&q, l) && l[0] == 0 && l[255] == 255 && l[128] > 180);
		q.brightness = -100;
		policy_lut(&q, l);
		assert(l[0] == 0 && l[255] == 255 && l[128] < 70);
		for (int v = 1; v < 256; v++) assert(l[v] >= l[v - 1]);
	}

	/* scroll: content and fast frames in EXTREME while scrolling; after release only fast frames for
	 * SCROLL_TAIL_MS, then the area once in the app's mode (fast here), not counted as an app update */
	pol = PRESETS[EINKD_PROF_DEFAULT];
	pol.auto_clean = 0;
	state_profile(&st, EINKD_PROF_CUSTOM, &pol);
	t = 45000;
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_PARTIAL, t) == EINKD_FAST);
	st.scrolling = 1;
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_PARTIAL, t) == EINKD_EXTREME);
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_FAST, t) == EINKD_EXTREME);
	st.scrolled = (struct rect){ 0, 0, 99, 99 };
	assert(tick(&st, t) == LLONG_MAX);        /* finger still down: nothing */
	st.scrolling = 0;
	st.scroll_end = t + 100;
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_FAST, t + 300) == EINKD_EXTREME);
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_PARTIAL, t + 300) == EINKD_FAST);   /* swiped page */
	assert(tick(&st, t + 300) == t + 100 + SCROLL_TAIL_MS);
	sent.n = 0;
	st.since_clean = 0;
	tick(&st, t + 100 + SCROLL_TAIL_MS);
	assert(sent.n == 1 && sent.code == 0xb2 && rect_empty(st.scrolled) && st.since_clean == 0);
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_FAST, t + 100 + SCROLL_TAIL_MS) == EINKD_FAST);
	state_profile(&st, EINKD_PROF_COMIC, NULL);   /* comic: GC16, then REGAL */
	st.scrolled = (struct rect){ 0, 0, 99, 99 };
	sent.n = 0;
	tick(&st, t + 10000);
	assert(sent.n == 2 && sent.code == 0xb4 && rect_empty(st.scrolled));
	state_profile(&st, EINKD_PROF_MAGAZINE, NULL);   /* magazine: GC16, then HD */
	st.scrolled = (struct rect){ 0, 0, 99, 99 };
	sent.n = 0;
	tick(&st, t + 10000);
	assert(sent.n == 2 && sent.code == 0xb1 && rect_empty(st.scrolled));
	/* GC16 rects arriving together (a redrawn list: rows, page label, button) in a gray content mode:
	 * one GC16 of their union, then one REGAL of it, not GC16/REGAL per rect */
	state_profile(&st, EINKD_PROF_COMIC, NULL);
	sent.n = 0;
	panel_request(&st, EINKD_GC16, (struct rect){ 42, 193, 251, 249 }, t + 20000);
	panel_request(&st, EINKD_GC16, (struct rect){ 42, 293, 215, 349 }, t + 20005);
	panel_request(&st, EINKD_GC16, (struct rect){ 478, 1201, 594, 1257 }, t + 20010);
	assert(sent.n == 0);
	tick(&st, t + 20010 + COALESCE_MS);
	assert(sent.n == 2 && sent.code == 0xb4 && rect_empty(st.follow) && rect_empty(st.pend));
	{
		struct rect u = to_panel((struct rect){ 42, 193, 594, 1257 });
		assert(sent.p.x0 == u.x0 && sent.p.y0 == u.y0 && sent.p.x1 == u.x1 && sent.p.y1 == u.y1);
	}
	state_profile(&st, EINKD_PROF_VIDEO, NULL);   /* video: no redraw after scrolling */
	st.scrolled = (struct rect){ 0, 0, 99, 99 };
	sent.n = 0;
	tick(&st, t + 10000);
	assert(sent.n == 0 && rect_empty(st.scrolled));
	pol.scroll = 0;                           /* without the policy flag: never */
	state_profile(&st, EINKD_PROF_CUSTOM, &pol);
	st.scrolling = 1;
	assert(scroll_mode(&st, EINKD_FAST, EINKD_RF_PARTIAL, t) == EINKD_FAST && st.scrolling == 1);
	state_profile(&st, EINKD_PROF_CUSTOM, &pol);
	assert(st.scrolling == 0);

	/* DU/A2: distant rects are not merged into their bounding box; near ones are */
	state_profile(&st, EINKD_PROF_DEFAULT, NULL);
	t = 50000;
	tick(&st, t);
	tick(&st, t + 5000);
	sent.n = 0;
	req(&st, EINKD_AUTO, 30, 300, 800, 50, t + 6000);       /* text field */
	req(&st, EINKD_AUTO, 10, 940, 110, 100, t + 6005);      /* a key 600 px below */
	assert(sent.n == 1);
	p = to_panel((struct rect){ 30, 300, 829, 349 });
	assert(sent.p.x0 == p.x0 && sent.p.y0 == p.y0 && sent.p.x1 == p.x1 && sent.p.y1 == p.y1);
	tick(&st, t + 6100);
	assert(sent.n == 2);
	p = to_panel((struct rect){ 10, 940, 119, 1039 });
	assert(sent.p.x0 == p.x0 && sent.p.y0 == p.y0 && sent.p.x1 == p.x1 && sent.p.y1 == p.y1);
	req(&st, EINKD_AUTO, 10, 940, 110, 100, t + 7000);
	req(&st, EINKD_AUTO, 120, 940, 110, 100, t + 7005);     /* the next key: merged */
	tick(&st, t + 7100);
	assert(sent.n == 3);

	/* double buffering: after any sequence, the last buffer equals the rotated screen */
	state_profile(&st, EINKD_PROF_VIDEO, NULL);
	srand(1);
	t = 60000;
	for (int i = 0; i < 300; i++) {
		int x = rand() % EINKD_W, y = rand() % EINKD_H, w = 1 + rand() % 300, h = 1 + rand() % 300;
		struct rect r = rect_clip((struct rect){ x, y, x + w - 1, y + h - 1 }, SCREEN);
		uint8_t v = (uint8_t)rand();
		for (int yy = r.y0; yy <= r.y1; yy++)
			memset(screen + (size_t)yy * EINKD_W + r.x0, v, (size_t)(r.x1 - r.x0 + 1));
		req(&st, 1 + rand() % (EINKD_NMODES - 1), x, y, w, h, t);
		t += rand() % 50;
		tick(&st, t);
		if (rand() % 4 == 0) { t += 200; tick(&st, t); }
	}
	t += 5000;
	tick(&st, t);
	tick(&st, t + 5000);
	assert(rect_empty(st.pend) && panel_matches_screen(&st));

	/* bad modes are ignored */
	int before = sent.n;
	req(&st, 99, 0, 0, 5, 5, t + 6000);
	tick(&st, t + 7000);
	assert(sent.n == before);

	/* self clean (KMS backend): FAST areas get one GL16 clean after AUTOCLEAN_MS without an update */
	state_profile(&st, EINKD_PROF_DEFAULT, NULL);
	st.self_clean = 1;
	t += 10000;
	tick(&st, t);
	sent.n = 0;
	req(&st, EINKD_AUTO, 0, 100, 50, 30, t);
	tick(&st, t + COALESCE_MS);                       /* DU */
	assert(sent.n == 1 && sent.code == 0xb2);
	req(&st, EINKD_AUTO, 500, 900, 20, 20, t + 200);  /* typing on: the clean waits */
	assert(tick(&st, t + 200 + COALESCE_MS) == t + 200 + COALESCE_MS + AUTOCLEAN_MS && sent.n == 2);
	assert(tick(&st, t + 500) == t + 220 + AUTOCLEAN_MS && sent.n == 2);
	tick(&st, t + 220 + AUTOCLEAN_MS);
	p = to_panel((struct rect){ 0, 100, 519, 919 });  /* union of both, one update, no dither */
	assert(sent.n == 3 && sent.code == CODE_SELF_CLEAN && sent.dither == 0 && kms_wf(sent.code) == KWF_GL16);
	assert(sent.p.x0 == p.x0 && sent.p.y0 == p.y0 && sent.p.x1 == p.x1 && sent.p.y1 == p.y1);
	assert(tick(&st, t + 5000) == LLONG_MAX && sent.n == 3);   /* once */
	/* a GC16 over the area makes the clean unnecessary */
	req(&st, EINKD_AUTO, 0, 0, 10, 10, t + 6000);
	tick(&st, t + 6000 + COALESCE_MS);
	panel_clean(&st, t + 6100);
	int nc = sent.n;
	tick(&st, t + 8000);
	assert(sent.n == nc);
	/* no clean with auto_clean off, without self_clean (stock: the driver cleans), or while going to sleep */
	for (int k = 0; k < 3; k++) {
		st.pol.auto_clean = k != 0;
		st.self_clean = k != 1;
		st.noclean = k == 2;
		req(&st, EINKD_AUTO, 0, 0, 10, 10, t + 9000 + k * 2000);
		tick(&st, t + 9000 + k * 2000 + COALESCE_MS);
		nc = sent.n;
		tick(&st, t + 10000 + k * 2000);
		assert(sent.n == nc && sent.code == 0xb2);
		st.fastdirty = EMPTY;
	}
	st.noclean = 0;

	printf("einkd logic self-test OK\n");
	return 0;
}
#endif
