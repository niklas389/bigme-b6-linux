/*
 * einkterm: minimal text terminal on einkd.
 *
 * Runs a command on a pseudo-terminal, interprets a VT100 subset and draws the text grid into the
 * einkd canvas with a PSF console font (PSF1 or PSF2, uncompressed, optional Unicode table),
 * scaled by an integer factor. Input: bytes written to the FIFO (default /run/einkterm.in) and,
 * if it is a terminal, einkterm's stdin.
 *
 * Usage: einkterm -f font.psf [-s scale] [-m mode] [-i fifo] [-r] [command args...]
 *   -s  integer font scale (default 2)
 *   -m  einkd mode for updates (default auto = active profile)
 *   -r  restart the command when it exits
 *   command defaults to /bin/sh
 * Example: echo 'ls -l' > /run/einkterm.in
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>

#include "einkd.h"

/* ---------------- font ---------------- */

struct font {
	int w, h, n, bpr;
	uint8_t *glyphs;
	uint16_t map[65536];         /* code point -> glyph, 0xffff = none */
};

static uint32_t utf8_next(const uint8_t **p, const uint8_t *end)
{
	uint32_t c = *(*p)++;
	int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
	if (extra) c &= 0x3f >> extra;
	while (extra-- && *p < end) c = (c << 6) | (*(*p)++ & 0x3f);
	return c;
}

/* Parse a PSF1/PSF2 font from memory; returns 0 on success. */
static int font_parse(struct font *f, const uint8_t *d, size_t len)
{
	size_t off, gsz;
	int has_table = 0, psf2 = 0;
	memset(f->map, 0xff, sizeof f->map);
	if (len >= 4 && d[0] == 0x36 && d[1] == 0x04) {
		f->w = 8; f->h = d[3]; f->n = d[2] & 1 ? 512 : 256;
		has_table = (d[2] & 6) != 0;
		off = 4;
	} else if (len >= 32 && d[0] == 0x72 && d[1] == 0xb5 && d[2] == 0x4a && d[3] == 0x86) {
		uint32_t v[8];
		memcpy(v, d, 32);
		off = v[2]; has_table = v[3] & 1; f->n = (int)v[4]; f->h = (int)v[6]; f->w = (int)v[7];
		psf2 = 1;
	} else {
		return -1;
	}
	f->bpr = (f->w + 7) / 8;
	gsz = (size_t)f->bpr * f->h;
	if (f->w <= 0 || f->h <= 0 || f->n <= 0 || off + gsz * f->n > len) return -1;
	f->glyphs = malloc(gsz * f->n);
	if (!f->glyphs) return -1;
	memcpy(f->glyphs, d + off, gsz * f->n);
	const uint8_t *p = d + off + gsz * f->n, *end = d + len;
	if (!has_table) {
		for (int i = 0; i < f->n && i < 65536; i++) f->map[i] = (uint16_t)i;
		return 0;
	}
	for (int g = 0; g < f->n && p < end; g++) {
		int seq = 0;
		if (psf2) {
			while (p < end && *p != 0xff) {
				if (*p == 0xfe) { seq = 1; p++; continue; }
				uint32_t c = utf8_next(&p, end);
				if (!seq && c < 65536 && f->map[c] == 0xffff) f->map[c] = (uint16_t)g;
			}
			p++;
		} else {
			while (p + 1 < end) {
				uint16_t c = (uint16_t)(p[0] | p[1] << 8);
				p += 2;
				if (c == 0xffff) break;
				if (c == 0xfffe) { seq = 1; continue; }
				if (!seq && f->map[c] == 0xffff) f->map[c] = (uint16_t)g;
			}
		}
	}
	return 0;
}

__attribute__((unused)) static int font_load(struct font *f, const char *path)
{
	FILE *fp = fopen(path, "rb");
	if (!fp) return -1;
	uint8_t *d = malloc(1 << 22);
	size_t len = d ? fread(d, 1, 1 << 22, fp) : 0;
	fclose(fp);
	int r = d ? font_parse(f, d, len) : -1;
	free(d);
	return r;
}

/* ---------------- terminal state ---------------- */

struct cell { uint32_t ch; uint8_t inv; };

struct term {
	int cols, rows, cx, cy, wrap, inv, sx, sy, top, bot, cursor_on;
	struct cell *cells;
	uint8_t *dirty;
	int state, np, priv, params[16];
	uint32_t ucp;
	int uleft;
	int (*reply)(void *ctx, const char *s);
	void *ctx;
};

enum { S_GROUND, S_ESC, S_CSI, S_OSC, S_OSC_ESC, S_SKIP1 };

static struct cell *at(struct term *t, int y, int x) { return &t->cells[(size_t)y * t->cols + x]; }

static void clear_cells(struct term *t, int y, int x0, int x1)
{
	for (int x = x0; x <= x1 && x < t->cols; x++) *at(t, y, x) = (struct cell){ ' ', (uint8_t)t->inv };
	t->dirty[y] = 1;
}

static void term_reset(struct term *t)
{
	t->cx = t->cy = t->wrap = t->inv = t->sx = t->sy = 0;
	t->top = 0; t->bot = t->rows - 1; t->cursor_on = 1; t->state = S_GROUND; t->uleft = 0;
	for (int y = 0; y < t->rows; y++) clear_cells(t, y, 0, t->cols - 1);
}

static int term_init(struct term *t, int cols, int rows)
{
	memset(t, 0, sizeof *t);
	t->cols = cols; t->rows = rows;
	t->cells = calloc((size_t)cols * rows, sizeof *t->cells);
	t->dirty = calloc((size_t)rows, 1);
	if (!t->cells || !t->dirty) return -1;
	term_reset(t);
	return 0;
}

static void scroll_up(struct term *t, int top, int bot, int n)
{
	if (n > bot - top + 1) n = bot - top + 1;
	memmove(at(t, top, 0), at(t, top + n, 0), (size_t)(bot - top + 1 - n) * t->cols * sizeof(struct cell));
	for (int y = bot - n + 1; y <= bot; y++) clear_cells(t, y, 0, t->cols - 1);
	for (int y = top; y <= bot; y++) t->dirty[y] = 1;
}

static void scroll_down(struct term *t, int top, int bot, int n)
{
	if (n > bot - top + 1) n = bot - top + 1;
	memmove(at(t, top + n, 0), at(t, top, 0), (size_t)(bot - top + 1 - n) * t->cols * sizeof(struct cell));
	for (int y = top; y < top + n; y++) clear_cells(t, y, 0, t->cols - 1);
	for (int y = top; y <= bot; y++) t->dirty[y] = 1;
}

static void newline(struct term *t)
{
	if (t->cy == t->bot) scroll_up(t, t->top, t->bot, 1);
	else if (t->cy < t->rows - 1) t->cy++;
}

static void put_char(struct term *t, uint32_t c)
{
	if (t->wrap) { t->cx = 0; newline(t); t->wrap = 0; }
	*at(t, t->cy, t->cx) = (struct cell){ c, (uint8_t)t->inv };
	t->dirty[t->cy] = 1;
	if (t->cx == t->cols - 1) t->wrap = 1;
	else t->cx++;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void csi(struct term *t, int final)
{
	int p0 = t->np > 0 ? t->params[0] : 0, n = p0 ? p0 : 1, y;
	char buf[32];
	t->wrap = 0;
	switch (final) {
	case 'A': t->cy = clampi(t->cy - n, 0, t->rows - 1); break;
	case 'B': case 'e': t->cy = clampi(t->cy + n, 0, t->rows - 1); break;
	case 'C': case 'a': t->cx = clampi(t->cx + n, 0, t->cols - 1); break;
	case 'D': t->cx = clampi(t->cx - n, 0, t->cols - 1); break;
	case 'E': t->cx = 0; t->cy = clampi(t->cy + n, 0, t->rows - 1); break;
	case 'F': t->cx = 0; t->cy = clampi(t->cy - n, 0, t->rows - 1); break;
	case 'G': case '`': t->cx = clampi(n - 1, 0, t->cols - 1); break;
	case 'd': t->cy = clampi(n - 1, 0, t->rows - 1); break;
	case 'H': case 'f':
		t->cy = clampi(n - 1, 0, t->rows - 1);
		t->cx = clampi((t->np > 1 && t->params[1] ? t->params[1] : 1) - 1, 0, t->cols - 1);
		break;
	case 'J':
		if (p0 == 0) { clear_cells(t, t->cy, t->cx, t->cols - 1); for (y = t->cy + 1; y < t->rows; y++) clear_cells(t, y, 0, t->cols - 1); }
		else if (p0 == 1) { clear_cells(t, t->cy, 0, t->cx); for (y = 0; y < t->cy; y++) clear_cells(t, y, 0, t->cols - 1); }
		else for (y = 0; y < t->rows; y++) clear_cells(t, y, 0, t->cols - 1);
		break;
	case 'K':
		if (p0 == 0) clear_cells(t, t->cy, t->cx, t->cols - 1);
		else if (p0 == 1) clear_cells(t, t->cy, 0, t->cx);
		else clear_cells(t, t->cy, 0, t->cols - 1);
		break;
	case 'L': if (t->cy >= t->top && t->cy <= t->bot) scroll_down(t, t->cy, t->bot, n); break;
	case 'M': if (t->cy >= t->top && t->cy <= t->bot) scroll_up(t, t->cy, t->bot, n); break;
	case 'P': case '@': case 'X': {
		struct cell *row = at(t, t->cy, 0);
		int x = t->cx, cnt = n > t->cols - x ? t->cols - x : n;
		if (final == 'P') memmove(row + x, row + x + cnt, (size_t)(t->cols - x - cnt) * sizeof *row);
		if (final == '@') memmove(row + x + cnt, row + x, (size_t)(t->cols - x - cnt) * sizeof *row);
		int c0 = final == 'P' ? t->cols - cnt : x;
		for (int i = c0; i < c0 + cnt; i++) row[i] = (struct cell){ ' ', (uint8_t)t->inv };
		t->dirty[t->cy] = 1;
		break;
	}
	case 'm':
		if (t->np == 0) t->inv = 0;
		for (int i = 0; i < t->np; i++) {
			if (t->params[i] == 0 || t->params[i] == 27) t->inv = 0;
			else if (t->params[i] == 7) t->inv = 1;
		}
		break;
	case 'r':
		t->top = clampi((p0 ? p0 : 1) - 1, 0, t->rows - 1);
		t->bot = clampi((t->np > 1 && t->params[1] ? t->params[1] : t->rows) - 1, t->top, t->rows - 1);
		t->cx = 0; t->cy = 0;
		break;
	case 'h': case 'l':
		if (t->priv && p0 == 25) { t->cursor_on = final == 'h'; t->dirty[t->cy] = 1; }
		break;
	case 's': t->sx = t->cx; t->sy = t->cy; break;
	case 'u': t->cx = t->sx; t->cy = t->sy; break;
	case 'n':
		if (p0 == 6 && t->reply) { snprintf(buf, sizeof buf, "\033[%d;%dR", t->cy + 1, t->cx + 1); t->reply(t->ctx, buf); }
		else if (p0 == 5 && t->reply) t->reply(t->ctx, "\033[0n");
		break;
	case 'c': if (t->reply && !t->priv) t->reply(t->ctx, "\033[?6c"); break;
	default: break;
	}
}

static void term_byte(struct term *t, uint8_t b)
{
	switch (t->state) {
	case S_ESC:
		t->state = S_GROUND;
		switch (b) {
		case '[': t->state = S_CSI; t->np = 0; t->priv = 0; memset(t->params, 0, sizeof t->params); return;
		case ']': t->state = S_OSC; return;
		case '(': case ')': case '*': case '+': case '#': t->state = S_SKIP1; return;
		case '7': t->sx = t->cx; t->sy = t->cy; return;
		case '8': t->cx = t->sx; t->cy = t->sy; t->wrap = 0; return;
		case 'D': newline(t); return;
		case 'E': t->cx = 0; newline(t); return;
		case 'M': if (t->cy == t->top) scroll_down(t, t->top, t->bot, 1); else if (t->cy > 0) t->cy--; return;
		case 'c': term_reset(t); return;
		default: return;
		}
	case S_CSI:
		if (b >= '0' && b <= '9') {
			if (t->np == 0) t->np = 1;
			if (t->params[t->np - 1] < 10000) t->params[t->np - 1] = t->params[t->np - 1] * 10 + (b - '0');
		} else if (b == ';') {
			if (t->np == 0) t->np = 1;
			if (t->np < 16) t->np++;
		} else if (b == '?' || b == '>' || b == '=') {
			t->priv = 1;
		} else if (b >= 0x40 && b <= 0x7e) {
			t->state = S_GROUND;
			csi(t, b);
		} else if (b == 0x18 || b == 0x1a) {
			t->state = S_GROUND;
		}
		return;
	case S_OSC:
		if (b == 7) t->state = S_GROUND;
		else if (b == 0x1b) t->state = S_OSC_ESC;
		return;
	case S_OSC_ESC: t->state = b == '\\' ? S_GROUND : S_OSC; return;
	case S_SKIP1: t->state = S_GROUND; return;
	default: break;
	}
	/* ground state */
	if (t->uleft) {
		if ((b & 0xc0) == 0x80) {
			t->ucp = (t->ucp << 6) | (b & 0x3f);
			if (--t->uleft == 0) put_char(t, t->ucp);
			return;
		}
		t->uleft = 0;
		put_char(t, 0xfffd);
	}
	if (b >= 0xc0 && b < 0xf8) {
		t->uleft = b >= 0xf0 ? 3 : b >= 0xe0 ? 2 : 1;
		t->ucp = b & (0x3f >> t->uleft);
		return;
	}
	switch (b) {
	case 0x1b: t->state = S_ESC; return;
	case '\r': t->cx = 0; t->wrap = 0; return;
	case '\n': case '\v': case '\f': t->wrap = 0; newline(t); return;
	case '\b': if (t->cx > 0) t->cx--; t->wrap = 0; return;
	case '\t': t->cx = clampi((t->cx / 8 + 1) * 8, 0, t->cols - 1); return;
	case 7: case 0x0e: case 0x0f: case 0: return;
	default:
		if (b >= 0x20 && b != 0x7f) put_char(t, b < 0x80 ? b : 0xfffd);
	}
}

/* ---------------- rendering ---------------- */

struct view { struct font *f; int scale, ox, oy, cw, ch; uint8_t *canvas; };

static void draw_cell(struct view *v, int col, int row, uint32_t c, int inv)
{
	struct font *f = v->f;
	uint16_t g = c < 65536 ? f->map[c] : 0xffff;
	if (g == 0xffff) g = f->map['?'] != 0xffff ? f->map['?'] : 0;
	const uint8_t *gl = f->glyphs + (size_t)g * f->bpr * f->h;
	int x0 = v->ox + col * v->cw, y0 = v->oy + row * v->ch;
	for (int gy = 0; gy < f->h; gy++) {
		for (int sy = 0; sy < v->scale; sy++) {
			uint8_t *dst = v->canvas + (size_t)(y0 + gy * v->scale + sy) * EINKD_W + x0;
			for (int gx = 0; gx < f->w; gx++) {
				int on = (gl[gy * f->bpr + gx / 8] >> (7 - gx % 8)) & 1;
				memset(dst + gx * v->scale, (on ^ inv) ? 0x00 : 0xff, (size_t)v->scale);
			}
		}
	}
}

/* Draw dirty rows; returns the first and last drawn row (-1 if none). */
__attribute__((unused)) static int render(struct term *t, struct view *v, int *first, int *last)
{
	*first = *last = -1;
	for (int y = 0; y < t->rows; y++) {
		if (!t->dirty[y]) continue;
		for (int x = 0; x < t->cols; x++) {
			struct cell *c = at(t, y, x);
			int cur = t->cursor_on && y == t->cy && x == t->cx;
			draw_cell(v, x, y, c->ch, c->inv ^ cur);
		}
		t->dirty[y] = 0;
		if (*first < 0) *first = y;
		*last = y;
	}
	return *first;
}

#ifndef EINKTERM_SELFTEST
/* ---------------- main ---------------- */

static int master_fd = -1;
static int reply_pty(void *ctx, const char *s)
{
	(void)ctx;
	return (int)write(master_fd, s, strlen(s));
}

static pid_t spawn(char **cmd, int cols, int rows)
{
	int m = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (m < 0 || grantpt(m) < 0 || unlockpt(m) < 0) { perror("einkterm: pty"); return -1; }
	struct winsize ws = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols };
	ioctl(m, TIOCSWINSZ, &ws);
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		int s = open(ptsname(m), O_RDWR);
		if (s < 0) _exit(127);
		ioctl(s, TIOCSCTTY, 0);
		dup2(s, 0); dup2(s, 1); dup2(s, 2);
		if (s > 2) close(s);
		setenv("TERM", "vt100", 1);
		char n[16];
		snprintf(n, sizeof n, "%d", cols); setenv("COLUMNS", n, 1);
		snprintf(n, sizeof n, "%d", rows); setenv("LINES", n, 1);
		execvp(cmd[0], cmd);
		perror(cmd[0]);
		_exit(127);
	}
	master_fd = m;
	fcntl(m, F_SETFL, O_NONBLOCK);
	return pid;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
	const char *font_path = NULL, *fifo = "/run/einkterm.in";
	int scale = 2, mode = EINKD_AUTO, respawn = 0, c;
	static char *def_cmd[] = { "/bin/sh", NULL };
	while ((c = getopt(argc, argv, "+f:s:m:i:r")) != -1) {
		switch (c) {
		case 'f': font_path = optarg; break;
		case 's': scale = atoi(optarg); break;
		case 'm': mode = einkd_lookup(einkd_mode_names, EINKD_NMODES, optarg); break;
		case 'i': fifo = optarg; break;
		case 'r': respawn = 1; break;
		default: goto usage;
		}
	}
	if (!font_path || scale < 1 || scale > 8 || mode < 0) goto usage;
	char **cmd = optind < argc ? argv + optind : def_cmd;

	static struct font font;
	if (font_load(&font, font_path) < 0) { fprintf(stderr, "einkterm: cannot load PSF font %s\n", font_path); return 1; }
	struct view v = { &font, scale, 0, 0, font.w * scale, font.h * scale, einkd_canvas_map(0) };
	if (!v.canvas) { perror("einkterm: canvas (is einkd running?)"); return 1; }
	int cols = EINKD_W / v.cw, rows = EINKD_H / v.ch;
	v.ox = (EINKD_W - cols * v.cw) / 2;
	v.oy = (EINKD_H - rows * v.ch) / 2;
	struct term t;
	if (term_init(&t, cols, rows) < 0) return 1;
	t.reply = reply_pty;
	memset(v.canvas, 0xff, (size_t)EINKD_W * EINKD_H);
	fprintf(stderr, "einkterm: %dx%d font, scale %d, %d cols x %d rows\n", font.w, font.h, scale, cols, rows);

	unlink(fifo);
	if (mkfifo(fifo, 0666) < 0) perror("einkterm: mkfifo");
	int in = open(fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	int use_stdin = isatty(0);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);

	pid_t child = spawn(cmd, cols, rows);
	if (child < 0) return 1;
	int pcx = -1, pcy = -1, first, last;
	uint8_t buf[65536];
	while (!stop) {
		struct pollfd p[3] = { { master_fd, POLLIN, 0 }, { in, POLLIN, 0 }, { use_stdin ? 0 : -1, POLLIN, 0 } };
		if (poll(p, 3, -1) < 0 && errno != EINTR) break;
		if (p[0].revents) {
			ssize_t n;
			int eof = 0;
			while ((n = read(master_fd, buf, sizeof buf)) > 0)
				for (ssize_t i = 0; i < n; i++) term_byte(&t, buf[i]);
			if (n == 0 || (n < 0 && errno == EIO)) eof = 1;
			if (eof) {
				waitpid(child, NULL, 0);
				close(master_fd);
				const char *msg = "\r\n[process exited]\r\n";
				for (const char *s = msg; *s; s++) term_byte(&t, (uint8_t)*s);
				if (respawn) { sleep(1); child = spawn(cmd, cols, rows); if (child < 0) break; }
				else stop = 1;
			}
		}
		for (int k = 1; k < 3; k++) {
			if (!(p[k].revents & POLLIN)) continue;
			ssize_t n = read(p[k].fd, buf, sizeof buf);
			if (n > 0 && write(master_fd, buf, (size_t)n) < 0) perror("einkterm: write");
		}
		if (t.cx != pcx || t.cy != pcy) {         /* move the cursor block */
			if (pcy >= 0 && pcy < t.rows) t.dirty[pcy] = 1;
			t.dirty[t.cy] = 1;
			pcx = t.cx; pcy = t.cy;
		}
		if (render(&t, &v, &first, &last) >= 0)
			einkd_send(EINKD_OP_UPDATE, mode, 0, v.oy + first * v.ch, EINKD_W, (last - first + 1) * v.ch);
	}
	if (child > 0) kill(child, SIGHUP);
	unlink(fifo);
	return 0;
usage:
	fprintf(stderr, "usage: einkterm -f font.psf [-s scale] [-m mode] [-i fifo] [-r] [command args...]\n");
	return 2;
}

#else
/* ---------------- self-test (host) ---------------- */
#include <assert.h>

static char replied[64];
static int fake_reply(void *ctx, const char *s) { (void)ctx; snprintf(replied, sizeof replied, "%s", s); return 0; }

static void feed(struct term *t, const char *s) { while (*s) term_byte(t, (uint8_t)*s++); }
static char ch(struct term *t, int y, int x) { return (char)at(t, y, x)->ch; }

int main(void)
{
	struct term t;
	assert(term_init(&t, 10, 4) == 0);
	t.reply = fake_reply;
	feed(&t, "hello\r\nworld");
	assert(ch(&t, 0, 0) == 'h' && ch(&t, 1, 4) == 'd' && t.cx == 5 && t.cy == 1);
	feed(&t, "\033[1;3HX\033[K");                      /* move + erase to end of line */
	assert(ch(&t, 0, 2) == 'X' && ch(&t, 0, 3) == ' ' && ch(&t, 0, 1) == 'e');
	feed(&t, "\033[2J\033[H");
	assert(ch(&t, 1, 0) == ' ' && t.cx == 0 && t.cy == 0);
	feed(&t, "0123456789AB");                           /* wrap */
	assert(ch(&t, 0, 9) == '9' && ch(&t, 1, 0) == 'A' && t.cx == 2 && t.cy == 1);
	feed(&t, "\r\n2\r\n3\r\n4");                       /* scroll: row 0 drops out */
	assert(ch(&t, 0, 0) == 'A' && ch(&t, 3, 0) == '4');
	feed(&t, "\033[7mI\033[0mN");
	assert(at(&t, 3, 1)->inv == 1 && at(&t, 3, 2)->inv == 0);
	feed(&t, "\033[6n");
	assert(!strcmp(replied, "\033[4;4R"));
	feed(&t, "\033]0;title\007Z");                      /* OSC ignored */
	assert(ch(&t, 3, 3) == 'Z');
	feed(&t, "\033[1;1H\033[2Pq");                      /* delete chars */
	assert(ch(&t, 0, 0) == 'q');
	feed(&t, "\xc3\xa4");                               /* UTF-8 a-umlaut */
	assert(at(&t, 0, 1)->ch == 0xe4);
	feed(&t, "\033[?25l");
	assert(t.cursor_on == 0);

	/* PSF2 with Unicode table: glyph 1 = 'A' and U+00C4, glyph 0 = '?' */
	uint8_t psf[32 + 2 * 2 + 16];
	uint32_t hdr[8] = { 0x864ab572, 0, 32, 1, 2, 2, 2, 8 };
	memcpy(psf, hdr, 32);
	psf[32] = 0xff; psf[33] = 0x81;                    /* glyph 0 */
	psf[34] = 0x18; psf[35] = 0x3c;                    /* glyph 1 */
	uint8_t table[] = { '?', 0xff, 'A', 0xc3, 0x84, 0xfe, 'A', 0xff };
	memcpy(psf + 36, table, sizeof table);
	static struct font f;
	assert(font_parse(&f, psf, 36 + sizeof table) == 0);
	assert(f.w == 8 && f.h == 2 && f.n == 2 && f.map['A'] == 1 && f.map[0xc4] == 1 && f.map['?'] == 0);
	assert(f.map['B'] == 0xffff);

	/* rendering: 'A' at cell (1,0) scale 2 -> rows of glyph 1 */
	static uint8_t canvas[EINKD_W * EINKD_H];
	memset(canvas, 0x55, sizeof canvas);
	struct view v = { &f, 2, 4, 6, 16, 4, canvas };
	draw_cell(&v, 1, 0, 'A', 0);
	/* glyph row 0 = 0x18: pixels 3,4 on -> canvas x = 4 + 16 + 6..9 black */
	assert(canvas[6 * EINKD_W + 4 + 16 + 6] == 0 && canvas[7 * EINKD_W + 4 + 16 + 9] == 0);
	assert(canvas[6 * EINKD_W + 4 + 16 + 5] == 0xff && canvas[6 * EINKD_W + 4 + 16 + 10] == 0xff);
	draw_cell(&v, 0, 0, 'B', 1);                       /* unknown -> '?', inverted */
	/* glyph 0 = 0xff, 0x81 inverted: row 0 white, row 1 white at x0, black at x1 */
	assert(canvas[6 * EINKD_W + 4] == 0xff && canvas[8 * EINKD_W + 4] == 0xff && canvas[8 * EINKD_W + 4 + 2] == 0x00);
	printf("einkterm self-test OK\n");
	return 0;
}
#endif
