/*
 * b6-statusbar: einkd status bar (role statusbar, 1072 x 64 at the top).
 * Left: clock. Middle: title of the focused app (einkd FOCUS; app names from the app list, apps.h).
 * Right: WiFi, USB, charging, battery icon and percent.
 * Redraws only what changed: clock once a minute, sysfs state checked every 5 s.
 * Clock: 24 or 12 h (CLOCK_FORMAT in /etc/b6-time.conf); time zone = target of /etc/localtime, followed
 * while running (musl reads /etc/localtime only once per process, so a change goes in via TZ).
 * Env: B6_SYS (prefix for /sys, tests), B6_FONT_DIR, B6_APPS, EINKD_SOCK, B6_TIME_CONF, B6_LOCALTIME.
 */
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "apps.h"
#include "b6lv.h"

#define ICON_WIFI 0xf1eb
#define ICON_USB 0xf287        /* USB logo (brands font) */
#define ICON_PLUG 0xf1e6       /* plug: fallback without the brands font */
#define ICON_BOLT 0xf0e7
#define ICON_BATTERY 0xf240    /* full; 0xf241..0xf244 = 3/4 .. empty */

static struct b6lv ui;
static struct app apps[APPS_MAX];
static int napps;
static uint32_t usb_icon = ICON_PLUG;
static lv_obj_t *clock_l, *title_l, *wifi_l, *usb_l, *bolt_l, *batt_l, *pct_l;
static struct { int minute, cap, charging, wifi, usb; char title[48]; } shown = { -1, -2, -1, -1, -1, "\1" };

static int read_sys(const char *path, char *buf, size_t n)
{
	const char *root = getenv("B6_SYS");
	char p[256];
	snprintf(p, sizeof p, "%s%s", root ? root : "", path);
	FILE *f = fopen(p, "r");
	if (!f) return -1;
	if (!fgets(buf, (int)n, f)) buf[0] = 0;
	fclose(f);
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

static void set_text(lv_obj_t *l, const char *t)
{
	if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void set_icon(lv_obj_t *l, unsigned cp, int on)
{
	char b[5];
	set_text(l, on ? b6lv_utf8(cp, b) : "");
}

static const char *env_or(const char *k, const char *d)
{
	const char *v = getenv(k);
	return v && *v ? v : d;
}

/* Follow the time zone (TZ from the link target) and return 1 for a 12 h clock. Checked every second:
 * one readlink, one stat. */
static int clock_settings(void)
{
	static char zone[512];
	static struct timespec conf_mtime;
	static int h12 = -1;
	char t[512];
	ssize_t k = readlink(env_or("B6_LOCALTIME", "/etc/localtime"), t, sizeof t - 1);
	if (k > 0) {
		t[k] = 0;
		if (strcmp(t, zone)) {
			snprintf(zone, sizeof zone, "%s", t);
			if (t[0] == '/') { setenv("TZ", t, 1); tzset(); }
		}
	}
	const char *conf = env_or("B6_TIME_CONF", "/etc/b6-time.conf");
	struct stat st;
	if (stat(conf, &st) < 0) st.st_mtim = (struct timespec){ 0, 0 };
	if (h12 < 0 || st.st_mtim.tv_sec != conf_mtime.tv_sec || st.st_mtim.tv_nsec != conf_mtime.tv_nsec) {
		conf_mtime = st.st_mtim;
		int v = 0;
		FILE *f = fopen(conf, "r");
		char l[128];
		while (f && fgets(l, sizeof l, f))
			if (!strncmp(l, "CLOCK_FORMAT=", 13)) v = atoi(l + 13 + (l[13] == '"')) == 12;
		if (f) fclose(f);
		h12 = v;
	}
	return h12;
}

static void update_clock(void)
{
	static int was12 = -1;
	static char was_tz[512];
	int h12 = clock_settings();
	const char *tz = getenv("TZ");
	if (h12 != was12 || strcmp(tz ? tz : "", was_tz)) {
		was12 = h12;
		snprintf(was_tz, sizeof was_tz, "%s", tz ? tz : "");
		shown.minute = -1;
	}
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	int m = tm.tm_hour * 60 + tm.tm_min;
	if (m == shown.minute) return;
	shown.minute = m;
	char b[16];
	if (h12) snprintf(b, sizeof b, "%d:%02d %s", (tm.tm_hour + 11) % 12 + 1, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
	else snprintf(b, sizeof b, "%02d:%02d", tm.tm_hour, tm.tm_min);
	set_text(clock_l, b);
}

static void update_sys(void)
{
	char b[64];
	int cap = read_sys("/sys/class/power_supply/battery/capacity", b, sizeof b) ? -1 : atoi(b);
	int charging = !read_sys("/sys/class/power_supply/battery/status", b, sizeof b) && !strcmp(b, "Charging");
	int wifi = !read_sys("/sys/class/net/wlan0/operstate", b, sizeof b) && !strcmp(b, "up");
	/* USB host connection: the gadget is configured and the cable has power. The UDC state alone
	 * stays "configured" after unplugging on this kernel (2026-12-07); the charger's online flag
	 * follows the cable (1 plugged into the laptop, 0 unplugged: work/device logs). */
	int usb = !read_sys("/sys/class/udc/musb-hdrc/state", b, sizeof b) && !strcmp(b, "configured") &&
		  ((!read_sys("/sys/class/power_supply/mt6370_pmu_charger/online", b, sizeof b) && !strcmp(b, "1")) ||
		   (!read_sys("/sys/class/power_supply/mtk-master-charger/online", b, sizeof b) && !strcmp(b, "1")));
	if (cap != shown.cap) {
		shown.cap = cap;
		if (cap < 0) { set_text(pct_l, "?"); set_icon(batt_l, ICON_BATTERY + 4, 1); }
		else {
			snprintf(b, sizeof b, "%d%%", cap);
			set_text(pct_l, b);
			set_icon(batt_l, ICON_BATTERY + (cap >= 88 ? 0 : cap >= 63 ? 1 : cap >= 38 ? 2 : cap >= 13 ? 3 : 4), 1);
		}
	}
	if (charging != shown.charging) set_icon(bolt_l, ICON_BOLT, shown.charging = charging);
	if (wifi != shown.wifi) set_icon(wifi_l, ICON_WIFI, shown.wifi = wifi);
	if (usb != shown.usb) set_icon(usb_l, usb_icon, shown.usb = usb);
}

static void tick(lv_timer_t *t)
{
	static int n;
	(void)t;
	update_clock();
	if (n++ % 5 == 0) update_sys();
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_FOCUS) {
		char name[33], title[48];
		memcpy(name, m->focus.name, 32);
		name[32] = 0;
		apps_title(apps, napps, name, m->focus.role, title, sizeof title);
		if (strcmp(title, shown.title)) {
			snprintf(shown.title, sizeof shown.title, "%s", title);
			set_text(title_l, title);
		}
	} else if (m->h.type == EINKD_VISIBLE || m->h.type == EINKD_RESUMED) {
		update_clock();                 /* after a full-screen app or sleep: current time at once */
		update_sys();
	}
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *f)
{
	lv_obj_t *l = lv_label_create(parent);
	lv_label_set_text(l, "");
	if (f) lv_obj_set_style_text_font(l, f, 0);
	lv_obj_set_style_text_color(l, lv_color_black(), 0);
	return l;
}

int main(void)
{
	if (b6lv_init(&ui, EINKD_ROLE_STATUSBAR, 0, "statusbar") < 0) return 1;
	ui.on_msg = on_msg;
	napps = apps_load(apps, APPS_MAX);
	int h = ui.c.h;
	lv_font_t *bold = b6lv_font(B6LV_FONT_BOLD, h * 9 / 16);
	lv_font_t *text = b6lv_font(B6LV_FONT_TEXT, h / 2);
	lv_font_t *icons = b6lv_font(B6LV_FONT_ICONS, h / 2);
	lv_font_t *brands = b6lv_font(B6LV_FONT_BRANDS, h / 2);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_style_border_side(scr, LV_BORDER_SIDE_BOTTOM, 0);
	lv_obj_set_style_border_width(scr, 3, 0);
	lv_obj_set_style_border_color(scr, lv_color_black(), 0);
	lv_obj_set_scrollable(scr, false);

	clock_l = label(scr, bold);
	/* content 4 px below the middle: more room to the top screen edge (Niklas 2026-12-07) */
	lv_obj_align(clock_l, LV_ALIGN_LEFT_MID, 24, 3);

	title_l = label(scr, text);
	lv_obj_set_width(title_l, 520);
	lv_label_set_long_mode(title_l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(title_l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_align(title_l, LV_ALIGN_CENTER, 0, 3);

	lv_obj_t *row = lv_obj_create(scr);       /* right side, laid out right to left */
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, LV_SIZE_CONTENT, h - 3);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(row, 18, 0);
	lv_obj_align(row, LV_ALIGN_TOP_RIGHT, -24, 4);
	wifi_l = label(row, icons);
	usb_l = label(row, brands ? brands : icons);
	usb_icon = brands ? ICON_USB : ICON_PLUG;
	bolt_l = label(row, icons);
	batt_l = label(row, icons);
	pct_l = label(row, text);

	update_clock();
	update_sys();
	lv_timer_create(tick, 1000, NULL);
	return b6lv_run(&ui);
}
