/*
 * The system apps' design (docs/ui-design.md): tokens, fonts and widgets in the PocketBook-Line-like
 * style. Header-only; every LVGL app includes it after b6lv.h.
 *
 *   st_font(ST_TEXT|ST_BOLD|ST_ICON|ST_ICON_SMALL, px)  Noto Sans (DejaVu fallback), Tabler Icons
 *   st_header(parent, w, "Title", back_cb)      upper-case title, back arrow, line below; title label
 *   st_row(parent, x, y, w, icon, "Text", cb, ud, &value)   list row: icon, text, value, chevron
 *   st_toggle(parent, x, y, icon, "Label", cb, ud)          round toggle (checked = on)
 *   st_button(parent, "Text", x, y, w, h, cb, ud)           square button; st_primary() = black
 *   st_choice(matrix)                                       a button matrix as a row of pills
 *   st_switch(parent, x, y)                                 on/off switch (LV_STATE_CHECKED = on)
 */
#ifndef B6_STYLE_H
#define B6_STYLE_H
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "b6lv.h"

#define ST_MARGIN 48
#define ST_HEADER_H 120
#define ST_ROW_H 120
#define ST_TOGGLE 128
#define ST_BORDER 3
#define ST_RADIUS 16             /* buttons; choices and switches are pills (the owner 2026-12-07) */
#define ST_GAP 12                /* between the pills of a choice row */
#define ST_LINE 2
#define ST_GRAY lv_color_hex(0x555555)      /* secondary text */
#define ST_LIGHT lv_color_hex(0xcccccc)     /* toggle off */

#define ST_TEXT_PX 38
#define ST_SMALL_PX 32
#define ST_NOTE_PX 28
#define ST_TITLE_PX 40
#define ST_BUTTON_PX 34

/* Tabler Icons code points (tabler-icons.css, version in ui/fetch-fonts.sh) */
#define TI_ADJUSTMENTS 0xec38
#define TI_ANDROID 0xec16
#define TI_ARROW_LEFT 0xea19
#define TI_BATTERY 0xea34
#define TI_BATTERY_1 0xea2f      /* 2, 3, 4 follow */
#define TI_BATTERY_CHARGING 0xea33
#define TI_BOLT 0xea38
#define TI_BOOK 0xea39
#define TI_BULB 0xea51
#define TI_BULB_OFF 0xea50
#define TI_CHEVRON_RIGHT 0xea61
#define TI_CLOCK 0xea70
#define TI_INFO 0xeac5
#define TI_KEYBOARD 0xebd6
#define TI_MINUS 0xeaf2
#define TI_PLUS 0xeb0b
#define TI_POWER 0xeb0d
#define TI_REFRESH 0xeb13
#define TI_ANTENNA_BARS_1 0xecc7       /* 1..5: + n - 1 */
#define TI_ANTENNA_BARS_OFF 0xf0aa
#define TI_LOCK 0xeae2
#define TI_LOCK_OPEN 0xeae1
#define TI_SNOWFLAKE 0xec0b
#define TI_FLAME 0xec2c
#define TI_SETTINGS 0xeb20
#define TI_SUN 0xeb30
#define TI_SWITCH_H 0xeb31      /* switch-horizontal */
#define TI_SUN_HIGH 0xf236
#define TI_SUN_LOW 0xf237
#define TI_TERMINAL 0xebef
#define TI_TOOL 0xeb40
#define TI_USB 0xf00c
#define TI_WIFI 0xeb52
#define TI_WIFI_OFF 0xecfa
#define TI_X 0xeb55

/* ST_ICON: thin (stroke 1/24), from 56 px; ST_ICON_SMALL: regular weight (2/24) for the status bar */
enum { ST_TEXT, ST_BOLD, ST_ICON, ST_ICON_SMALL };

static inline lv_font_t *st_font(int kind, int px)
{
	static const char *const files[4][2] = {
		{ "noto/NotoSans-Regular.ttf", B6LV_FONT_TEXT },
		{ "noto/NotoSans-Bold.ttf", B6LV_FONT_BOLD },
		{ "tabler/tabler-icons-200.ttf", NULL },
		{ "tabler/tabler-icons.ttf", NULL },
	};
	static struct { int kind, px; lv_font_t *f; } cache[24];
	for (int i = 0; i < 24 && cache[i].f; i++)
		if (cache[i].kind == kind && cache[i].px == px) return cache[i].f;
	lv_font_t *f = b6lv_font(files[kind][0], px);
	if (!f && files[kind][1]) f = b6lv_font(files[kind][1], px);
	for (int i = 0; i < 24; i++)
		if (!cache[i].f) { cache[i].kind = kind; cache[i].px = px; cache[i].f = f; break; }
	return f;
}

static inline lv_obj_t *st_label(lv_obj_t *parent, int kind, int px, const char *text)
{
	lv_obj_t *l = lv_label_create(parent);
	lv_font_t *f = st_font(kind, px);
	if (f) lv_obj_set_style_text_font(l, f, 0);
	lv_obj_set_style_text_color(l, lv_color_black(), 0);
	lv_label_set_text(l, text ? text : "");
	return l;
}

static inline lv_obj_t *st_icon(lv_obj_t *parent, uint32_t cp, int px)
{
	char b[5];
	return st_label(parent, ST_ICON, px, cp ? b6lv_utf8(cp, b) : "");
}

static inline void st_set_icon(lv_obj_t *l, uint32_t cp)
{
	char b[5];
	const char *t = cp ? b6lv_utf8(cp, b) : "";
	if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static inline void st_set_text(lv_obj_t *l, const char *t)
{
	if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static inline void st_upper(char *out, size_t n, const char *in)
{
	size_t i = 0;
	for (; in[i] && i + 1 < n; i++) out[i] = (char)toupper((unsigned char)in[i]);
	out[i] = 0;
}

static inline void st_set_title(lv_obj_t *l, const char *t)
{
	char u[96];
	st_upper(u, sizeof u, t);
	st_set_text(l, u);
}

static inline lv_obj_t *st_box(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *o = lv_obj_create(parent);
	lv_obj_remove_style_all(o);
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, w, h);
	lv_obj_set_scrollable(o, false);
	return o;
}

static inline lv_obj_t *st_hline(lv_obj_t *parent, int x, int y, int w, int t)
{
	lv_obj_t *o = st_box(parent, x, y, w, t);
	lv_obj_set_style_bg_color(o, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	return o;
}

/* Black/white inversion while pressed (and when checked, if checked != 0). */
static inline void st_invert_states(lv_obj_t *o, lv_part_t part, int checked)
{
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, part);
	lv_obj_set_style_bg_color(o, lv_color_white(), part);
	lv_obj_set_style_text_color(o, lv_color_black(), part);
	lv_obj_set_style_bg_color(o, lv_color_black(), part | LV_STATE_PRESSED);
	lv_obj_set_style_text_color(o, lv_color_white(), part | LV_STATE_PRESSED);
	if (checked) {
		lv_obj_set_style_bg_color(o, lv_color_black(), part | LV_STATE_CHECKED);
		lv_obj_set_style_text_color(o, lv_color_white(), part | LV_STATE_CHECKED);
	}
}

/* Header: back arrow (if cb), upper-case title, 2 px line at the bottom. Returns the title label. */
static inline lv_obj_t *st_header(lv_obj_t *parent, int w, const char *title, lv_event_cb_t back_cb, void *ud)
{
	int tx = ST_MARGIN;
	if (back_cb) {
		lv_obj_t *b = lv_button_create(parent);
		lv_obj_remove_style_all(b);
		lv_obj_set_pos(b, 0, 0);
		lv_obj_set_size(b, ST_HEADER_H, ST_HEADER_H - ST_LINE);
		st_invert_states(b, LV_PART_MAIN, 0);
		lv_obj_add_event_cb(b, back_cb, LV_EVENT_CLICKED, ud);
		lv_obj_t *ic = st_icon(b, TI_ARROW_LEFT, 64);
		lv_obj_set_style_text_color(ic, lv_color_black(), 0);
		lv_obj_set_style_text_color(ic, lv_color_white(), LV_STATE_PRESSED);
		lv_obj_set_event_bubble(ic, true);
		lv_obj_center(ic);
		tx = ST_HEADER_H;
	}
	lv_obj_t *t = st_label(parent, ST_BOLD, ST_TITLE_PX, "");
	lv_obj_set_width(t, w - tx - ST_MARGIN);
	lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
	st_set_title(t, title);
	lv_obj_set_pos(t, tx, (ST_HEADER_H - ST_LINE - ST_TITLE_PX * 4 / 3) / 2);
	st_hline(parent, 0, ST_HEADER_H - ST_LINE, w, ST_LINE);
	return t;
}

/* List row: icon (0 = none), text, value label (gray, right; *value if not NULL), chevron if cb. */
static inline lv_obj_t *st_row(lv_obj_t *parent, int x, int y, int w, uint32_t icon, const char *text,
			       lv_event_cb_t cb, void *ud, lv_obj_t **value)
{
	lv_obj_t *r = lv_button_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_pos(r, x, y);
	lv_obj_set_size(r, w, ST_ROW_H);
	st_invert_states(r, LV_PART_MAIN, 0);
	lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_border_width(r, 1, 0);
	lv_obj_set_style_border_color(r, lv_color_black(), 0);
	if (cb) lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, ud);
	int tx = ST_MARGIN;
	if (icon) {
		lv_obj_t *ic = st_icon(r, icon, 60);
		lv_obj_set_style_text_color(ic, lv_color_white(), LV_STATE_PRESSED);
		lv_obj_align(ic, LV_ALIGN_LEFT_MID, ST_MARGIN, 0);
		tx = ST_MARGIN + 92;
	}
	lv_obj_t *l = st_label(r, ST_TEXT, ST_TEXT_PX, text);
	lv_obj_set_style_text_color(l, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_align(l, LV_ALIGN_LEFT_MID, tx, 0);
	int rx = ST_MARGIN;
	if (cb) {
		lv_obj_t *ch = st_icon(r, TI_CHEVRON_RIGHT, 48);
		lv_obj_set_style_text_color(ch, lv_color_white(), LV_STATE_PRESSED);
		lv_obj_align(ch, LV_ALIGN_RIGHT_MID, -ST_MARGIN + 12, 0);
		rx = ST_MARGIN + 52;
	}
	lv_obj_t *v = st_label(r, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_set_style_text_color(v, ST_GRAY, 0);
	lv_obj_set_style_text_color(v, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_width(v, w / 2 - rx);
	lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(v, LV_ALIGN_RIGHT_MID, -rx, 0);
	if (value) *value = v;
	return r;
}

/* Round toggle with a label below; LV_STATE_CHECKED = on (black). The toggle itself is returned; the
 * caller sets/clears LV_STATE_CHECKED. Width of the whole item: ST_TOGGLE + 40. */
static inline lv_obj_t *st_toggle(lv_obj_t *parent, int x, int y, uint32_t icon, const char *label,
				  lv_event_cb_t cb, void *ud, lv_obj_t **label_out)
{
	lv_obj_t *c = lv_button_create(parent);
	lv_obj_remove_style_all(c);
	lv_obj_set_pos(c, x + 20, y);
	lv_obj_set_size(c, ST_TOGGLE, ST_TOGGLE);
	lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(c, ST_LIGHT, 0);
	lv_obj_set_style_bg_color(c, lv_color_black(), LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(c, lv_color_black(), LV_STATE_PRESSED);
	lv_obj_set_style_text_color(c, lv_color_black(), 0);
	lv_obj_set_style_text_color(c, lv_color_white(), LV_STATE_CHECKED);
	lv_obj_set_style_text_color(c, lv_color_white(), LV_STATE_PRESSED);
	if (cb) lv_obj_add_event_cb(c, cb, LV_EVENT_CLICKED, ud);
	char b[5];
	lv_obj_t *ic = lv_label_create(c);
	lv_font_t *f = st_font(ST_ICON, 72);
	if (f) lv_obj_set_style_text_font(ic, f, 0);
	lv_label_set_text(ic, b6lv_utf8(icon, b));
	lv_obj_center(ic);
	lv_obj_t *l = st_label(parent, ST_TEXT, ST_NOTE_PX + 2, label);
	lv_obj_set_width(l, ST_TOGGLE + 40);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(l, x, y + ST_TOGGLE + 10);
	if (label_out) *label_out = l;
	return c;
}

/* Square button with a centred label (text or an icon if text is NULL and icon != 0). */
static inline lv_obj_t *st_button_icon(lv_obj_t *parent, const char *text, uint32_t icon, int x, int y, int w,
				       int h, lv_event_cb_t cb, void *ud)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, h);
	st_invert_states(b, LV_PART_MAIN, 1);
	lv_obj_set_style_border_width(b, ST_BORDER, 0);
	lv_obj_set_style_border_color(b, lv_color_black(), 0);
	lv_obj_set_style_radius(b, ST_RADIUS, 0);
	if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
	lv_obj_t *l = text ? st_label(b, ST_TEXT, ST_BUTTON_PX, text) : st_icon(b, icon, 56);
	lv_obj_set_style_text_color(l, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_event_bubble(l, true);
	lv_obj_center(l);
	return b;
}

static inline lv_obj_t *st_button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
				  lv_event_cb_t cb, void *ud)
{
	return st_button_icon(parent, text, 0, x, y, w, h, cb, ud);
}

/* Primary action: black with white text (pressed: white). */
static inline void st_primary(lv_obj_t *b)
{
	lv_obj_set_style_bg_color(b, lv_color_black(), 0);
	lv_obj_set_style_bg_color(b, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_t *l = lv_obj_get_child(b, 0);
	if (l) {
		lv_obj_set_style_text_color(l, lv_color_white(), 0);
		lv_obj_set_style_text_color(l, lv_color_black(), LV_STATE_PRESSED);
	}
}

/* A button matrix as a row of pills: rounded cells with a small gap, checked = black. pressed = 0: no
 * pressed look at all (a pressed style makes LVGL redraw the whole matrix on every press: the on-screen
 * keyboard, ~1 s per key on the panel). */
static inline void st_choice_ex(lv_obj_t *m, int pressed)
{
	lv_obj_remove_style_all(m);
	lv_obj_set_style_pad_column(m, ST_GAP, 0);
	lv_obj_set_style_pad_row(m, ST_GAP, 0);
	if (pressed) st_invert_states(m, LV_PART_ITEMS, 1);
	else {
		lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS);
		lv_obj_set_style_bg_color(m, lv_color_white(), LV_PART_ITEMS);
		lv_obj_set_style_text_color(m, lv_color_black(), LV_PART_ITEMS);
		lv_obj_set_style_bg_color(m, lv_color_black(), LV_PART_ITEMS | LV_STATE_CHECKED);
		lv_obj_set_style_text_color(m, lv_color_white(), LV_PART_ITEMS | LV_STATE_CHECKED);
	}
	lv_obj_set_style_border_width(m, ST_BORDER, LV_PART_ITEMS);
	lv_obj_set_style_border_color(m, lv_color_black(), LV_PART_ITEMS);
	lv_obj_set_style_radius(m, LV_RADIUS_CIRCLE, LV_PART_ITEMS);
	lv_font_t *f = st_font(ST_TEXT, ST_BUTTON_PX - 2);
	if (f) lv_obj_set_style_text_font(m, f, LV_PART_ITEMS);
}

static inline void st_choice(lv_obj_t *m) { st_choice_ex(m, 1); }

/* On/off switch, 128 x 68: a pill with a round knob; off = white track with a black knob left, on = black
 * track with a white knob right (black and white only: fast updates without gray). */
static inline lv_obj_t *st_switch(lv_obj_t *parent, int x, int y)
{
	lv_obj_t *s = lv_switch_create(parent);
	lv_obj_remove_style_all(s);
	lv_obj_set_pos(s, x, y);
	lv_obj_set_size(s, 128, 68);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_MAIN);
	lv_obj_set_style_border_width(s, ST_BORDER, LV_PART_MAIN);
	lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_MAIN);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(s, lv_color_black(), LV_PART_INDICATOR | LV_STATE_CHECKED);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
	lv_obj_set_style_bg_color(s, lv_color_black(), LV_PART_KNOB);               /* off: black knob left */
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_KNOB | LV_STATE_CHECKED);   /* on: white right */
	lv_obj_set_style_pad_all(s, -10, LV_PART_KNOB);
	lv_obj_set_ext_click_area(s, 24);
	return s;
}

/* Slider: 8 px track with a black border, black fill, round white knob with a black border. */
static inline void st_slider(lv_obj_t *s)
{
	lv_obj_remove_style_all(s);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_MAIN);
	lv_obj_set_style_border_width(s, 2, LV_PART_MAIN);
	lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_MAIN);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_MAIN);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(s, lv_color_black(), LV_PART_INDICATOR);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_KNOB);
	lv_obj_set_style_border_width(s, 3, LV_PART_KNOB);
	lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_KNOB);
	lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
	lv_obj_set_style_pad_all(s, 18, LV_PART_KNOB);
	/* touch band ~96 px around the 16 px track: LVGL's default (LV_DPX(8)) made the slider hard to grab
	 * with a finger (the owner 2026-12-08) */
	lv_obj_set_ext_click_area(s, 40);
}

#endif
