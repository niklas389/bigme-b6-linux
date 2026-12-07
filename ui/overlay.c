/*
 * b6-overlay: einkd overlay (role overlay): display settings of the focused app (docs/eink-center.md).
 * einkd opens it on a tap on the status bar or a swipe down from the top edge, draws it over the app
 * (below the bar if the bar is visible) and closes it on a touch outside or Back.
 *
 * Main page (short; later also frontlight, WiFi):
 *   Display: <app>
 *   [Default][Magazine][Comic][Video][Custom]       preset: applies it and closes the overlay
 *   [Advanced...] [Keys...] [Full refresh] [Close]
 *
 * Advanced page (Niklas 2026-12-07: advanced settings on a sub page):
 *   Display: <app> - Advanced
 *   Waveform        [Fast][A2][HD][Regal]           settings: the app's Custom values; a change
 *   Auto clean      [Off][On]                       selects Custom and keeps the overlay open
 *   Refresh every   [Off][3][6][12]                 (full refresh after N updates)
 *   Scroll in A2    [Off][On]
 *   Contrast        [-30][0][+20][+40][+60]         image settings (einkd's table, step 4b)
 *   Brightness      [-40][-20][0][+20][+40]
 *   Dark level      [Off][20][40][60]               black point
 *   Bleach          [Off][20][40][60]               white point (lighter background)
 *   Text enhance    [Off][20][40][60]               sharpening (einkd, step 5)
 *   Anti-flicker    [Off][On]                       driver: dithering of DU/A2 updates
 *   [Back]                            [Close]
 *
 * Keys page (Niklas 2026-12-07: soft keys configurable; einkd CTL_KEYS, /etc/b6-keys.conf):
 *   Soft keys
 *   Key 1 (left)    [Menu]                          a tap opens the choice page for that key
 *   ...
 *   Key 5 (right)   [Eink Center]
 *   [Back]                            [Close]
 * Choice page: "Soft key N", the actions in three groups (System, Apps from the app list, KOReader
 * dispatcher actions); a tap stores it and returns to the keys page.
 *
 * einkd shows only the current page's height (CTL_OVERLAY_HEIGHT); the overlay returns to the main
 * page when it is closed.
 * The rows show the app's effective values (einkctl app-policy), read again on every FOCUS (einkd
 * sends it on focus and profile changes). Later this becomes the quick panel (Settings app).
 * Env: B6_APPS, B6_FONT_DIR, EINKD_SOCK.
 */
#include <stdint.h>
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
	  { "default", "magazine", "comic", "video", "custom" }, NULL },      /* main page */
	{ "Waveform", "mode", { "Fast", "A2", "HD", "Regal", "" }, { "fast", "extreme", "hd", "regal" }, NULL },
	{ "Auto clean", "auto_clean", { "Off", "On", "" }, { "0", "1" }, NULL },   /* driver clean_a2 (Fast/A2) */
	{ "Refresh every", "clean_every", { "Off", "3", "6", "12", "" }, { "0", "3", "6", "12" }, NULL },
	{ "Scroll in A2", "scroll", { "Off", "On", "" }, { "0", "1" }, NULL },
	{ "Contrast", "contrast", { "-30", "0", "+20", "+40", "+60", "" }, { "-30", "0", "20", "40", "60" }, NULL },
	{ "Brightness", "brightness", { "-40", "-20", "0", "+20", "+40", "" }, { "-40", "-20", "0", "20", "40" }, NULL },
	{ "Dark level", "dark", { "Off", "20", "40", "60", "" }, { "0", "20", "40", "60" }, NULL },
	{ "Bleach", "bleach", { "Off", "20", "40", "60", "" }, { "0", "20", "40", "60" }, NULL },
	{ "Text enhance", "text_enhance", { "Off", "20", "40", "60", "" }, { "0", "20", "40", "60" }, NULL },
	{ "Anti-flicker", "anti_flicker", { "Off", "On", "" }, { "0", "1" }, NULL },
};
#define NROWS (int)(sizeof rows / sizeof rows[0])

static struct b6lv ui;
static struct app apps[APPS_MAX];
static int napps;
/* Soft key actions (einkd: docs/user-environment.md), in the choice page's groups. */
#define NKEYS 5
struct action { const char *title, *value; };
static const struct action sys_actions[] = {
	{ "Menu", "menu" }, { "Home", "home" }, { "Back", "back" }, { "Eink Center", "overlay" },
	{ "Full refresh", "refresh" }, { "Sleep", "sleep" }, { "Frontlight", "light" },
	{ "Next page", "next" }, { "Prev. page", "prev" }, { "Nothing", "none" },
};
static const struct action ko_actions[] = {      /* KOReader dispatcher ids (frontend/dispatcher.lua) */
	{ "Contents", "ko:toc" }, { "Bookmarks", "ko:bookmark_browser" }, { "Go to page", "ko:go_to" },
	{ "Next chapter", "ko:next_chapter" }, { "Prev. chapter", "ko:prev_chapter" },
	{ "Book map", "ko:book_map" }, { "Search", "ko:fulltext_search" }, { "Night mode", "ko:night_mode" },
	{ "KOReader menu", "ko:show_menu" }, { "Bottom menu", "ko:show_config_menu" },
	{ "History", "ko:history" }, { "Frontlight dlg.", "ko:show_frontlight_dialog" },
};
#define NSYS (int)(sizeof sys_actions / sizeof sys_actions[0])
#define NKO (int)(sizeof ko_actions / sizeof ko_actions[0])
#define CHOICE_COLS 3
#define CHOICE_H 64
#define CHOICE_GAP 10
#define GROUP_H 44      /* group heading */

/* a group of the choice page: a button matrix over n actions */
struct group {
	const char *heading;
	struct action a[APPS_MAX > NKO ? (APPS_MAX > NSYS ? APPS_MAX : NSYS) : (NKO > NSYS ? NKO : NSYS)];
	int n;
	const char *map[64];
	lv_obj_t *m;
};
static struct group groups[3];
static char app_values[APPS_MAX][56], app_titles[APPS_MAX][48];

enum { P_MAIN, P_ADV, P_KEYS, P_CHOICE, NPAGES };
static lv_obj_t *title_l, *pages[NPAGES], *key_labels[NKEYS];
static int page_h[NPAGES], cur_page, cur_key;
static char app_title[64] = "-", keys[NKEYS][64];

static void show_title(void)
{
	char t[96];
	if (cur_page == P_KEYS) snprintf(t, sizeof t, "Soft keys");
	else if (cur_page == P_CHOICE) snprintf(t, sizeof t, "Soft key %d", cur_key + 1);
	else snprintf(t, sizeof t, "Display: %s%s", app_title, cur_page == P_ADV ? " - Advanced" : "");
	if (strcmp(lv_label_get_text(title_l), t)) lv_label_set_text(title_l, t);
}

/* Switch pages: the height first (einkd redraws a strip the page no longer covers), then the page. */
static void show_page(int p)
{
	cur_page = p;
	b6lv_ctl(EINKD_CTL_OVERLAY_HEIGHT, page_h[p], NULL);
	for (int k = 0; k < NPAGES; k++) lv_obj_set_hidden(pages[k], k != p);
	show_title();
	lv_obj_invalidate(lv_screen_active());
	/* the new page as a full refresh (GC16) in the next render: DU over the old page left its labels
	 * visible (panel 2026-12-07); button taps stay fast */
	ui.refresh_once = EINKD_RF_FULL;
}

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

static void advanced_clicked(lv_event_t *e) { (void)e; show_page(P_ADV); }
static void back_clicked(lv_event_t *e) { (void)e; show_page(P_MAIN); }

/* Title of an action value; the value itself if it is not in a group (set in the file by hand). */
static const char *action_title(const char *v)
{
	for (int g = 0; g < 3; g++)
		for (int i = 0; i < groups[g].n; i++)
			if (!strcmp(groups[g].a[i].value, v)) return groups[g].a[i].title;
	return v;
}

/* Read the key actions from einkd and show them. */
static void keys_read(void)
{
	struct einkd_ctl_reply r;
	memset(&r, 0, sizeof r);
	if (b6lv_ctl_text(EINKD_CTL_KEYS, 0, NULL, &r) != 0) return;
	r.text[sizeof r.text - 1] = 0;
	for (char *l = r.text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		size_t n = strcspn(l, "\n");
		if (n > 2 && l[0] >= '1' && l[0] < '1' + NKEYS && l[1] == '=')
			snprintf(keys[l[0] - '1'], sizeof keys[0], "%.*s", (int)(n - 2), l + 2);
	}
	for (int k = 0; k < NKEYS; k++) lv_label_set_text(key_labels[k], action_title(keys[k]));
}

static void keys_clicked(lv_event_t *e) { (void)e; keys_read(); show_page(P_KEYS); }
static void keys_back_clicked(lv_event_t *e) { (void)e; show_page(P_KEYS); }

static void key_row_clicked(lv_event_t *e)
{
	cur_key = (int)(intptr_t)lv_event_get_user_data(e);
	for (int g = 0; g < 3; g++) {                         /* the key's action checked */
		lv_buttonmatrix_clear_button_ctrl_all(groups[g].m, LV_BUTTONMATRIX_CTRL_CHECKED);
		for (int i = 0; i < groups[g].n; i++)
			if (!strcmp(groups[g].a[i].value, keys[cur_key]))
				lv_buttonmatrix_set_button_ctrl(groups[g].m, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED);
	}
	show_page(P_CHOICE);
}

static void choice_changed(lv_event_t *e)
{
	struct group *g = lv_event_get_user_data(e);
	uint32_t i = lv_buttonmatrix_get_selected_button(g->m);
	if (i == LV_BUTTONMATRIX_BUTTON_NONE || (int)i >= g->n) return;
	char text[96];
	snprintf(text, sizeof text, "%d=%s", cur_key + 1, g->a[i].value);
	b6lv_ctl_text(EINKD_CTL_KEYS, 0, text, NULL);
	keys_read();
	show_page(P_KEYS);
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_HIDDEN) {                       /* closed: open on the main page next time */
		if (cur_page != P_MAIN) show_page(P_MAIN);
		return;
	}
	if (m->h.type != EINKD_FOCUS) return;
	char name[33], t[48];
	memcpy(name, m->focus.name, 32);
	name[32] = 0;
	apps_title(apps, napps, name, m->focus.role, t, sizeof t);
	snprintf(app_title, sizeof app_title, "%s", m->focus.surface ? t : "-");
	show_title();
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

static lv_obj_t *page(lv_obj_t *scr, int w, int h)
{
	lv_obj_t *p = lv_obj_create(scr);
	lv_obj_remove_style_all(p);
	lv_obj_set_pos(p, 0, 0);
	lv_obj_set_size(p, w, h);
	lv_obj_set_scrollable(p, false);
	lv_obj_set_style_border_side(p, LV_BORDER_SIDE_BOTTOM, 0);   /* the page's lower edge */
	lv_obj_set_style_border_width(p, 4, 0);
	lv_obj_set_style_border_color(p, lv_color_black(), 0);
	return p;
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

	int w = ui.c.w;
	title_l = lv_label_create(scr);
	if (bold) lv_obj_set_style_text_font(title_l, bold, 0);
	lv_label_set_text(title_l, "Display");
	lv_obj_set_pos(title_l, MARGIN, 18);

	/* main page: presets, then Advanced / Keys / Full refresh / Close */
	int h = page_h[P_MAIN] = TOP + ROW_H + ROW_GAP + BOTTOM_H + MARGIN;
	lv_obj_t *pm = pages[P_MAIN] = page(scr, w, h);
	matrix(pm, &rows[0], MARGIN, TOP, w - 2 * MARGIN, text);
	int bw = (w - 2 * MARGIN - 3 * ROW_GAP) / 4, by = TOP + ROW_H + ROW_GAP;
	button(pm, "Advanced...", text, MARGIN, by, bw, advanced_clicked);
	button(pm, "Keys...", text, MARGIN + bw + ROW_GAP, by, bw, keys_clicked);
	button(pm, "Full refresh", text, MARGIN + 2 * (bw + ROW_GAP), by, bw, refresh_clicked);
	button(pm, "Close", text, MARGIN + 3 * (bw + ROW_GAP), by, bw, close_clicked);

	/* advanced page: one row per setting, then Back / Close */
	page_h[P_ADV] = TOP + (NROWS - 1) * (ROW_H + ROW_GAP) + BOTTOM_H + MARGIN;
	lv_obj_t *pa = pages[P_ADV] = page(scr, w, page_h[P_ADV]);
	for (int k = 1; k < NROWS; k++) {
		int y = TOP + (k - 1) * (ROW_H + ROW_GAP);
		lv_obj_t *l = lv_label_create(pa);
		if (text) lv_obj_set_style_text_font(l, text, 0);
		lv_label_set_text(l, rows[k].label);
		lv_obj_set_pos(l, MARGIN, y + ROW_H / 2 - 18);
		matrix(pa, &rows[k], MARGIN + LABEL_W, y, w - 2 * MARGIN - LABEL_W, text);
	}
	int bw2 = (w - 2 * MARGIN - ROW_GAP) / 2, by2 = TOP + (NROWS - 1) * (ROW_H + ROW_GAP);
	button(pa, "Back", text, MARGIN, by2, bw2, back_clicked);
	button(pa, "Close", text, MARGIN + bw2 + ROW_GAP, by2, bw2, close_clicked);

	/* keys page: one row per soft key (a button with the action), then Back / Close */
	page_h[P_KEYS] = TOP + NKEYS * (ROW_H + ROW_GAP) + BOTTOM_H + MARGIN;
	lv_obj_t *pk = pages[P_KEYS] = page(scr, w, page_h[P_KEYS]);
	static const char *const key_names[NKEYS] = { "Key 1 (left)", "Key 2", "Key 3", "Key 4", "Key 5 (right)" };
	for (int k = 0; k < NKEYS; k++) {
		int y = TOP + k * (ROW_H + ROW_GAP);
		lv_obj_t *l = lv_label_create(pk);
		if (text) lv_obj_set_style_text_font(l, text, 0);
		lv_label_set_text(l, key_names[k]);
		lv_obj_set_pos(l, MARGIN, y + ROW_H / 2 - 18);
		lv_obj_t *b = lv_button_create(pk);
		lv_obj_remove_style_all(b);
		lv_obj_set_pos(b, MARGIN + LABEL_W, y);
		lv_obj_set_size(b, w - 2 * MARGIN - LABEL_W, ROW_H);
		style_box(b, LV_PART_MAIN);
		lv_obj_add_event_cb(b, key_row_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)k);
		key_labels[k] = lv_label_create(b);
		if (text) lv_obj_set_style_text_font(key_labels[k], text, 0);
		lv_label_set_text(key_labels[k], "-");
		lv_obj_center(key_labels[k]);
	}
	int by3 = TOP + NKEYS * (ROW_H + ROW_GAP);
	button(pk, "Back", text, MARGIN, by3, bw2, back_clicked);
	button(pk, "Close", text, MARGIN + bw2 + ROW_GAP, by3, bw2, close_clicked);

	/* choice page: System, Apps, KOReader groups, then Back (to the keys page) */
	groups[0].heading = "System";
	groups[1].heading = "Apps";
	groups[2].heading = "KOReader";
	for (int i = 0; i < NSYS; i++) groups[0].a[groups[0].n++] = sys_actions[i];
	for (int i = 0; i < napps; i++) {
		snprintf(app_titles[i], sizeof app_titles[i], "%.47s", apps[i].name);
		snprintf(app_values[i], sizeof app_values[i], "app:%.47s", apps[i].name);
		groups[1].a[groups[1].n++] = (struct action){ app_titles[i], app_values[i] };
	}
	for (int i = 0; i < NKO; i++) groups[2].a[groups[2].n++] = ko_actions[i];
	lv_obj_t *pc = pages[P_CHOICE] = page(scr, w, 100);
	int y = TOP;
	for (int g = 0; g < 3; g++) {
		struct group *gr = &groups[g];
		if (!gr->n) continue;
		lv_obj_t *l = lv_label_create(pc);
		if (bold) lv_obj_set_style_text_font(l, bold, 0);
		lv_label_set_text(l, gr->heading);
		lv_obj_set_pos(l, MARGIN, y);
		y += GROUP_H;
		int m = 0;
		for (int i = 0; i < gr->n; i++) {
			if (i && i % CHOICE_COLS == 0) gr->map[m++] = "\n";
			gr->map[m++] = gr->a[i].title;
		}
		int pad = (CHOICE_COLS - gr->n % CHOICE_COLS) % CHOICE_COLS;   /* short last row: hidden fillers */
		for (int i = 0; i < pad; i++) gr->map[m++] = " ";
		gr->map[m] = "";
		int nr = (gr->n + CHOICE_COLS - 1) / CHOICE_COLS, mh = nr * CHOICE_H + (nr - 1) * CHOICE_GAP;
		gr->m = lv_buttonmatrix_create(pc);
		lv_obj_remove_style_all(gr->m);
		lv_obj_set_pos(gr->m, MARGIN, y);
		lv_obj_set_size(gr->m, w - 2 * MARGIN, mh);
		lv_obj_set_style_pad_column(gr->m, 10, 0);
		lv_obj_set_style_pad_row(gr->m, CHOICE_GAP, 0);
		style_box(gr->m, LV_PART_ITEMS);
		if (text) lv_obj_set_style_text_font(gr->m, text, LV_PART_ITEMS);
		lv_buttonmatrix_set_map(gr->m, gr->map);
		lv_buttonmatrix_set_button_ctrl_all(gr->m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
		lv_buttonmatrix_set_one_checked(gr->m, true);
		for (int i = 0; i < pad; i++)
			lv_buttonmatrix_set_button_ctrl(gr->m, (uint32_t)(gr->n + i), LV_BUTTONMATRIX_CTRL_HIDDEN);
		lv_obj_add_event_cb(gr->m, choice_changed, LV_EVENT_VALUE_CHANGED, gr);
		y += mh + ROW_GAP;
	}
	button(pc, "Back", text, MARGIN, y, w - 2 * MARGIN, keys_back_clicked);
	page_h[P_CHOICE] = y + BOTTOM_H + MARGIN;
	lv_obj_set_height(pc, page_h[P_CHOICE]);
	show_page(P_MAIN);
	return b6lv_run(&ui);
}
