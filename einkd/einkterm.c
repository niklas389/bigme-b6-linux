/*
 * einkterm: text terminal app for einkd, with an on-screen keyboard.
 *
 * Runs a command on a pseudo-terminal, interprets a VT100 subset and draws the text grid into its
 * einkd surface with a PSF console font (PSF1 or PSF2, uncompressed, optional Unicode table), scaled
 * by an integer factor. The keyboard (kbd.h) takes the bottom of the surface. Input: touches and
 * soft keys from einkd, bytes written to the FIFO (default /run/einkterm.in) and, if it is a
 * terminal, einkterm's stdin.
 *
 * Usage: einkterm -f font.psf [-s scale] [-K rowh] [-m refresh] [-i fifo] [-r] [-F] [command args...]
 *   -s  integer font scale (default 2)
 *   -K  keyboard row height in pixels (default 104, 4 rows; 0 = no keyboard)
 *   -m  refresh class of text updates: auto (default), full, partial, ui, fast, a2
 *   -r  restart the command when it exits
 *   -F  full screen (no status bar)
 *   command defaults to /bin/sh
 * Soft keys (left to right): Esc, Tab, Up, Down, Ctrl-C. einkd keeps Home for the launcher while
 * one runs.
 * Example: echo 'ls -l' > /run/einkterm.in
 */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>

#include "einkd.h"
#include "einkd_client.h"
#include "kbd.h"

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

struct view { struct font *f; int scale, ox, oy, cw, ch; const struct canvas *cv; };

static void draw_cell(struct view *v, int col, int row, uint32_t c, int inv)
{
	font_draw(v->cv, v->f, v->ox + col * v->cw, v->oy + row * v->ch, v->scale, c, inv);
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

/* ---------------- external keyboard ---------------- */

/* External keyboard: the bytes a key types (0 = none). */
__attribute__((unused)) static int key_bytes(const struct einkd_key *k, char *out, size_t n)
{
	static const struct { int code; const char *out; } T[] = {
		{ KEY_ENTER, "\r" }, { KEY_KPENTER, "\r" }, { KEY_BACKSPACE, "\x7f" }, { KEY_ESC, "\x1b" },
		{ KEY_UP, "\x1b[A" }, { KEY_DOWN, "\x1b[B" }, { KEY_RIGHT, "\x1b[C" }, { KEY_LEFT, "\x1b[D" },
		{ KEY_HOME, "\x1b[H" }, { KEY_END, "\x1b[F" }, { KEY_INSERT, "\x1b[2~" }, { KEY_DELETE, "\x1b[3~" },
		{ KEY_PAGEUP, "\x1b[5~" }, { KEY_PAGEDOWN, "\x1b[6~" },
		{ KEY_F1, "\x1bOP" }, { KEY_F2, "\x1bOQ" }, { KEY_F3, "\x1bOR" }, { KEY_F4, "\x1bOS" },
		{ KEY_F5, "\x1b[15~" }, { KEY_F6, "\x1b[17~" }, { KEY_F7, "\x1b[18~" }, { KEY_F8, "\x1b[19~" },
		{ KEY_F9, "\x1b[20~" }, { KEY_F10, "\x1b[21~" }, { KEY_F11, "\x1b[23~" }, { KEY_F12, "\x1b[24~" },
	};
	const char *alt = k->mods & EINKD_MOD_ALT ? "\x1b" : "";
	if (k->code == KEY_TAB) return snprintf(out, n, "%s", k->mods & EINKD_MOD_SHIFT ? "\x1b[Z" : "\t");
	for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
		if (T[i].code == k->code) return snprintf(out, n, "%s%s", alt, T[i].out);
	if (!k->text[0] || (k->mods & EINKD_MOD_META)) return 0;
	if (k->mods & EINKD_MOD_CTRL) {             /* Ctrl+A..Z, @ [ \ ] ^ _, Ctrl+space = NUL */
		int c = (unsigned char)k->text[0], a = alt[0] != 0;
		if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
		if (c == ' ') c = '@';
		if (c < '@' || c > '_' || k->text[1]) return 0;
		out[0] = 0x1b;
		out[a] = (char)(c - '@');
		return a + 1;
	}
	return snprintf(out, n, "%s%.7s", alt, k->text);
}

#ifndef EINKTERM_SELFTEST
/* ---------------- main ---------------- */

/* Soft keys of the touch controller, left to right (docs/hardware.md) */
static const struct { int code; const char *out; } SOFTKEYS[] = {
	{ KEY_MENU, "\x1b" }, { KEY_HOME, "\t" }, { KEY_BACK, "\x1b[A" },
	{ KEY_VOLUMEDOWN, "\x1b[B" }, { KEY_VOLUMEUP, "\x03" },
	/* einkd soft key actions next / prev (docs/user-environment.md) */
	{ KEY_PAGEDOWN, "\x1b[6~" }, { KEY_PAGEUP, "\x1b[5~" },
};

static int master_fd = -1;
static int reply_pty(void *ctx, const char *s)
{
	(void)ctx;
	return (int)write(master_fd, s, strlen(s));
}

static void emit(const char *s, int n)
{
	if (n > 0 && master_fd >= 0 && write(master_fd, s, (size_t)n) < 0) perror("einkterm: write");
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

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

/* keyboard interaction state */
struct ui {
	struct einkd_conn *ec;
	struct kbd *k;
	int slot, tx, ty, down, newtouch;
	const struct key *held, *lit;
	struct box lit_box;
	long long unlit_at, repeat_at;
	char out[16];
};

static void damage_box(struct einkd_conn *ec, struct box b, int refresh)
{
	einkd_damage(ec, b.x0, b.y0, b.x1 - b.x0 + 1, b.y1 - b.y0 + 1, refresh);
}

static void press(struct ui *u)
{
	struct kbd *k = u->k;
	struct box b;
	const struct key *key = key_at(k, u->tx, u->ty, &b);
	if (!key) return;
	int layer = k->layer, mods = k->shift * 2 + k->ctrl;
	emit(u->out, key_output(k, key, u->out, sizeof u->out));
	if (k->layer != layer || k->shift * 2 + k->ctrl != mods) {     /* layer or labels changed */
		u->lit = NULL;
		damage_box(u->ec, kbd_draw_all(k), EINKD_RF_FAST);
	} else {
		if (u->lit) { draw_key(k, u->lit, u->lit_box, 0); damage_box(u->ec, u->lit_box, EINKD_RF_FAST); }
		draw_key(k, key, b, 1);
		damage_box(u->ec, b, EINKD_RF_FAST);
		u->lit = key; u->lit_box = b; u->unlit_at = now_ms() + 150;
	}
	u->held = key_repeats(key) ? key : NULL;
	u->repeat_at = now_ms() + 500;
}

/* Events from einkd: touch (MT protocol B, surface coordinates, first slot only) and soft keys. */
static void on_input(struct ui *u, const struct einkd_input *in)
{
	for (int i = 0; i < in->count && i < EINKD_INPUT_MAX; i++) {
		const struct einkd_event *e = &in->ev[i];
		if (e->type == EV_KEY && e->value == 1) {
			for (size_t s = 0; s < sizeof SOFTKEYS / sizeof SOFTKEYS[0]; s++)
				if (SOFTKEYS[s].code == e->code) emit(SOFTKEYS[s].out, (int)strlen(SOFTKEYS[s].out));
		} else if (e->type == EV_ABS) {
			if (e->code == ABS_MT_SLOT) u->slot = e->value;
			else if (u->slot != 0) continue;
			else if (e->code == ABS_MT_TRACKING_ID) {
				if (e->value >= 0) { u->down = 1; u->newtouch = 1; }
				else { u->down = 0; u->held = NULL; }
			} else if (e->code == ABS_MT_POSITION_X) u->tx = e->value;
			else if (e->code == ABS_MT_POSITION_Y) u->ty = e->value;
		} else if (e->type == EV_SYN && e->code == SYN_REPORT && u->newtouch) {
			u->newtouch = 0;
			if (u->k->rowh) press(u);
		}
	}
}

int main(int argc, char **argv)
{
	const char *font_path = NULL, *fifo = "/run/einkterm.in";
	int scale = 2, refresh = EINKD_RF_AUTO, respawn = 0, rowh = 104, fullscreen = 0, c;
	static char *def_cmd[] = { "/bin/sh", NULL };
	while ((c = getopt(argc, argv, "+f:s:K:m:i:rF")) != -1) {
		switch (c) {
		case 'f': font_path = optarg; break;
		case 's': scale = atoi(optarg); break;
		case 'K': rowh = atoi(optarg); break;
		case 'm': refresh = einkd_lookup(einkd_refresh_names, EINKD_RF_N, optarg); break;
		case 'i': fifo = optarg; break;
		case 'r': respawn = 1; break;
		case 'F': fullscreen = 1; break;
		default: goto usage;
		}
	}
	if (!font_path || scale < 1 || scale > 8 || refresh < 0 || (rowh && (rowh < 40 || rowh > 200))) goto usage;
	char **cmd = optind < argc ? argv + optind : def_cmd;

	static struct font font;
	if (font_load(&font, font_path) < 0) { fprintf(stderr, "einkterm: cannot load PSF font %s\n", font_path); return 1; }
	struct einkd_conn ec;
	if (einkd_connect(&ec, EINKD_ROLE_APP, (fullscreen ? EINKD_FL_FULLSCREEN : 0) | EINKD_FL_KEYS, "einkterm") < 0) {
		perror("einkterm: connect to einkd");
		return 1;
	}
	fcntl(ec.fd, F_SETFL, O_NONBLOCK);
	struct canvas cv = { ec.mem, ec.stride, ec.h };
	int kh = KBD_ROWS * rowh, bottom = rowh ? 12 : 0;   /* keyboard 12 px above the screen edge */
	struct kbd k = { cv.h - kh - bottom, rowh, 0, 0, 0, &font, &cv };
	int height = cv.h - kh - bottom - (rowh ? 8 : 0);  /* 8 px gap above the keyboard */
	struct view v = { &font, scale, 0, 0, font.w * scale, font.h * scale, &cv };
	int cols = cv.w / v.cw, rows = height / v.ch;
	if (rows < 1 || cols < 1) goto usage;
	v.ox = (cv.w - cols * v.cw) / 2;
	v.oy = (height - rows * v.ch) / 2;
	struct term t;
	if (term_init(&t, cols, rows) < 0) return 1;
	t.reply = reply_pty;
	memset(cv.p, 0xff, (size_t)cv.w * cv.h);
	if (rowh) kbd_draw_all(&k);
	einkd_damage(&ec, 0, 0, 0, 0, EINKD_RF_FULL);
	fprintf(stderr, "einkterm: surface %dx%d+%d+%d, %dx%d font, scale %d, %d cols x %d rows, keyboard %s\n",
		cv.w, cv.h, ec.x, ec.y, font.w, font.h, scale, cols, rows, rowh ? "on" : "off");

	unlink(fifo);
	if (mkfifo(fifo, 0666) < 0) perror("einkterm: mkfifo");
	int in = open(fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	int use_stdin = isatty(0);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);

	pid_t child = spawn(cmd, cols, rows);
	if (child < 0) return 1;
	struct ui u = { .ec = &ec, .k = &k, .tx = -1, .ty = -1, .lit_box = { 0, 0, -1, -1 } };
	int pcx = -1, pcy = -1, first, last, ret = 0;
	static uint8_t buf[65536];
	while (!stop) {
		long long now = now_ms(), next = -1;
		if (u.lit && now >= u.unlit_at) {           /* end of the press highlight */
			draw_key(&k, u.lit, u.lit_box, 0);
			damage_box(&ec, u.lit_box, EINKD_RF_FAST);
			u.lit = NULL;
		}
		if (u.held && u.down && now >= u.repeat_at) {   /* auto-repeat */
			emit(u.out, key_output(&k, u.held, u.out, sizeof u.out));
			u.repeat_at = now + 100;
		}
		if (u.lit) next = u.unlit_at;
		if (u.held && u.down && (next < 0 || u.repeat_at < next)) next = u.repeat_at;
		struct pollfd p[4] = { { master_fd, POLLIN, 0 }, { in, POLLIN, 0 }, { use_stdin ? 0 : -1, POLLIN, 0 },
				       { ec.fd, POLLIN, 0 } };
		if (poll(p, 4, next < 0 ? -1 : (int)(next > now ? next - now : 0)) < 0 && errno != EINTR) break;
		if (p[0].revents) {
			ssize_t n;
			int eof = 0;
			while ((n = read(master_fd, buf, sizeof buf)) > 0)
				for (ssize_t i = 0; i < n; i++) term_byte(&t, buf[i]);
			if (n == 0 || (n < 0 && errno == EIO)) eof = 1;
			if (eof) {
				waitpid(child, NULL, 0);
				close(master_fd);
				master_fd = -1;
				const char *msg = "\r\n[process exited]\r\n";
				for (const char *s = msg; *s; s++) term_byte(&t, (uint8_t)*s);
				if (respawn) { sleep(1); child = spawn(cmd, cols, rows); if (child < 0) break; }
				else stop = 1;
			}
		}
		for (int i = 1; i < 3; i++) {
			if (!(p[i].revents & POLLIN)) continue;
			ssize_t n = read(p[i].fd, buf, sizeof buf);
			emit((const char *)buf, (int)n);
		}
		if (p[3].revents) {
			union einkd_msg m;
			int type;
			while ((type = einkd_recv(&ec, &m)) > 0)
				if (type == EINKD_INPUT) on_input(&u, &m.input);
				else if (type == EINKD_KEY && m.key.value) {
					char b[16];
					emit(b, key_bytes(&m.key, b, sizeof b));
				}
			if (type == 0 || (type < 0 && errno != EAGAIN && errno != EINTR)) {
				fprintf(stderr, "einkterm: lost einkd\n");
				ret = 1;
				break;
			}
		}
		if (t.cx != pcx || t.cy != pcy) {         /* move the cursor block */
			if (pcy >= 0 && pcy < t.rows) t.dirty[pcy] = 1;
			t.dirty[t.cy] = 1;
			pcx = t.cx; pcy = t.cy;
		}
		if (render(&t, &v, &first, &last) >= 0)
			einkd_damage(&ec, 0, v.oy + first * v.ch, cv.w, (last - first + 1) * v.ch, refresh);
	}
	if (child > 0) kill(child, SIGHUP);
	unlink(fifo);
	einkd_close(&ec);
	return ret;
usage:
	fprintf(stderr, "usage: einkterm -f font.psf [-s scale] [-K rowh] [-m refresh] [-i fifo] [-r] [-F] [command args...]\n");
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

	{       /* external keyboard */
		static const struct { int code, mods; const char *text, *want; int n; } K[] = {
			{ KEY_A, 0, "a", "a", 1 }, { KEY_A, EINKD_MOD_CTRL, "a", "\001", 1 }, { KEY_C, EINKD_MOD_CTRL, "c", "\003", 1 },
			{ KEY_LEFTBRACE, EINKD_MOD_CTRL, "[", "\033", 1 }, { KEY_SPACE, EINKD_MOD_CTRL, " ", "\0", 1 },
			{ KEY_X, EINKD_MOD_ALT, "x", "\033x", 2 }, { KEY_X, EINKD_MOD_ALT | EINKD_MOD_CTRL, "x", "\033\030", 2 },
			{ KEY_1, EINKD_MOD_CTRL, "1", "", 0 }, { KEY_A, EINKD_MOD_META, "a", "", 0 }, { KEY_LEFTSHIFT, 1, "", "", 0 },
			{ KEY_SEMICOLON, 0, "\xc3\xb6", "\xc3\xb6", 2 }, { KEY_ENTER, 0, "", "\r", 1 }, { KEY_BACKSPACE, 0, "", "\x7f", 1 },
			{ KEY_UP, 0, "", "\033[A", 3 }, { KEY_TAB, 0, "", "\t", 1 }, { KEY_TAB, EINKD_MOD_SHIFT, "", "\033[Z", 3 },
			{ KEY_ESC, 0, "", "\033", 1 }, { KEY_DELETE, 0, "", "\033[3~", 4 },
		};
		for (size_t i = 0; i < sizeof K / sizeof K[0]; i++) {
			struct einkd_key k = { .code = (uint16_t)K[i].code, .value = 1, .mods = (uint16_t)K[i].mods };
			char b[16];
			strcpy(k.text, K[i].text);
			assert(key_bytes(&k, b, sizeof b) == K[i].n && !memcmp(b, K[i].want, (size_t)K[i].n));
		}
	}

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
	enum { CH = EINKD_H - 64 };                         /* app surface below a 64 px status bar */
	static uint8_t canvas[EINKD_W * CH];
	struct canvas cv = { canvas, EINKD_W, CH };
	memset(canvas, 0x55, sizeof canvas);
	struct view v = { &f, 2, 4, 6, 16, 4, &cv };
	draw_cell(&v, 1, 0, 'A', 0);
	/* glyph row 0 = 0x18: pixels 3,4 on -> canvas x = 4 + 16 + 6..9 black */
	assert(canvas[6 * EINKD_W + 4 + 16 + 6] == 0 && canvas[7 * EINKD_W + 4 + 16 + 9] == 0);
	assert(canvas[6 * EINKD_W + 4 + 16 + 5] == 0xff && canvas[6 * EINKD_W + 4 + 16 + 10] == 0xff);
	draw_cell(&v, 0, 0, 'B', 1);                       /* unknown -> '?', inverted */
	/* glyph 0 = 0xff, 0x81 inverted: row 0 white, row 1 white at x0, black at x1 */
	assert(canvas[6 * EINKD_W + 4] == 0xff && canvas[8 * EINKD_W + 4] == 0xff && canvas[8 * EINKD_W + 4 + 2] == 0x00);
	/* keyboard (kbd.h) in the bottom 4 x 104 px of the surface */
	for (int l = 0; l < 3; l++)
		for (int r = 0; r < KBD_ROWS; r++) {
			int un = 0;
			for (const struct key *key = LAYOUT[l][r]; key->label; key++) un += key->w;
			assert(un == KBD_UNITS);
		}
	static struct font kf;          /* 1 glyph, 8x2, all on */
	kf.w = 8; kf.h = 2; kf.n = 1; kf.bpr = 1; kf.glyphs = (uint8_t *)"\xff\xff";
	memset(kf.map, 0xff, sizeof kf.map);
	int top = CH - 4 * 104, bot = CH - 1;
	struct kbd k = { top, 104, 0, 0, 0, &kf, &cv };
	char out[16];
	struct box b;
	const struct key *key = key_at(&k, 10, top + 50, &b);              /* top-left: q */
	assert(key && !strcmp(key->label, "q") && b.x0 == 3 && b.y0 == top + 6);
	assert(key_output(&k, key, out, sizeof out) == 1 && !strcmp(out, "q"));
	key = key_at(&k, 10, top + 2 * 104 + 50, NULL);                    /* Shift */
	assert(key->kind == K_SHIFT && key_output(&k, key, out, sizeof out) == 0 && k.shift);
	key = key_at(&k, 1071, top + 50, NULL);                            /* p -> P, shift off */
	key_output(&k, key, out, sizeof out);
	assert(!strcmp(out, "P") && !k.shift);
	key = key_at(&k, 200, bot, NULL);                                  /* bottom row: 123(3) Ctrl(3) */
	assert(key->kind == K_CTRL);
	key_output(&k, key, out, sizeof out);
	key_output(&k, key_at(&k, 2 * 1072 / 10 + 10, top + 104 + 50, NULL), out, sizeof out);   /* d */
	assert(out[0] == 4 && !k.ctrl);
	key = key_at(&k, 1071, bot, NULL);
	assert(key_output(&k, key, out, sizeof out) == 1 && !strcmp(out, "\r"));
	assert(!key_repeats(key) && key_repeats(key_at(&k, 1071, top + 2 * 104 + 50, NULL)));   /* Bksp */
	key_output(&k, key_at(&k, 10, bot, NULL), out, sizeof out);         /* 123 layer */
	assert(k.layer == 1);
	key = key_at(&k, 3 * 1072 / 20 + 5, bot, NULL);                     /* left arrow */
	assert(key_output(&k, key, out, sizeof out) == 3 && !strcmp(out, "\x1b[D"));
	assert(key_at(&k, 500, top - 1, NULL) == NULL && key_at(&k, 500, CH, NULL) == NULL);
	memset(canvas, 0x55, sizeof canvas);
	struct box all = kbd_draw_all(&k);
	assert(all.y0 == top && all.y1 == bot);
	assert(canvas[top * EINKD_W + 500] == 0x00 && canvas[(top - 1) * EINKD_W + 500] == 0x55);
	assert(canvas[bot * EINKD_W + 1071] == 0xff);                    /* outside the keys: white */
	printf("einkterm self-test OK\n");
	return 0;
}
#endif
