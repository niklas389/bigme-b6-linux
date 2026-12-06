/*
 * einkd: e-ink display service for the Bigme B6 on the stock kernel.
 *
 * Clients draw into a shared portrait canvas (einkd.h) and send update requests over a datagram
 * socket. einkd merges requests that arrive close together, rotates the region into one of two
 * ION buffers (landscape driver layer) and sends one update ioctl to the stock driver. Two
 * alternating buffers keep a queued update's data stable while the next one is prepared. After a
 * pause it sends a GC16 update over everything drawn in a fast mode since the last clean (like
 * Bigme's hwcomposer "delay clean"). The kernel does waveform, VCOM and panel power; einkd never
 * touches the PMIC or panel timing.
 *
 * Usage: einkd [-p profile] [-n] [-k] [-v] [-F]
 *   -p  start profile (default, magazine, comic, video)
 *   -n  no full GC16 update at start
 *   -k  keep the canvas content (default: fill white)
 *   -v  log every update to stderr
 *   -F  fake hardware: malloc buffers, print updates to stdout (host tests)
 * Build: einkd/build.sh. Self-test: tools/tests/test_einkd.py (compiles with -DEINKD_SELFTEST).
 */
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>

#include "eink_hw.h"
#include "einkd.h"

_Static_assert(EINKD_W == PANEL_H && EINKD_H == PANEL_W, "canvas is the rotated panel layer");

#define COALESCE_MS 20      /* send once no request arrived for this long ... */
#define MAXLAT_MS   100     /* ... or the oldest pending request is this old */
#define REGAL_KEY   "/vendor/system/eink_key"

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

static int rect_contains(struct rect outer, struct rect in)
{
	return rect_empty(in) || (in.x0 >= outer.x0 && in.y0 >= outer.y0 &&
				  in.x1 <= outer.x1 && in.y1 <= outer.y1);
}

/* Canvas rect from a request; w = h = 0 means full screen. Clipped to the canvas. */
static struct rect rect_from_req(int x, int y, int w, int h)
{
	if (w == 0 && h == 0)
		return (struct rect){ 0, 0, EINKD_W - 1, EINKD_H - 1 };
	struct rect r = { x, y, x + w - 1, y + h - 1 };
	if (r.x0 < 0) r.x0 = 0;
	if (r.y0 < 0) r.y0 = 0;
	if (r.x1 > EINKD_W - 1) r.x1 = EINKD_W - 1;
	if (r.y1 > EINKD_H - 1) r.y1 = EINKD_H - 1;
	return r;
}

/* Canvas (cx, cy) -> layer (px, py) = (cy, PANEL_H-1-cx); see docs/eink-driver.md (orientation). */
static struct rect to_panel(struct rect c)
{
	if (rect_empty(c)) return EMPTY;
	return (struct rect){ c.y0, PANEL_H - 1 - c.x1, c.y1, PANEL_H - 1 - c.x0 };
}

static void copy_rotated(uint8_t *dst, const uint8_t *canvas, struct rect c)
{
	for (int cy = c.y0; cy <= c.y1; cy++) {
		const uint8_t *src = canvas + (size_t)cy * EINKD_W;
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

/* Driver code + dither per mode, as Bigme's hwcomposer sends them (docs/eink-driver.md). */
static const struct { uint32_t code, dither; } MODES[EINKD_NMODES] = {
	[EINKD_FAST]    = { 0xb2, 3 },   /* kernel -> DU */
	[EINKD_EXTREME] = { 0xb3, 3 },   /* kernel -> A2 */
	[EINKD_HD]      = { 0xb1, 4 },   /* kernel -> 0x21 */
	[EINKD_REGAL]   = { 0xb4, 0 },   /* kernel -> GLR16, needs eink_key */
	[EINKD_GC16]    = { 0x04, 0 },
};
/* Profile: mode for "auto" requests, delayed GC16 clean after this many ms (0 = off). */
static const struct { int mode, clean_ms; } PROFILES[EINKD_NPROFILES] = {
	[EINKD_PROF_DEFAULT]  = { EINKD_FAST, 2000 },
	[EINKD_PROF_MAGAZINE] = { EINKD_HD, 2000 },
	[EINKD_PROF_COMIC]    = { EINKD_REGAL, 0 },
	[EINKD_PROF_VIDEO]    = { EINKD_EXTREME, 3000 },
};

typedef int (*send_fn)(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect panel);

struct state {
	uint8_t *canvas;           /* EINKD_W x EINKD_H */
	uint8_t *buf[2];           /* PANEL_W x PANEL_H, both always hold what was sent last */
	int cur;                   /* buffer of the last update */
	struct rect last_sent;     /* layer rect of the last update */
	int pend_mode;
	struct rect pend;          /* canvas rect waiting to be sent */
	long long pend_first, pend_last, last_flush;
	struct rect dirty;         /* canvas rect drawn in non-GC16 modes since the last clean */
	int profile, regal_ok, verbose;
	send_fn send;
	void *ctx;
};

static void flush(struct state *st, int mode, struct rect c)
{
	if (mode == EINKD_REGAL && !st->regal_ok)
		mode = EINKD_HD;                /* no key: the kernel would refuse REGAL */
	int t = st->cur ^ 1;
	copy_panel(st->buf[t], st->buf[st->cur], st->last_sent);   /* bring t up to date */
	copy_rotated(st->buf[t], st->canvas, c);
	struct rect p = to_panel(c);
	if (st->verbose)
		fprintf(stderr, "einkd: %s buf=%d canvas=(%d,%d)-(%d,%d)\n", einkd_mode_names[mode], t,
			c.x0, c.y0, c.x1, c.y1);
	if (st->send(st->ctx, t, MODES[mode].code, MODES[mode].dither, p) < 0)
		fprintf(stderr, "einkd: update failed: %s\n", strerror(errno));
	st->cur = t;
	st->last_sent = p;
}

static void flush_pending(struct state *st, long long now)
{
	if (rect_empty(st->pend)) return;
	flush(st, st->pend_mode, st->pend);
	if (st->pend_mode == EINKD_GC16) {
		if (rect_contains(st->pend, st->dirty)) st->dirty = EMPTY;
	} else {
		st->dirty = rect_union(st->dirty, st->pend);
	}
	st->pend = EMPTY;
	st->last_flush = now;
}

static void handle(struct state *st, const struct einkd_msg *m, long long now)
{
	switch (m->op) {
	case EINKD_OP_UPDATE: {
		int mode = m->arg == EINKD_AUTO ? PROFILES[st->profile].mode : m->arg;
		if (mode <= EINKD_AUTO || mode >= EINKD_NMODES) {
			fprintf(stderr, "einkd: bad mode %u\n", m->arg);
			return;
		}
		struct rect r = rect_from_req(m->x, m->y, m->w, m->h);
		if (rect_empty(r)) return;
		if (!rect_empty(st->pend) && st->pend_mode != mode)
			flush_pending(st, now);
		if (rect_empty(st->pend)) st->pend_first = now;
		st->pend_mode = mode;
		st->pend = rect_union(st->pend, r);
		st->pend_last = now;
		break;
	}
	case EINKD_OP_PROFILE:
		if (m->arg >= EINKD_NPROFILES) {
			fprintf(stderr, "einkd: bad profile %u\n", m->arg);
			return;
		}
		flush_pending(st, now);
		st->profile = m->arg;
		fprintf(stderr, "einkd: profile %s\n", einkd_profile_names[st->profile]);
		break;
	case EINKD_OP_CLEAN:
		flush_pending(st, now);
		st->pend_mode = EINKD_GC16;
		st->pend = rect_from_req(0, 0, 0, 0);
		flush_pending(st, now);
		st->dirty = EMPTY;
		break;
	default:
		fprintf(stderr, "einkd: bad op %u\n", m->op);
	}
}

/* Run due work; returns the next deadline (LLONG_MAX = none). */
static long long tick(struct state *st, long long now)
{
	if (!rect_empty(st->pend)) {
		if (now - st->pend_last >= COALESCE_MS || now - st->pend_first >= MAXLAT_MS)
			flush_pending(st, now);
		else {
			long long a = st->pend_last + COALESCE_MS, b = st->pend_first + MAXLAT_MS;
			return a < b ? a : b;
		}
	}
	int clean_ms = PROFILES[st->profile].clean_ms;
	if (clean_ms && !rect_empty(st->dirty)) {
		if (now - st->last_flush >= clean_ms) {
			st->pend_mode = EINKD_GC16;
			st->pend = st->dirty;
			flush_pending(st, now);
			st->dirty = EMPTY;
		} else {
			return st->last_flush + clean_ms;
		}
	}
	return LLONG_MAX;
}

static void state_init(struct state *st, uint8_t *canvas, uint8_t *b0, uint8_t *b1)
{
	memset(st, 0, sizeof *st);
	st->canvas = canvas;
	st->buf[0] = b0;
	st->buf[1] = b1;
	st->last_sent = st->pend = st->dirty = EMPTY;
	struct rect full = rect_from_req(0, 0, 0, 0);
	copy_rotated(b0, canvas, full);
	copy_rotated(b1, canvas, full);
}

#ifndef EINKD_SELFTEST
/* ---- hardware ---- */

struct hw {
	int ion, disp, fd[2];
	int32_t handle[2];
	uint8_t *map[2];
	size_t len;
	int fake;
};

static int hw_send(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect p)
{
	struct hw *hw = ctx;
	if (hw->fake) {
		printf("update buf=%d mode=0x%x dither=%u area=(%d,%d)~(%d,%d)\n", buf, code, dither,
		       p.x0, p.y0, p.x1, p.y1);
		fflush(stdout);
		return 0;
	}
	struct eink_update_config cfg = {
		.mode = code, .x0 = (uint32_t)p.x0, .y0 = (uint32_t)p.y0, .x1 = (uint32_t)p.x1,
		.y1 = (uint32_t)p.y1, .dither = dither, .fd = hw->fd[buf], .format = 1,
		.layer_w = PANEL_W, .layer_h = PANEL_H, .one = 1,
	};
	return ioctl(hw->disp, DISP_IOCTL_EINK_UPDATE, &cfg);
}

static int hw_open(struct hw *hw, int fake)
{
	memset(hw, 0, sizeof *hw);
	hw->fake = fake;
	hw->len = ((size_t)PANEL_W * PANEL_H + 4095) & ~(size_t)4095;
	if (fake) {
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

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
	int profile = EINKD_PROF_DEFAULT, no_init = 0, keep = 0, verbose = 0, fake = 0, c;
	while ((c = getopt(argc, argv, "p:nkvF")) != -1) {
		switch (c) {
		case 'p':
			if ((profile = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, optarg)) < 0) {
				fprintf(stderr, "einkd: unknown profile %s\n", optarg);
				return 2;
			}
			break;
		case 'n': no_init = 1; break;
		case 'k': keep = 1; break;
		case 'v': verbose = 1; break;
		case 'F': fake = 1; break;
		default: fprintf(stderr, "usage: see source header\n"); return 2;
		}
	}
	uint8_t *canvas = einkd_canvas_map(1);
	if (!canvas) { perror("einkd: canvas"); return 1; }
	if (!keep) memset(canvas, 0xff, (size_t)EINKD_W * EINKD_H);
	struct hw hw;
	if (hw_open(&hw, fake) < 0) return 1;

	const char *path = einkd_path("EINKD_SOCK", EINKD_SOCK_DEFAULT);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	unlink(path);
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) < 0) { perror("einkd: socket"); return 1; }
	chmod(path, 0666);

	struct state st;
	state_init(&st, canvas, hw.map[0], hw.map[1]);
	st.send = hw_send;
	st.ctx = &hw;
	st.profile = profile;
	st.verbose = verbose;
	st.regal_ok = access(REGAL_KEY, R_OK) == 0;
	fprintf(stderr, "einkd: ready, profile %s, regal %s, socket %s\n", einkd_profile_names[profile],
		st.regal_ok ? "on" : "off (no " REGAL_KEY ")", path);
	if (!no_init) {
		struct einkd_msg clean = { EINKD_MAGIC, EINKD_OP_CLEAN, 0, 0, 0, 0, 0 };
		handle(&st, &clean, now_ms());
	}

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	while (!stop) {
		long long now = now_ms(), next = tick(&st, now);
		int timeout = next == LLONG_MAX ? -1 : (int)(next - now < 0 ? 0 : next - now);
		struct pollfd pfd = { .fd = s, .events = POLLIN };
		if (poll(&pfd, 1, timeout) < 0 && errno != EINTR) { perror("einkd: poll"); break; }
		struct einkd_msg m;
		ssize_t n;
		while ((n = recv(s, &m, sizeof m, 0)) >= 0) {
			if (n == (ssize_t)sizeof m && m.magic == EINKD_MAGIC)
				handle(&st, &m, now_ms());
			else
				fprintf(stderr, "einkd: ignored malformed request (%zd bytes)\n", n);
		}
	}
	flush_pending(&st, now_ms());
	unlink(path);
	fprintf(stderr, "einkd: stopped\n");
	return 0;
}

#else
/* ---- self-test (host): logic only, fake send ---- */
#include <assert.h>

static struct { int n, buf; uint32_t code, dither; struct rect p; } sent;
static int fake_send(void *ctx, int buf, uint32_t code, uint32_t dither, struct rect p)
{
	(void)ctx;
	sent.n++; sent.buf = buf; sent.code = code; sent.dither = dither; sent.p = p;
	return 0;
}

static void req(struct state *st, int op, int arg, int x, int y, int w, int h, long long now)
{
	struct einkd_msg m = { EINKD_MAGIC, (uint16_t)op, (uint16_t)arg, (uint16_t)x, (uint16_t)y,
			       (uint16_t)w, (uint16_t)h };
	handle(st, &m, now);
}

static int panel_matches_canvas(struct state *st)
{
	for (int cy = 0; cy < EINKD_H; cy++)
		for (int cx = 0; cx < EINKD_W; cx++)
			if (st->buf[st->cur][(size_t)(PANEL_H - 1 - cx) * PANEL_W + cy] !=
			    st->canvas[(size_t)cy * EINKD_W + cx])
				return 0;
	return 1;
}

int main(void)
{
	static uint8_t canvas[EINKD_W * EINKD_H], b0[PANEL_W * PANEL_H], b1[PANEL_W * PANEL_H];
	struct state st;
	memset(canvas, 0xff, sizeof canvas);
	state_init(&st, canvas, b0, b1);
	st.send = fake_send;

	/* orientation: canvas top-left -> layer (0, 1071); canvas bottom-right -> layer (1447, 0) */
	struct rect p = to_panel((struct rect){ 10, 20, 19, 39 });
	assert(p.x0 == 20 && p.y0 == 1052 && p.x1 == 39 && p.y1 == 1061);
	canvas[0] = 1;
	canvas[(size_t)(EINKD_H - 1) * EINKD_W + EINKD_W - 1] = 2;
	req(&st, EINKD_OP_UPDATE, EINKD_GC16, 0, 0, 0, 0, 0);
	tick(&st, 1000);
	assert(sent.n == 1 && sent.code == 0x04);
	assert(st.buf[st.cur][(size_t)(PANEL_H - 1) * PANEL_W + 0] == 1);
	assert(st.buf[st.cur][PANEL_W - 1] == 2);

	/* coalescing: two auto (= fast) requests 5 ms apart -> one update with the union */
	sent.n = 0;
	req(&st, EINKD_OP_UPDATE, EINKD_AUTO, 0, 0, 10, 10, 2000);
	req(&st, EINKD_OP_UPDATE, EINKD_AUTO, 100, 200, 10, 10, 2005);
	assert(tick(&st, 2010) == 2025 && sent.n == 0);
	tick(&st, 2025);
	assert(sent.n == 1 && sent.code == 0xb2 && sent.dither == 3);
	p = to_panel((struct rect){ 0, 0, 109, 209 });
	assert(sent.p.x0 == p.x0 && sent.p.y0 == p.y0 && sent.p.x1 == p.x1 && sent.p.y1 == p.y1);

	/* a different mode flushes the pending one first */
	sent.n = 0;
	req(&st, EINKD_OP_UPDATE, EINKD_FAST, 0, 0, 5, 5, 2100);
	req(&st, EINKD_OP_UPDATE, EINKD_HD, 0, 0, 5, 5, 2101);
	assert(sent.n == 1 && sent.code == 0xb2);
	tick(&st, 2200);
	assert(sent.n == 2 && sent.code == 0xb1 && sent.dither == 4);

	/* REGAL without key falls back to HD */
	req(&st, EINKD_OP_UPDATE, EINKD_REGAL, 0, 0, 5, 5, 2300);
	tick(&st, 2400);
	assert(sent.code == 0xb1);
	st.regal_ok = 1;
	req(&st, EINKD_OP_UPDATE, EINKD_REGAL, 0, 0, 5, 5, 2410);
	tick(&st, 2500);
	assert(sent.code == 0xb4 && sent.dither == 0);

	/* delayed clean (default profile, 2000 ms): GC16 over the dirty union, then nothing more */
	sent.n = 0;
	long long next = tick(&st, 2600);
	assert(next == 2500 + 2000);
	tick(&st, 4500);
	assert(sent.n == 1 && sent.code == 0x04);
	p = to_panel((struct rect){ 0, 0, 109, 209 });
	assert(sent.p.x0 == p.x0 && sent.p.x1 == p.x1 && sent.p.y0 == p.y0 && sent.p.y1 == p.y1);
	assert(tick(&st, 9000) == LLONG_MAX && sent.n == 1);

	/* comic profile: no delayed clean */
	req(&st, EINKD_OP_PROFILE, EINKD_PROF_COMIC, 0, 0, 0, 0, 10000);
	req(&st, EINKD_OP_UPDATE, EINKD_AUTO, 0, 0, 5, 5, 10000);
	tick(&st, 10100);
	assert(sent.code == 0xb4 && tick(&st, 20000) == LLONG_MAX);

	/* double buffering: after any sequence, the last buffer equals the rotated canvas */
	req(&st, EINKD_OP_PROFILE, EINKD_PROF_VIDEO, 0, 0, 0, 0, 30000);
	srand(1);
	long long t = 30000;
	for (int i = 0; i < 300; i++) {
		int x = rand() % EINKD_W, y = rand() % EINKD_H, w = 1 + rand() % 300, h = 1 + rand() % 300;
		struct rect r = rect_from_req(x, y, w, h);
		uint8_t v = (uint8_t)rand();
		for (int yy = r.y0; yy <= r.y1; yy++)
			memset(canvas + (size_t)yy * EINKD_W + r.x0, v, (size_t)(r.x1 - r.x0 + 1));
		req(&st, EINKD_OP_UPDATE, 1 + rand() % (EINKD_NMODES - 1), x, y, w, h, t);
		t += rand() % 50;
		tick(&st, t);
		if (rand() % 4 == 0) { t += 200; tick(&st, t); }
	}
	t += 5000;
	tick(&st, t);
	tick(&st, t + 5000);
	assert(rect_empty(st.pend) && panel_matches_canvas(&st));

	/* bad requests are ignored */
	int before = sent.n;
	req(&st, EINKD_OP_UPDATE, 99, 0, 0, 5, 5, t + 6000);
	req(&st, 42, 0, 0, 0, 5, 5, t + 6000);
	tick(&st, t + 7000);
	assert(sent.n == before);

	printf("einkd logic self-test OK\n");
	return 0;
}
#endif
