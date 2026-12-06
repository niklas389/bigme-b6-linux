/*
 * einkkbd: on-screen keyboard and soft keys for einkterm.
 *
 * Draws a keyboard into the bottom of the einkd canvas, reads the touch controller ("fts_ts_b6",
 * multi-touch protocol B; touch coordinates are portrait canvas pixels, docs/hardware.md) and its
 * five soft keys, and writes the resulting bytes into einkterm's input FIFO.
 *
 * Layers: abc / 123 / #+=. Shift and Ctrl apply to the next key. Bksp and the arrows repeat
 * while held. Soft keys (left to right): Esc, Tab, Up, Down, Ctrl-C.
 *
 * Usage: einkkbd -f font.psf [-y top] [-d /dev/input/eventN] [-o fifo]
 *   -y  top of the keyboard area in canvas pixels (default 1032 = 4 rows of 104 px)
 *   -d  touch device (default: the one named fts_ts_b6)
 *   -o  output FIFO (default /run/einkterm.in)
 */
#include <errno.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <time.h>

#include "psf.h"

#define ROWS 4
#define UNITS 20                         /* half-key units per row */

enum kind { K_CHAR, K_SHIFT, K_CTRL, K_LAYER, K_SEQ };
struct key { const char *label; enum kind kind; const char *out; int w; };

#define C(s) { s, K_CHAR, s, 2 }
#define SEQ(l, s, w) { l, K_SEQ, s, w }
#define LAYER(l, n, w) { l, K_LAYER, n, w }
#define SHIFT { "Shift", K_SHIFT, "", 3 }
#define KCTRL(w) { "Ctrl", K_CTRL, "", w }
#define BKSP { "Bksp", K_SEQ, "\x7f", 3 }
#define ENTER { "Enter", K_SEQ, "\r", 5 }
#define SPACE(w) { "", K_SEQ, " ", w }
#define LEFT { "\xe2\x86\x90", K_SEQ, "\x1b[D", 2 }
#define RIGHT { "\xe2\x86\x92", K_SEQ, "\x1b[C", 2 }
#define END { NULL, K_CHAR, NULL, 0 }

static const struct key LAYOUT[3][ROWS][12] = {
	{ /* abc */
		{ C("q"), C("w"), C("e"), C("r"), C("t"), C("y"), C("u"), C("i"), C("o"), C("p"), END },
		{ C("a"), C("s"), C("d"), C("f"), C("g"), C("h"), C("j"), C("k"), C("l"), C("/"), END },
		{ SHIFT, C("z"), C("x"), C("c"), C("v"), C("b"), C("n"), C("m"), BKSP, END },
		{ LAYER("123", "1", 3), KCTRL(3), SPACE(7), C("."), ENTER, END },
	},
	{ /* 123 */
		{ C("1"), C("2"), C("3"), C("4"), C("5"), C("6"), C("7"), C("8"), C("9"), C("0"), END },
		{ C("-"), C("/"), C(":"), C(";"), C("("), C(")"), C("$"), C("&"), C("@"), C("\""), END },
		{ LAYER("#+=", "2", 3), C("."), C(","), C("?"), C("!"), C("'"), C("*"), C("="), BKSP, END },
		{ LAYER("abc", "0", 3), LEFT, C("|"), SPACE(6), RIGHT, ENTER, END },
	},
	{ /* #+= */
		{ C("["), C("]"), C("{"), C("}"), C("#"), C("%"), C("^"), C("+"), C("="), C("_"), END },
		{ C("\\"), C("|"), C("~"), C("<"), C(">"), C("`"), C("\""), C("'"), C(";"), C(":"), END },
		{ LAYER("123", "1", 3), C("."), C(","), C("?"), C("!"), C("&"), C("@"), C("*"), BKSP, END },
		{ LAYER("abc", "0", 3), LEFT, KCTRL(3), SPACE(5), RIGHT, ENTER, END },
	},
};

/* Soft keys of the touch controller, left to right (docs/hardware.md) */
__attribute__((unused)) static const struct { int code; const char *out; } SOFTKEYS[] = {
	{ KEY_MENU, "\x1b" }, { KEY_HOME, "\t" }, { KEY_BACK, "\x1b[A" },
	{ KEY_VOLUMEDOWN, "\x1b[B" }, { KEY_VOLUMEUP, "\x03" },
};

struct kbd {
	int top, rowh, layer, shift, ctrl;
	const struct font *font;
	uint8_t *canvas;
};

struct box { int x0, y0, x1, y1; };           /* inclusive canvas rect */

static struct box key_box(const struct kbd *k, int row, int u0, int w)
{
	return (struct box){ u0 * EINKD_W / UNITS + 3, k->top + row * k->rowh + 6,
			     (u0 + w) * EINKD_W / UNITS - 4, k->top + (row + 1) * k->rowh - 3 };
}

/* Key under (x, y) in the current layer, or NULL; *box receives its rectangle. */
static const struct key *key_at(const struct kbd *k, int x, int y, struct box *bx)
{
	if (y < k->top || y >= EINKD_H || x < 0 || x >= EINKD_W) return NULL;
	int row = (y - k->top) / k->rowh, u = 0;
	if (row >= ROWS) return NULL;
	for (const struct key *key = LAYOUT[k->layer][row]; key->label; u += key->w, key++) {
		int x1 = (u + key->w) * EINKD_W / UNITS;
		if (x < x1) {
			if (bx) *bx = key_box(k, row, u, key->w);
			return key;
		}
	}
	return NULL;
}

/* Bytes a key produces with the current modifiers; updates layer/modifier state. */
static int key_output(struct kbd *k, const struct key *key, char *out, size_t n)
{
	out[0] = 0;
	switch (key->kind) {
	case K_SHIFT: k->shift = !k->shift; return 0;
	case K_CTRL: k->ctrl = !k->ctrl; return 0;
	case K_LAYER: k->layer = key->out[0] - '0'; k->shift = 0; return 0;
	case K_SEQ: snprintf(out, n, "%s", key->out); break;
	case K_CHAR: {
		char c = key->out[0];
		if (k->shift && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
		if (k->ctrl) {
			if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 1);
			else if (c >= '@' && c <= '_') c = (char)(c - '@');
		}
		out[0] = c; out[1] = 0;
		k->shift = 0; k->ctrl = 0;
		break;
	}
	}
	return (int)strlen(out);
}

static void fill_box(uint8_t *c, struct box b, uint8_t v)
{
	for (int y = b.y0; y <= b.y1; y++) memset(c + (size_t)y * EINKD_W + b.x0, v, (size_t)(b.x1 - b.x0 + 1));
}

static void draw_key(struct kbd *k, const struct key *key, struct box b, int inv)
{
	int active = (key->kind == K_SHIFT && k->shift) || (key->kind == K_CTRL && k->ctrl);
	inv ^= active;
	fill_box(k->canvas, b, 0x00);                                   /* 2 px border */
	fill_box(k->canvas, (struct box){ b.x0 + 2, b.y0 + 2, b.x1 - 2, b.y1 - 2 }, inv ? 0x00 : 0xff);
	const char *l = key->label;
	const uint8_t *p = (const uint8_t *)l, *end = p + strlen(l);
	uint32_t cps[8];
	int n = 0;
	while (p < end && n < 8) cps[n++] = utf8_next(&p, end);
	if (!n) return;
	int s = n == 1 ? 3 : 2;
	if (key->kind == K_CHAR && k->shift && cps[0] >= 'a' && cps[0] <= 'z') cps[0] -= 'a' - 'A';
	int tw = n * k->font->w * s, th = k->font->h * s;
	int x = (b.x0 + b.x1 + 1 - tw) / 2, y = (b.y0 + b.y1 + 1 - th) / 2;
	for (int i = 0; i < n; i++) font_draw(k->canvas, k->font, x + i * k->font->w * s, y, s, cps[i], inv);
}

static void draw_all(struct kbd *k)
{
	fill_box(k->canvas, (struct box){ 0, k->top, EINKD_W - 1, EINKD_H - 1 }, 0xff);
	fill_box(k->canvas, (struct box){ 0, k->top, EINKD_W - 1, k->top + 2 }, 0x00);   /* separator */
	for (int row = 0; row < ROWS; row++) {
		int u = 0;
		for (const struct key *key = LAYOUT[k->layer][row]; key->label; u += key->w, key++)
			draw_key(k, key, key_box(k, row, u, key->w), 0);
	}
}

#ifndef EINKKBD_SELFTEST
/* ---------------- main ---------------- */

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int find_device(const char *name)
{
	glob_t g;
	if (glob("/dev/input/event*", 0, NULL, &g) != 0) return -1;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		char n[64] = "";
		int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
		if (fd < 0) continue;
		if (ioctl(fd, EVIOCGNAME(sizeof n - 1), n) >= 0 && !strcmp(n, name)) { globfree(&g); return fd; }
		close(fd);
	}
	globfree(&g);
	return -1;
}

static const char *out_path = "/run/einkterm.in";
static int out_fd = -1;

static void emit(const char *s, int n)
{
	if (n <= 0) return;
	if (out_fd < 0) out_fd = open(out_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (out_fd < 0 || write(out_fd, s, (size_t)n) < 0) {
		if (out_fd >= 0) { close(out_fd); out_fd = -1; }
	}
}

static void update(struct box b)
{
	einkd_send(EINKD_OP_UPDATE, EINKD_FAST, b.x0, b.y0, b.x1 - b.x0 + 1, b.y1 - b.y0 + 1);
}

int main(int argc, char **argv)
{
	const char *font_path = NULL, *dev = NULL;
	int top = EINKD_H - ROWS * 104, c;
	while ((c = getopt(argc, argv, "f:y:d:o:")) != -1) {
		switch (c) {
		case 'f': font_path = optarg; break;
		case 'y': top = atoi(optarg); break;
		case 'd': dev = optarg; break;
		case 'o': out_path = optarg; break;
		default: goto usage;
		}
	}
	if (!font_path || top < 0 || top > EINKD_H - ROWS * 40) goto usage;
	static struct font font;
	if (font_load(&font, font_path) < 0) { fprintf(stderr, "einkkbd: cannot load font %s\n", font_path); return 1; }
	struct kbd k = { top, (EINKD_H - top) / ROWS, 0, 0, 0, &font, einkd_canvas_map(0) };
	if (!k.canvas) { perror("einkkbd: canvas (is einkd running?)"); return 1; }
	int fd = dev ? open(dev, O_RDONLY | O_CLOEXEC) : find_device("fts_ts_b6");
	if (fd < 0) { fprintf(stderr, "einkkbd: no touch device\n"); return 1; }
	struct input_absinfo ax, ay;
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0)
		fprintf(stderr, "einkkbd: touch X %d..%d, Y %d..%d (used 1:1 as canvas pixels)\n",
			ax.minimum, ax.maximum, ay.minimum, ay.maximum);
	fprintf(stderr, "einkkbd: keyboard at y=%d, %d px rows, output %s\n", top, k.rowh, out_path);

	struct box all = { 0, top, EINKD_W - 1, EINKD_H - 1 };
	draw_all(&k);
	einkd_send(EINKD_OP_UPDATE, EINKD_GC16, all.x0, all.y0, EINKD_W, EINKD_H - top);

	int slot = 0, tx = -1, ty = -1, down = 0, newtouch = 0, cur_id = -1;
	const struct key *held = NULL, *lit = NULL;
	struct box lit_box = { 0, 0, -1, -1 };
	long long unlit_at = -1, repeat_at = -1;
	char out[16];
	for (;;) {
		long long now = now_ms(), next = -1;
		if (lit && now >= unlit_at) {             /* end of the press highlight */
			draw_key(&k, lit, lit_box, 0);
			update(lit_box);
			lit = NULL;
		}
		if (held && down && now >= repeat_at) {    /* auto-repeat */
			emit(out, key_output(&k, held, out, sizeof out));
			repeat_at = now + 100;
		}
		if (lit) next = unlit_at;
		if (held && down && (next < 0 || repeat_at < next)) next = repeat_at;
		struct pollfd p = { fd, POLLIN, 0 };
		int r = poll(&p, 1, next < 0 ? -1 : (int)(next > now ? next - now : 0));
		if (r < 0 && errno != EINTR) break;
		if (r <= 0) continue;
		struct input_event ev[64];
		ssize_t n = read(fd, ev, sizeof ev);
		if (n <= 0) break;
		for (int i = 0; i < n / (int)sizeof ev[0]; i++) {
			struct input_event *e = &ev[i];
			if (e->type == EV_KEY && e->value == 1) {
				for (size_t s = 0; s < sizeof SOFTKEYS / sizeof SOFTKEYS[0]; s++)
					if (SOFTKEYS[s].code == e->code) emit(SOFTKEYS[s].out, (int)strlen(SOFTKEYS[s].out));
			} else if (e->type == EV_ABS) {
				if (e->code == ABS_MT_SLOT) slot = e->value;
				else if (slot != 0) continue;
				else if (e->code == ABS_MT_TRACKING_ID) {
					/* fts_ts_b6 repeats the tracking ID in every report (~10 ms) while the finger
					 * is down: a new touch starts only at the change from -1. Unchanged
					 * coordinates are not re-sent by the kernel, so tx/ty keep the last value. */
					if (e->value >= 0 && cur_id < 0) { down = 1; newtouch = 1; }
					else if (e->value < 0) { down = 0; held = NULL; }
					cur_id = e->value;
				} else if (e->code == ABS_MT_POSITION_X) tx = e->value;
				else if (e->code == ABS_MT_POSITION_Y) ty = e->value;
			} else if (e->type == EV_SYN && e->code == SYN_REPORT && newtouch && tx >= 0 && ty >= 0) {
				newtouch = 0;
				struct box b;
				const struct key *key = key_at(&k, tx, ty, &b);
				if (!key) continue;
				int layer = k.layer, mods = k.shift * 2 + k.ctrl;
				int len = key_output(&k, key, out, sizeof out);
				emit(out, len);
				if (k.layer != layer || k.shift * 2 + k.ctrl != mods) {   /* layer or labels changed */
					lit = NULL;
					draw_all(&k);
					update(all);
				} else {
					if (lit) { draw_key(&k, lit, lit_box, 0); update(lit_box); }
					draw_key(&k, key, b, 1);
					update(b);
					lit = key; lit_box = b; unlit_at = now_ms() + 150;
				}
				held = key->kind == K_SEQ && (!strcmp(key->out, "\x7f") || key->out[0] == 0x1b) ? key : NULL;
				repeat_at = now_ms() + 500;
			}
		}
	}
	return 0;
usage:
	fprintf(stderr, "usage: einkkbd -f font.psf [-y top] [-d /dev/input/eventN] [-o fifo]\n");
	return 2;
}

#else
/* ---------------- self-test (host) ---------------- */
#include <assert.h>

int main(void)
{
	for (int l = 0; l < 3; l++)
		for (int r = 0; r < ROWS; r++) {
			int u = 0;
			for (const struct key *key = LAYOUT[l][r]; key->label; key++) u += key->w;
			assert(u == UNITS);
		}
	static uint8_t canvas[EINKD_W * EINKD_H];
	static struct font f;          /* 1 glyph, 8x2, all on */
	f.w = 8; f.h = 2; f.n = 1; f.bpr = 1; f.glyphs = (uint8_t *)"\xff\xff";
	memset(f.map, 0xff, sizeof f.map);
	struct kbd k = { 1032, 104, 0, 0, 0, &f, canvas };
	char out[16];
	struct box b;
	const struct key *key = key_at(&k, 10, 1032 + 50, &b);             /* top-left: q */
	assert(key && !strcmp(key->label, "q") && b.x0 == 3 && b.y0 == 1032 + 6);
	assert(key_output(&k, key, out, sizeof out) == 1 && !strcmp(out, "q"));
	key = key_at(&k, 10, 1032 + 2 * 104 + 50, NULL);                    /* Shift */
	assert(key->kind == K_SHIFT && key_output(&k, key, out, sizeof out) == 0 && k.shift);
	key = key_at(&k, 1071, 1032 + 50, NULL);                            /* p -> P, shift off */
	key_output(&k, key, out, sizeof out);
	assert(!strcmp(out, "P") && !k.shift);
	key = key_at(&k, 200, 1447, NULL);                                  /* bottom row: 123(3) Ctrl(3) */
	assert(key->kind == K_CTRL);
	key_output(&k, key, out, sizeof out);
	key_output(&k, key_at(&k, 2 * 1072 / 10 + 10, 1032 + 104 + 50, NULL), out, sizeof out);   /* d */
	assert(out[0] == 4 && !k.ctrl);
	key = key_at(&k, 1071, 1447, NULL);
	assert(key_output(&k, key, out, sizeof out) == 1 && !strcmp(out, "\r"));
	key_output(&k, key_at(&k, 10, 1447, NULL), out, sizeof out);         /* 123 layer */
	assert(k.layer == 1);
	key = key_at(&k, 3 * 1072 / 20 + 5, 1447, NULL);                     /* left arrow */
	assert(key_output(&k, key, out, sizeof out) == 3 && !strcmp(out, "\x1b[D"));
	assert(key_at(&k, 500, 1000, NULL) == NULL);                         /* above the keyboard */
	memset(canvas, 0x55, sizeof canvas);
	draw_all(&k);
	assert(canvas[1032 * EINKD_W + 500] == 0x00 && canvas[1031 * EINKD_W + 500] == 0x55);
	assert(canvas[1447 * EINKD_W + 1071] == 0xff);                    /* outside the keys: white */
	printf("einkkbd self-test OK\n");
	return 0;
}
#endif
