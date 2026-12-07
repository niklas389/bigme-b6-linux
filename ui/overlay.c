/*
 * b6-overlay: einkd overlay (role overlay) with the refresh modes of the focused app.
 * einkd opens it on a tap on the status bar or a swipe down from the top edge, draws it over the
 * app (below the bar if the bar is visible) and closes it on a touch outside or Back.
 * Four modes (einkd presets) for the app in front, the current one inverted (none with Custom); "Full refresh";
 * "Close". A mode tap sets the app's profile (einkd stores it per app; KOReader decides per book)
 * and closes the overlay. Later this becomes the quick panel (frontlight, WiFi: Settings app).
 * Env: B6_APPS, B6_FONT_DIR, EINKD_SOCK.
 */
#include <stdio.h>

#include "apps.h"
#include "b6lv.h"
#include "einkd.h"

#define MARGIN 32
#define GAP 24

static const struct { const char *name, *desc; } MODES[EINKD_NPRESETS] = {
	[EINKD_PROF_DEFAULT] = { "Default", "fast, for text" },
	[EINKD_PROF_MAGAZINE] = { "Magazine", "HD, finer gray" },
	[EINKD_PROF_COMIC] = { "Comic", "REGAL, least ghosting" },
	[EINKD_PROF_VIDEO] = { "Video", "fastest, black and white" },
};

static struct b6lv ui;
static struct app apps[APPS_MAX];
static int napps, current = -1;
static lv_obj_t *title_l, *mode_b[EINKD_NPRESETS];

static void show_current(int p)
{
	if (p == current) return;
	current = p;
	for (int i = 0; i < EINKD_NPRESETS; i++) lv_obj_set_state(mode_b[i], LV_STATE_CHECKED, i == p);
}

static void close_overlay(void) { b6lv_ctl(EINKD_CTL_OVERLAY, 0, NULL); }

static void mode_clicked(lv_event_t *e)
{
	int p = (int)(intptr_t)lv_event_get_user_data(e);
	show_current(p);
	b6lv_ctl(EINKD_CTL_APP_PROFILE, p, NULL);
	close_overlay();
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
	snprintf(title, sizeof title, "Display mode: %s%s", m->focus.surface ? t : "-",
		 m->focus.profile == EINKD_PROF_CUSTOM ? " (Custom)" : "");
	if (strcmp(lv_label_get_text(title_l), title)) lv_label_set_text(title_l, title);
	show_current(m->focus.profile < EINKD_NPRESETS ? m->focus.profile : -1);   /* Custom: none */
}

static lv_obj_t *button(lv_obj_t *parent, int w, int h)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_size(b, w, h);
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(b, lv_color_white(), 0);
	lv_obj_set_style_text_color(b, lv_color_black(), 0);
	lv_obj_set_style_bg_color(b, lv_color_black(), LV_STATE_CHECKED);
	lv_obj_set_style_text_color(b, lv_color_white(), LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(b, lv_color_black(), LV_STATE_PRESSED);
	lv_obj_set_style_text_color(b, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_border_width(b, 3, 0);
	lv_obj_set_style_border_color(b, lv_color_black(), 0);
	lv_obj_set_style_radius(b, 16, 0);
	lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(b, 8, 0);
	return b;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *f, const char *s)
{
	lv_obj_t *l = lv_label_create(parent);
	if (f) lv_obj_set_style_text_font(l, f, 0);
	lv_label_set_text(l, s);
	return l;
}

int main(void)
{
	if (b6lv_init(&ui, EINKD_ROLE_OVERLAY, 0, "overlay") < 0) return 1;
	ui.refresh = EINKD_RF_FAST;
	ui.on_msg = on_msg;
	napps = apps_load(apps, APPS_MAX);
	lv_font_t *bold = b6lv_font(B6LV_FONT_BOLD, 40);
	lv_font_t *big = b6lv_font(B6LV_FONT_TEXT, 40);
	lv_font_t *small = b6lv_font(B6LV_FONT_TEXT, 28);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_border_side(scr, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_border_width(scr, 4, 0);
	lv_obj_set_style_border_color(scr, lv_color_black(), 0);

	int w = ui.c.w, h = ui.c.h;
	title_l = text(scr, bold, "Display mode");
	lv_obj_align(title_l, LV_ALIGN_TOP_LEFT, MARGIN, MARGIN);

	int top = MARGIN + 64, bw = (w - 2 * MARGIN - GAP) / 2;
	int bottom_h = 100, mh = (h - top - bottom_h - 2 * GAP - MARGIN - 4) / 2;
	for (int i = 0; i < EINKD_NPRESETS; i++) {
		lv_obj_t *b = mode_b[i] = button(scr, bw, mh);
		lv_obj_set_pos(b, MARGIN + (i % 2) * (bw + GAP), top + (i / 2) * (mh + GAP));
		lv_obj_add_event_cb(b, mode_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		text(b, big, MODES[i].name);
		text(b, small, MODES[i].desc);
	}
	lv_obj_t *r = button(scr, bw, bottom_h);
	lv_obj_set_pos(r, MARGIN, top + 2 * (mh + GAP));
	lv_obj_add_event_cb(r, refresh_clicked, LV_EVENT_CLICKED, NULL);
	text(r, big, "Full refresh");
	lv_obj_t *c = button(scr, bw, bottom_h);
	lv_obj_set_pos(c, MARGIN + bw + GAP, top + 2 * (mh + GAP));
	lv_obj_add_event_cb(c, close_clicked, LV_EVENT_CLICKED, NULL);
	text(c, big, "Close");
	return b6lv_run(&ui);
}
