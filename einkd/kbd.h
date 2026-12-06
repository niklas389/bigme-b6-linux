/*
 * On-screen keyboard for einkterm: layout, hit test, key output, drawing (formerly einkkbd).
 *
 * Layers: abc / 123 / #+=. Shift and Ctrl apply to the next key. Bksp and the arrows repeat while
 * held (the caller does the timing). Coordinates are those of the canvas (the app's surface).
 */
#ifndef EINKD_KBD_H
#define EINKD_KBD_H
#include "psf.h"

#define KBD_ROWS 4
#define KBD_UNITS 20                     /* half-key units per row */

enum kind { K_CHAR, K_SHIFT, K_CTRL, K_LAYER, K_SEQ };
struct key { const char *label; enum kind kind; const char *out; int w; };

#define C(s) { s, K_CHAR, s, 2 }
#define LAYER(l, n, w) { l, K_LAYER, n, w }
#define SHIFT { "Shift", K_SHIFT, "", 3 }
#define KCTRL(w) { "Ctrl", K_CTRL, "", w }
#define BKSP { "Bksp", K_SEQ, "\x7f", 3 }
#define ENTER { "Enter", K_SEQ, "\r", 5 }
#define SPACE(w) { "", K_SEQ, " ", w }
#define LEFT { "\xe2\x86\x90", K_SEQ, "\x1b[D", 2 }
#define RIGHT { "\xe2\x86\x92", K_SEQ, "\x1b[C", 2 }
#define END { NULL, K_CHAR, NULL, 0 }

static const struct key LAYOUT[3][KBD_ROWS][12] = {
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

struct kbd {
	int top, rowh, layer, shift, ctrl;   /* keyboard from canvas row top, KBD_ROWS rows of rowh */
	const struct font *font;
	const struct canvas *cv;
};

struct box { int x0, y0, x1, y1; };      /* inclusive canvas rect */

static int kbd_bottom(const struct kbd *k) { return k->top + KBD_ROWS * k->rowh; }

static struct box key_box(const struct kbd *k, int row, int u0, int w)
{
	int W = k->cv->w;
	return (struct box){ u0 * W / KBD_UNITS + 3, k->top + row * k->rowh + 6,
			     (u0 + w) * W / KBD_UNITS - 4, k->top + (row + 1) * k->rowh - 3 };
}

/* Key under (x, y) in the current layer, or NULL; *bx receives its rectangle. */
__attribute__((unused)) static const struct key *key_at(const struct kbd *k, int x, int y, struct box *bx)
{
	if (y < k->top || y >= kbd_bottom(k) || x < 0 || x >= k->cv->w) return NULL;
	int row = (y - k->top) / k->rowh, u = 0;
	for (const struct key *key = LAYOUT[k->layer][row]; key->label; u += key->w, key++) {
		int x1 = (u + key->w) * k->cv->w / KBD_UNITS;
		if (x < x1) {
			if (bx) *bx = key_box(k, row, u, key->w);
			return key;
		}
	}
	return NULL;
}

/* Bytes a key produces with the current modifiers; updates layer/modifier state. */
__attribute__((unused)) static int key_output(struct kbd *k, const struct key *key, char *out, size_t n)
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

/* Keys that repeat while held: Bksp and the arrows. */
__attribute__((unused)) static int key_repeats(const struct key *key)
{
	return key->kind == K_SEQ && (!strcmp(key->out, "\x7f") || key->out[0] == 0x1b);
}

static void fill_box(const struct canvas *cv, struct box b, uint8_t v)
{
	for (int y = b.y0; y <= b.y1; y++) memset(cv->p + (size_t)y * cv->w + b.x0, v, (size_t)(b.x1 - b.x0 + 1));
}

static void draw_key(struct kbd *k, const struct key *key, struct box b, int inv)
{
	int active = (key->kind == K_SHIFT && k->shift) || (key->kind == K_CTRL && k->ctrl);
	inv ^= active;
	fill_box(k->cv, b, 0x00);                                       /* 2 px border */
	fill_box(k->cv, (struct box){ b.x0 + 2, b.y0 + 2, b.x1 - 2, b.y1 - 2 }, inv ? 0x00 : 0xff);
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
	for (int i = 0; i < n; i++) font_draw(k->cv, k->font, x + i * k->font->w * s, y, s, cps[i], inv);
}

/* Whole keyboard area incl. the separator line; returns it. */
__attribute__((unused)) static struct box kbd_draw_all(struct kbd *k)
{
	struct box all = { 0, k->top, k->cv->w - 1, kbd_bottom(k) - 1 };
	fill_box(k->cv, all, 0xff);
	fill_box(k->cv, (struct box){ 0, k->top, k->cv->w - 1, k->top + 2 }, 0x00);   /* separator */
	for (int row = 0; row < KBD_ROWS; row++) {
		int u = 0;
		for (const struct key *key = LAYOUT[k->layer][row]; key->label; u += key->w, key++)
			draw_key(k, key, key_box(k, row, u, key->w), 0);
	}
	return all;
}

#endif
