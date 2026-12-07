/*
 * b6-overlay: einkd overlay (role overlay): display settings of the focused app (docs/eink-center.md).
 * einkd opens it on a tap on the status bar or a swipe down from the top edge, draws it over the app
 * (below the bar if the bar is visible) and closes it on a touch outside or Back.
 *
 *   Display: <app>
 *   [Default][Magazine][Comic][Video][Custom]       preset: applies it and closes the overlay
 *   Waveform        [Fast][A2][HD][Regal]           settings: the app's Custom values; a change
 *   Auto refresh    [Off][1 s][2 s][5 s]            selects Custom and keeps the overlay open
 *   Refresh every   [Off][3][6][12]                 (full refresh after N updates)
 *   Scroll in A2    [Off][On]
 *   Contrast        [-30][0][+20][+40][+60]         image settings (einkd's table, step 4b)
 *   Brightness      [-40][-20][0][+20][+40]
 *   Dark level      [Off][20][40][60]               black point
 *   Bleach          [Off][20][40][60]               white point (lighter background)
 *   [Full refresh]                    [Close]
 *
 * The rows show the app's effective values (einkctl app-policy), read again on every FOCUS (einkd
 * sends it on focus and profile changes). Later this becomes the quick panel (Settings app).
 * Env: B6_APPS, B6_FONT_DIR, EINKD_SOCK.
 */
#include <stdio.h>
#include <stdlib.h>

#include "apps.h"
#include "b6lv.h"
#include "einkd.h"

#define MARGIN 24
#define TOP 72          /* first row */
#define ROW_H 72
#define ROW_GAP 14
#define LABEL_W 240     /* label column of the setting rows */
#define BOTTOM_H 80

/* A row: buttons with their values and the policy key ("preset" = the preset row). */
struct row {
	const char *label, *key;
	const char *map[8];          /* button texts, "" terminated (LVGL button matrix map) */
	const char *values[7];       /* value sent / matched per button */
	lv_obj_t *m;
};

static struct row rows[] = {
	{ NULL, "preset", { "Default", "Magazine", "Comic", "Video", "Custom", "" },
	  { "default", "magazine", "comic", "video", "custom" }, NULL },
	{ "Waveform", "mode", { "Fast", "A2", "HD", "Regal", "" }, { "fast", "extreme", "hd", "regal" }, NULL },
	{ "Auto refresh", "auto_clean", { "Off", "1 s", "2 s", "5 s", "" }, { "0", "1000", "2000", "5000" }, NULL },
	{ "Refresh every", "clean_every", { "Off", "3", "6", "12", "" }, { "0", "3", "6", "12" }, NULL },
	{ "Scroll in A2", "scroll", { "Off", "On", "" }, { "0", "1" }, NULL },
	{ "Contrast", "contrast", { "-30", "0", "+20", "+40", "+60", "" }, { "-30", "0", "20", "40", "60" }, NULL },
	{ "Brightness", "brightness", { "-40", "-20", "0", "+20", "+40", "" }, { "-40", "-20", "0", "20", "40" }, NULL },
	{ "Dark level", "dark", { "Off", "20", "40", "60", "" }, { "0", "20", "40", "60" }, NULL },
	{ "Bleach", "bleach", { "Off", "20", "40", "60", "" }, { "0", "20", "40", "60" }, NULL },
};
#define NROWS (int)(sizeof rows / sizeof rows[0])

static struct b6lv ui;
static struct app apps[APPS_MAX];
static int napps;
static lv_obj_t *title_l;

static void close_overlay(void) { b6lv_ctl(EINKD_CTL_OVERLAY, 0, NULL); }

/* Value of key in " app=NAME preset=P mode=hd ..." into out; 0 if found. */
static int policy_value(const char *text, const char *key, char *out, size_t n)
{
	char pat[40];
	snprintf(pat, sizeof pat, " %s=", key);
	const char *p = strstr(text, pat);
	if (!p) return -1;
	p += strlen(pat);
	size_t l = strcspn(p, " \n");
	snprintf(out, n, "%.*s", (int)(l < n ? l : n - 1), p);
	return 0;
}

static void show_checked(struct row *r, const char *value)
{
	lv_buttonmatrix_clear_button_ctrl_all(r->m, LV_BUTTONMATRIX_CTRL_CHECKED);
	for (int i = 0; value && r->map[i][0]; i++)
		if (!strcmp(r->values[i], value)) lv_buttonmatrix_set_button_ctrl(r->m, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED);
}

/* Read the focused app's policy and show it. */
static void refresh_values(void)
{
	struct einkd_ctl_reply r;
	memset(&r, 0, sizeof r);
	int ok = b6lv_ctl_text(EINKD_CTL_APP_POLICY, 0, NULL, &r) == 0;
	r.text[sizeof r.text - 1] = 0;
	char text[sizeof r.text + 2], v[32];
	snprintf(text, sizeof text, " %s", r.text);          /* every key preceded by a space */
	for (int k = 0; k < NROWS; k++)
		show_checked(&rows[k], ok && policy_value(text, rows[k].key, v, sizeof v) == 0 ? v : NULL);
}

static void row_changed(lv_event_t *e)
{
	struct row *r = lv_event_get_user_data(e);
	uint32_t i = lv_buttonmatrix_get_selected_button(r->m);
	if (i == LV_BUTTONMATRIX_BUTTON_NONE || !r->map[i][0]) return;
	char text[64];
	snprintf(text, sizeof text, "%s=%s", r->key, r->values[i]);
	if (r == &rows[0]) {                                   /* preset: apply and close */
		b6lv_ctl_text(EINKD_CTL_APP_POLICY, 0, text, NULL);
		close_overlay();
		return;
	}
	b6lv_ctl_text(EINKD_CTL_APP_POLICY, EINKD_POLICY_KEEP_OVERLAY, text, NULL);
	refresh_values();                                      /* also comes with FOCUS; shown at once */
}

static void refresh_clicked(lv_event_t *e)
{
	(void)e;
	close_overlay();
	b6lv_ctl(EINKD_CTL_CLEAN, 0, NULL);
}

static void close_clicked(lv_event_t *e)
{
	(void)e;
	close_overlay();
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type != EINKD_FOCUS) return;
	char name[33], title[96], t[48];
	memcpy(name, m->focus.name, 32);
	name[32] = 0;
	apps_title(apps, napps, name, m->focus.role, t, sizeof t);
	snprintf(title, sizeof title, "Display: %s", m->focus.surface ? t : "-");
	if (strcmp(lv_label_get_text(title_l), title)) lv_label_set_text(title_l, title);
	refresh_values();
}

static void style_box(lv_obj_t *o, lv_part_t part)
{
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, part);
	lv_obj_set_style_bg_color(o, lv_color_white(), part);
	lv_obj_set_style_text_color(o, lv_color_black(), part);
	lv_obj_set_style_border_width(o, 3, part);
	lv_obj_set_style_border_color(o, lv_color_black(), part);
	lv_obj_set_style_radius(o, 12, part);
	lv_obj_set_style_bg_color(o, lv_color_black(), part | LV_STATE_CHECKED);
	lv_obj_set_style_text_color(o, lv_color_white(), part | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(o, lv_color_black(), part | LV_STATE_PRESSED);
	lv_obj_set_style_text_color(o, lv_color_white(), part | LV_STATE_PRESSED);
}

static void matrix(lv_obj_t *parent, struct row *r, int x, int y, int w, const lv_font_t *f)
{
	lv_obj_t *m = r->m = lv_buttonmatrix_create(parent);
	lv_obj_remove_style_all(m);
	lv_obj_set_pos(m, x, y);
	lv_obj_set_size(m, w, ROW_H);
	lv_obj_set_style_pad_column(m, 10, 0);
	style_box(m, LV_PART_ITEMS);
	if (f) lv_obj_set_style_text_font(m, f, LV_PART_ITEMS);
	lv_buttonmatrix_set_map(m, r->map);
	lv_buttonmatrix_set_button_ctrl_all(m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(m, true);
	lv_obj_add_event_cb(m, row_changed, LV_EVENT_VALUE_CHANGED, r);
}

static void button(lv_obj_t *parent, const char *text, const lv_font_t *f, int x, int y, int w, lv_event_cb_t cb)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, BOTTOM_H);
	style_box(b, LV_PART_MAIN);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *l = lv_label_create(b);
	if (f) lv_obj_set_style_text_font(l, f, 0);
	lv_label_set_text(l, text);
	lv_obj_center(l);
}

int main(void)
{
	if (b6lv_init(&ui, EINKD_ROLE_OVERLAY, 0, "overlay") < 0) return 1;
	ui.refresh = EINKD_RF_FAST;
	ui.on_msg = on_msg;
	napps = apps_load(apps, APPS_MAX);
	lv_font_t *bold = b6lv_font(B6LV_FONT_BOLD, 34);
	lv_font_t *text = b6lv_font(B6LV_FONT_TEXT, 30);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_border_side(scr, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_border_width(scr, 4, 0);
	lv_obj_set_style_border_color(scr, lv_color_black(), 0);

	int w = ui.c.w, h = ui.c.h;
	title_l = lv_label_create(scr);
	if (bold) lv_obj_set_style_text_font(title_l, bold, 0);
	lv_label_set_text(title_l, "Display");
	lv_obj_set_pos(title_l, MARGIN, 18);

	for (int k = 0; k < NROWS; k++) {
		int y = TOP + k * (ROW_H + ROW_GAP);
		if (!rows[k].label) {
			matrix(scr, &rows[k], MARGIN, y, w - 2 * MARGIN, text);
			continue;
		}
		lv_obj_t *l = lv_label_create(scr);
		if (text) lv_obj_set_style_text_font(l, text, 0);
		lv_label_set_text(l, rows[k].label);
		lv_obj_set_pos(l, MARGIN, y + ROW_H / 2 - 18);
		matrix(scr, &rows[k], MARGIN + LABEL_W, y, w - 2 * MARGIN - LABEL_W, text);
	}
	int bw = (w - 2 * MARGIN - ROW_GAP) / 2, by = h - MARGIN - BOTTOM_H;
	button(scr, "Full refresh", text, MARGIN, by, bw, refresh_clicked);
	button(scr, "Close", text, MARGIN + bw + ROW_GAP, by, bw, close_clicked);
	return b6lv_run(&ui);
}
