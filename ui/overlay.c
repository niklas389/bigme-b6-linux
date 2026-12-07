/*
 * b6-overlay: einkd overlay (role overlay): display settings of the focused app (docs/eink-center.md).
 * einkd opens it on a tap on the status bar or a swipe down from the top edge, draws it over the app
 * (below the bar if the bar is visible) and closes it on a touch outside or Back.
 *
 * Main page (with the quick panel, docs/settings-app.md step 3):
 *   Display: <app>
 *   [Default][Magazine][Comic][Video][Custom]       preset: applies it and closes the overlay
 *   [-] [Light 40 %] [+]  [WiFi on]  [Settings...]  light: -/+ 10 (on if off), tap = on/off (b6light,
 *                                                   light.h); WiFi: service b6-wifi start/stop;
 *                                                   Settings...: einkd CTL_LAUNCH "Settings"
 *   [Advanced...]  [Full refresh]  [Close]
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
 * Power page (docs/settings-app.md step 7; einkd sends PAGE when b6keys runs "einkctl overlay power"
 * at 1.5 s of the power key):
 *   Power
 *   [Shutdown]            [Reboot]                  b6-power shutdown|reboot (B6_POWER_CMD)
 *   [Fastboot]            [Reboot to Android]       second tap needed (text below says what happens)
 *   <confirmation / state>
 *   [Close]
 *
 * einkd shows only the current page's height (CTL_OVERLAY_HEIGHT); the overlay returns to the main
 * page when it is closed.
 * The rows show the app's effective values (einkctl app-policy), read again on every FOCUS (einkd
 * sends it on focus and profile changes). Later this becomes the quick panel (Settings app).
 * Env: B6_APPS, B6_FONT_DIR, EINKD_SOCK, B6_SYS (prefix for /run/openrc, tests), B6_WIFI_CMD (default
 * "rc-service b6-wifi"), B6_LIGHT, B6LIGHT_STATE (light.h), B6_POWER_CMD (default /usr/local/sbin/b6-power).
 */
#include <stdio.h>
#include <stdlib.h>

#include <unistd.h>

#include "apps.h"
#include "b6lv.h"
#include "einkd.h"
#include "light.h"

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
enum { P_MAIN, P_ADV, P_POWER, NPAGES };
static lv_obj_t *title_l, *pages[NPAGES];
static int page_h[NPAGES], cur_page;
static char app_title[64] = "-";

static void show_title(void)
{
	char t[96];
	if (cur_page == P_POWER) snprintf(t, sizeof t, "Power");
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

/* ---------------- quick panel: light, WiFi, Settings ---------------- */

static lv_obj_t *light_l, *wifi_l;
static lv_timer_t *wifi_t;
static int wifi_want = -1;                   /* switching: the state asked for, -1 = none */

static void light_show(void)
{
	int on, in, wa;
	char t[32];
	light_read(&on, &in, &wa);
	if (on) snprintf(t, sizeof t, "Light %d %%", in); else snprintf(t, sizeof t, "Light off");
	if (strcmp(lv_label_get_text(light_l), t)) lv_label_set_text(light_l, t);
}

static void light_step(int d)
{
	int on, in, wa;
	light_read(&on, &in, &wa);
	if (!on && d < 0) return;                /* "-" while off: stays off */
	if (!on) in = 0;                          /* "+" while off: on at the lowest step */
	in += d;
	if (in < 1) light_off(); else light_set(in > 100 ? 100 : in, wa);
	light_show();
}

static void light_minus(lv_event_t *e) { (void)e; light_step(-10); }
static void light_plus(lv_event_t *e) { (void)e; light_step(10); }

static void light_toggle(lv_event_t *e)
{
	(void)e;
	int on, in, wa;
	light_read(&on, &in, &wa);
	if (on) light_off(); else light_set(in, wa);
	light_show();
}

static int wifi_on(void)
{
	const char *r = getenv("B6_SYS");
	char p[256];
	snprintf(p, sizeof p, "%s/run/openrc/started/b6-wifi", r ? r : "");
	return access(p, F_OK) == 0;
}

static void wifi_show(void)
{
	int on = wifi_on();
	if (wifi_want >= 0 && on == wifi_want) wifi_want = -1;
	const char *t = wifi_want >= 0 ? (wifi_want ? "WiFi ..." : "WiFi ...") : on ? "WiFi on" : "WiFi off";
	if (strcmp(lv_label_get_text(wifi_l), t)) lv_label_set_text(wifi_l, t);
	if (wifi_want < 0) lv_timer_pause(wifi_t);
}

static void wifi_tick(lv_timer_t *t) { (void)t; wifi_show(); }

static void wifi_toggle(lv_event_t *e)
{
	(void)e;
	if (wifi_want >= 0) return;               /* still switching */
	const char *c = getenv("B6_WIFI_CMD");
	char cmd[200];
	wifi_want = !wifi_on();
	snprintf(cmd, sizeof cmd, "%s %s", c && *c ? c : "rc-service b6-wifi", wifi_want ? "start" : "stop");
	b6lv_spawn(cmd);
	lv_timer_resume(wifi_t);
	wifi_show();
}

static void settings_clicked(lv_event_t *e) { (void)e; b6lv_ctl_text(EINKD_CTL_LAUNCH, 0, "Settings", NULL); }

static void advanced_clicked(lv_event_t *e) { (void)e; show_page(P_ADV); }

/* ---- power page ---- */
static const char *const power_actions[] = { "shutdown", "reboot", "fastboot", "android" };
static const char *const power_confirm[] = {
	NULL, NULL,
	"Tap Fastboot again: the reader restarts into the bootloader (fastboot, USB to the computer).",
	"Tap again: Android starts. Back to Linux only from the computer: fastboot set_active b.",
};
static lv_obj_t *power_l;
static int power_pending = -1, power_busy;

static void power_note(const char *t)
{
	if (strcmp(lv_label_get_text(power_l), t)) lv_label_set_text(power_l, t);
}

static void power_clicked(lv_event_t *e)
{
	int a = (int)(intptr_t)lv_event_get_user_data(e);
	if (power_busy) return;
	if (power_confirm[a] && power_pending != a) {
		power_pending = a;
		power_note(power_confirm[a]);
		return;
	}
	const char *c = getenv("B6_POWER_CMD");
	char cmd[300];
	snprintf(cmd, sizeof cmd, "%s %s", c && *c ? c : "/usr/local/sbin/b6-power", power_actions[a]);
	power_busy = 1;
	power_pending = -1;
	power_note(a == 0 ? "Switching off..." : "Restarting...");
	b6lv_spawn(cmd);                     /* its message screen takes the focus and closes the overlay */
}

static void power_reset(void)
{
	power_pending = -1;
	power_busy = 0;
	power_note("");
}
static void back_clicked(lv_event_t *e) { (void)e; show_page(P_MAIN); }

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_HIDDEN) {                       /* closed: open on the main page next time */
		if (cur_page != P_MAIN) show_page(P_MAIN);
		power_reset();
		return;
	}
	if (m->h.type == EINKD_PAGE && m->page.page == EINKD_PAGE_POWER) {
		power_reset();
		if (cur_page != P_POWER) show_page(P_POWER);
		return;
	}
	if (m->h.type == EINKD_VISIBLE) { light_show(); wifi_show(); return; }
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

/* a quick panel button (row height); its label into *label */
static void quick(lv_obj_t *parent, const char *text, const lv_font_t *f, int x, int y, int w, lv_event_cb_t cb,
		  lv_obj_t **label)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, ROW_H);
	style_box(b, LV_PART_MAIN);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
	lv_obj_t *l = lv_label_create(b);
	if (f) lv_obj_set_style_text_font(l, f, 0);
	lv_label_set_text(l, text);
	lv_obj_center(l);
	if (label) *label = l;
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

	/* main page: presets, quick panel, then Advanced / Full refresh / Close */
	int h = page_h[P_MAIN] = TOP + 2 * (ROW_H + ROW_GAP) + BOTTOM_H + MARGIN;
	lv_obj_t *pm = pages[P_MAIN] = page(scr, w, h);
	matrix(pm, &rows[0], MARGIN, TOP, w - 2 * MARGIN, text);
	int qy = TOP + ROW_H + ROW_GAP, sw = 110, qw = (w - 2 * MARGIN - 2 * sw - 4 * ROW_GAP) / 3, x = MARGIN;
	quick(pm, "-", text, x, qy, sw, light_minus, NULL);
	x += sw + ROW_GAP;
	quick(pm, "Light", text, x, qy, qw, light_toggle, &light_l);
	x += qw + ROW_GAP;
	quick(pm, "+", text, x, qy, sw, light_plus, NULL);
	x += sw + ROW_GAP;
	quick(pm, "WiFi", text, x, qy, qw, wifi_toggle, &wifi_l);
	x += qw + ROW_GAP;
	quick(pm, "Settings...", text, x, qy, w - MARGIN - x, settings_clicked, NULL);
	wifi_t = lv_timer_create(wifi_tick, 1000, NULL);
	lv_timer_pause(wifi_t);
	light_show();
	wifi_show();
	int bw = (w - 2 * MARGIN - 2 * ROW_GAP) / 3, by = TOP + 2 * (ROW_H + ROW_GAP);
	button(pm, "Advanced...", text, MARGIN, by, bw, advanced_clicked);
	button(pm, "Full refresh", text, MARGIN + bw + ROW_GAP, by, bw, refresh_clicked);
	button(pm, "Close", text, MARGIN + 2 * (bw + ROW_GAP), by, bw, close_clicked);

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

	/* power page: 2 x 2 actions, a line for the confirmation, Close */
	int pbh = 100, pbw = (w - 2 * MARGIN - ROW_GAP) / 2, py = TOP;
	page_h[P_POWER] = TOP + 2 * (pbh + ROW_GAP) + 90 + BOTTOM_H + MARGIN;
	lv_obj_t *pp = pages[P_POWER] = page(scr, w, page_h[P_POWER]);
	static const char *const ptext[] = { "Shutdown", "Reboot", "Fastboot", "Reboot to Android" };
	for (int k = 0; k < 4; k++) {
		lv_obj_t *b = lv_button_create(pp);
		lv_obj_remove_style_all(b);
		lv_obj_set_pos(b, MARGIN + (k % 2) * (pbw + ROW_GAP), py + (k / 2) * (pbh + ROW_GAP));
		lv_obj_set_size(b, pbw, pbh);
		style_box(b, LV_PART_MAIN);
		lv_obj_add_event_cb(b, power_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)k);
		lv_obj_t *l = lv_label_create(b);
		if (bold) lv_obj_set_style_text_font(l, bold, 0);
		lv_label_set_text(l, ptext[k]);
		lv_obj_center(l);
	}
	power_l = lv_label_create(pp);
	if (text) lv_obj_set_style_text_font(power_l, text, 0);
	lv_obj_set_width(power_l, w - 2 * MARGIN);
	lv_label_set_long_mode(power_l, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(power_l, "");
	lv_obj_set_pos(power_l, MARGIN, py + 2 * (pbh + ROW_GAP));
	button(pp, "Close", text, MARGIN, py + 2 * (pbh + ROW_GAP) + 90, w - 2 * MARGIN, close_clicked);

	show_page(P_MAIN);
	return b6lv_run(&ui);
}
