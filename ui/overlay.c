/*
 * b6-overlay: einkd overlay (role overlay): display settings of the focused app (docs/eink-center.md).
 * einkd opens it on a tap on the status bar or a swipe down from the top edge, draws it over the app
 * (below the bar if the bar is visible) and closes it on a touch outside or Back.
 *
 * Design: docs/ui-design.md (header with the page title and X, round toggles, segmented rows).
 *
 * Main page (with the quick panel, docs/settings-app.md step 3):
 *   DISPLAY: <APP>                                X
 *   (Light) (WiFi) (Refresh) (Settings)             light on/off (b6light, light.h); WiFi: service
 *                                                   b6-wifi start/stop; Refresh: full refresh;
 *                                                   Settings: einkd CTL_LAUNCH "Settings"
 *   [-] ----o------ [+]  40 %                       light level in steps of 10 (on if off)
 *   [Default][Magazine][Comic][Video][Custom]       preset: applies it and closes the overlay
 *   Advanced                                   >
 *
 * Advanced page (the owner 2026-12-07: advanced settings on a sub page):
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
 *   POWER                                         X
 *   (Shutdown) (Reboot) (Fastboot) (Slot A)         b6-power shutdown|reboot|fastboot|slot-a (B6_POWER_CMD);
 *   <confirmation / state>                          Fastboot and Slot A need a second tap (the text says what
 *                                                   happens). Slot A = test slot since 2026-12-08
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
#include "style.h"

#define MARGIN ST_MARGIN
#define TOP (ST_HEADER_H + 30)   /* first row below the header */
#define ROW_H 84                 /* segmented rows */
#define ROW_GAP 22
#define LABEL_W 260              /* label column of the setting rows */
#define ADV_ROW_H 76             /* advanced page: 10 rows fit einkd's overlay surface (1100 px, einkd -o) */
#define ADV_GAP 18
#define LPRESET_H 76             /* main page: light presets row */
#define TOGGLE_ROW (ST_TOGGLE + 60)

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
static lv_obj_t *title_l[NPAGES], *pages[NPAGES];
static int page_h[NPAGES], cur_page;
static char app_title[64] = "-";

static void show_title(void)
{
	char t[96];
	snprintf(t, sizeof t, "Display: %s", app_title);
	st_set_title(title_l[P_MAIN], t);
	snprintf(t, sizeof t, "Advanced: %s", app_title);
	st_set_title(title_l[P_ADV], t);
	st_set_title(title_l[P_POWER], "Power");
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

static lv_obj_t *light_t, *light_l, *light_s, *light_pct_l, *light_pm, *warm_s, *warm_pct_l, *wifi_t_obj, *wifi_l;
static const char *light_pmap[LIGHT_NPRESETS + 1];
static lv_timer_t *wifi_t;
static int wifi_want = -1;                   /* switching: the state asked for, -1 = none */

static void light_show(void)
{
	int on, in, wa;
	char t[32];
	light_read(&on, &in, &wa);
	lv_obj_set_state(light_t, LV_STATE_CHECKED, on);
	st_set_text(light_l, on ? "Light" : "Light off");
	if (on) snprintf(t, sizeof t, "%d %%", in); else snprintf(t, sizeof t, "off");
	st_set_text(light_pct_l, t);
	if (lv_slider_get_value(light_s) != (on ? in : 0)) lv_slider_set_value(light_s, on ? in : 0, LV_ANIM_OFF);
	snprintf(t, sizeof t, "%d %%", wa);
	st_set_text(warm_pct_l, t);
	if (lv_slider_get_value(warm_s) != wa) lv_slider_set_value(warm_s, wa, LV_ANIM_OFF);
	int k = light_active_preset();
	lv_buttonmatrix_clear_button_ctrl_all(light_pm, LV_BUTTONMATRIX_CTRL_CHECKED);
	if (k >= 0) lv_buttonmatrix_set_button_ctrl(light_pm, k, LV_BUTTONMATRIX_CTRL_CHECKED);
}

/* light preset (b6light: day, evening, night, custom): applied, on if it was off */
static void light_preset_clicked(lv_event_t *e)
{
	(void)e;
	uint32_t k = lv_buttonmatrix_get_selected_button(light_pm);
	if (k < LIGHT_NPRESETS) light_preset((int)k);
	light_show();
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

/* slider released: that level, rounded to 10 (0 = off) */
static void light_slid(lv_event_t *e)
{
	(void)e;
	int on, in, wa, v = (lv_slider_get_value(light_s) + 5) / 10 * 10;
	light_read(&on, &in, &wa);
	if (v < 1) light_off(); else light_set(v, wa);
	light_show();
}

/* warmth: 0 = cold only, 50 = both, 100 = warm only; a change turns the light on at its kept level */
static void warm_apply(int wa)
{
	int on, in, w0;
	light_read(&on, &in, &w0);
	light_set(in < 1 ? 1 : in, wa < 0 ? 0 : wa > 100 ? 100 : wa);
	light_show();
}

static void warm_minus(lv_event_t *e) { (void)e; warm_apply((int)lv_slider_get_value(warm_s) - 10); }
static void warm_plus(lv_event_t *e) { (void)e; warm_apply((int)lv_slider_get_value(warm_s) + 10); }
static void warm_slid(lv_event_t *e) { (void)e; warm_apply(((int)lv_slider_get_value(warm_s) + 5) / 10 * 10); }

static void light_toggle(lv_event_t *e)
{
	(void)e;
	int on, in, wa;
	light_read(&on, &in, &wa);
	if (on) light_off(); else light_on();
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
	const char *t = wifi_want >= 0 ? "WiFi ..." : on ? "WiFi" : "WiFi off";
	st_set_text(wifi_l, t);
	lv_obj_set_state(wifi_t_obj, LV_STATE_CHECKED, wifi_want >= 0 ? wifi_want : on);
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
static const char *const power_actions[] = { "shutdown", "reboot", "fastboot", "slot-a" };
static const char *const power_confirm[] = {
	NULL, NULL,
	"Tap Fastboot again: the reader restarts into the bootloader (fastboot, USB to the computer).",
	"Tap again: restarts into slot A (test system). Back to this system: fastboot set_active b from the computer.",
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

static void matrix(lv_obj_t *parent, struct row *r, int x, int y, int w, int h)
{
	lv_obj_t *m = r->m = lv_buttonmatrix_create(parent);
	st_choice(m);
	lv_obj_set_pos(m, x, y);
	lv_obj_set_size(m, w, h);
	lv_buttonmatrix_set_map(m, r->map);
	lv_buttonmatrix_set_button_ctrl_all(m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(m, true);
	lv_obj_add_event_cb(m, row_changed, LV_EVENT_VALUE_CHANGED, r);
}

/* a page: white, a 3 px line at its lower edge, header with the title, X (close) and back if back_cb */
static lv_obj_t *page(lv_obj_t *scr, int w, int h, int k, lv_event_cb_t back_cb)
{
	lv_obj_t *p = st_box(scr, 0, 0, w, h);
	lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(p, lv_color_white(), 0);
	lv_obj_set_style_border_side(p, LV_BORDER_SIDE_BOTTOM, 0);   /* the page's lower edge */
	lv_obj_set_style_border_width(p, ST_BORDER, 0);
	lv_obj_set_style_border_color(p, lv_color_black(), 0);
	title_l[k] = st_header(p, w - ST_HEADER_H, "", back_cb, NULL);
	st_hline(p, w - ST_HEADER_H, ST_HEADER_H - ST_LINE, ST_HEADER_H, ST_LINE);
	lv_obj_t *x = lv_button_create(p);
	lv_obj_remove_style_all(x);
	lv_obj_set_pos(x, w - ST_HEADER_H, 0);
	lv_obj_set_size(x, ST_HEADER_H, ST_HEADER_H - ST_LINE);
	st_invert_states(x, LV_PART_MAIN, 0);
	lv_obj_add_event_cb(x, close_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *xi = st_icon(x, TI_X, 64);
	lv_obj_set_style_text_color(xi, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_event_bubble(xi, true);
	lv_obj_center(xi);
	return p;
}

/* x of toggle i of n spread over the width */
static int toggle_x(int w, int i, int n)
{
	int item = ST_TOGGLE + 40, gap = (w - 2 * MARGIN - n * item) / (n - 1);
	return MARGIN + i * (item + gap);
}

int main(void)
{
	if (b6lv_init(&ui, EINKD_ROLE_OVERLAY, 0, "overlay") < 0) return 1;
	ui.refresh = EINKD_RF_FAST;
	ui.on_msg = on_msg;
	napps = apps_load(apps, APPS_MAX);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	int w = ui.c.w;

	/* main page: toggles, light level, presets, Advanced */
	int ly = TOP + TOGGLE_ROW + 30, wy = ly + 96 + 8, py = wy + 96 + 16, my = py + LPRESET_H + 40, ay = my + 44 + ROW_H + 30;
	int h = page_h[P_MAIN] = ay + ST_ROW_H;     /* the row's line and the page edge coincide */
	lv_obj_t *pm = pages[P_MAIN] = page(scr, w, h, P_MAIN, NULL);
	light_t = st_toggle(pm, toggle_x(w, 0, 4), TOP, TI_BULB, "Light", light_toggle, NULL, &light_l);
	wifi_t_obj = st_toggle(pm, toggle_x(w, 1, 4), TOP, TI_WIFI, "WiFi", wifi_toggle, NULL, &wifi_l);
	st_toggle(pm, toggle_x(w, 2, 4), TOP, TI_REFRESH, "Full refresh", refresh_clicked, NULL, NULL);
	st_toggle(pm, toggle_x(w, 3, 4), TOP, TI_SETTINGS, "Settings", settings_clicked, NULL, NULL);
	lv_obj_t *lm = st_button_icon(pm, NULL, TI_SUN_LOW, MARGIN, ly, 96, 96, light_minus, NULL);
	lv_obj_set_style_border_width(lm, 0, 0);
	light_s = lv_slider_create(pm);
	st_slider(light_s);
	lv_slider_set_range(light_s, 0, 100);
	lv_obj_set_pos(light_s, MARGIN + 96 + 44, ly + 40);
	lv_obj_set_size(light_s, w - 2 * MARGIN - 2 * 96 - 88 - 130, 16);
	lv_obj_add_event_cb(light_s, light_slid, LV_EVENT_RELEASED, NULL);
	lv_obj_t *lp = st_button_icon(pm, NULL, TI_SUN_HIGH, w - MARGIN - 96 - 130, ly, 96, 96, light_plus, NULL);
	lv_obj_set_style_border_width(lp, 0, 0);
	light_pct_l = st_label(pm, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_set_width(light_pct_l, 110);
	lv_obj_set_style_text_align(light_pct_l, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(light_pct_l, w - MARGIN - 110, ly + 26);
	lv_obj_t *wm = st_button_icon(pm, NULL, TI_SNOWFLAKE, MARGIN, wy, 96, 96, warm_minus, NULL);
	lv_obj_set_style_border_width(wm, 0, 0);
	warm_s = lv_slider_create(pm);
	st_slider(warm_s);
	lv_slider_set_range(warm_s, 0, 100);
	lv_obj_set_pos(warm_s, MARGIN + 96 + 44, wy + 40);
	lv_obj_set_size(warm_s, w - 2 * MARGIN - 2 * 96 - 88 - 130, 16);
	lv_obj_add_event_cb(warm_s, warm_slid, LV_EVENT_RELEASED, NULL);
	lv_obj_t *wp = st_button_icon(pm, NULL, TI_FLAME, w - MARGIN - 96 - 130, wy, 96, 96, warm_plus, NULL);
	lv_obj_set_style_border_width(wp, 0, 0);
	warm_pct_l = st_label(pm, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_set_width(warm_pct_l, 110);
	lv_obj_set_style_text_align(warm_pct_l, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(warm_pct_l, w - MARGIN - 110, wy + 26);
	for (int i = 0; i < LIGHT_NPRESETS; i++) light_pmap[i] = LIGHT_PRESET_LABELS[i];
	light_pmap[LIGHT_NPRESETS] = "";
	light_pm = lv_buttonmatrix_create(pm);
	st_choice(light_pm);
	lv_obj_set_pos(light_pm, MARGIN, py);
	lv_obj_set_size(light_pm, w - 2 * MARGIN, LPRESET_H);
	lv_buttonmatrix_set_map(light_pm, light_pmap);
	lv_buttonmatrix_set_button_ctrl_all(light_pm, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(light_pm, true);
	lv_obj_add_event_cb(light_pm, light_preset_clicked, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_t *ml = st_label(pm, ST_TEXT, ST_NOTE_PX, "Refresh mode for this app");
	lv_obj_set_style_text_color(ml, ST_GRAY, 0);
	lv_obj_set_pos(ml, MARGIN, my);
	matrix(pm, &rows[0], MARGIN, my + 44, w - 2 * MARGIN, ROW_H);
	st_hline(pm, 0, ay - 1, w, 1);
	st_row(pm, 0, ay, w, TI_ADJUSTMENTS, "Advanced", advanced_clicked, NULL, NULL);
	wifi_t = lv_timer_create(wifi_tick, 1000, NULL);
	lv_timer_pause(wifi_t);
	light_show();
	wifi_show();

	/* advanced page: one row per setting */
	page_h[P_ADV] = TOP + (NROWS - 1) * (ADV_ROW_H + ADV_GAP) + 10;
	lv_obj_t *pa = pages[P_ADV] = page(scr, w, page_h[P_ADV], P_ADV, back_clicked);
	for (int k = 1; k < NROWS; k++) {
		int y = TOP + (k - 1) * (ADV_ROW_H + ADV_GAP);
		lv_obj_t *l = st_label(pa, ST_TEXT, ST_SMALL_PX, rows[k].label);
		lv_obj_set_pos(l, MARGIN, y + ADV_ROW_H / 2 - 22);
		matrix(pa, &rows[k], MARGIN + LABEL_W, y, w - 2 * MARGIN - LABEL_W, ADV_ROW_H);
	}

	/* power page: four round actions, a line for the confirmation */
	page_h[P_POWER] = TOP + TOGGLE_ROW + 110;
	lv_obj_t *pp = pages[P_POWER] = page(scr, w, page_h[P_POWER], P_POWER, NULL);
	static const struct { uint32_t icon; const char *t; } pa4[] = {
		{ TI_POWER, "Shutdown" }, { TI_REFRESH, "Reboot" }, { TI_TOOL, "Fastboot" }, { TI_SWITCH_H, "Slot A" },
	};
	for (int k = 0; k < 4; k++)
		st_toggle(pp, toggle_x(w, k, 4), TOP, pa4[k].icon, pa4[k].t, power_clicked, (void *)(intptr_t)k, NULL);
	power_l = st_label(pp, ST_TEXT, ST_NOTE_PX + 2, "");
	lv_obj_set_width(power_l, w - 2 * MARGIN);
	lv_label_set_long_mode(power_l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_pos(power_l, MARGIN, TOP + TOGGLE_ROW + 10);

	show_page(P_MAIN);
	return b6lv_run(&ui);
}
