/*
 * b6-settings: Settings app (einkd app, launcher tile "Settings"; docs/settings-app.md).
 *
 * A page stack: the header shows the page title and, below the top page, a Back button (the Back
 * soft key does the same; on the top page it is passed on, nothing happens).
 *   Settings        top page: one button per section (Display and light, Keys, Info; the others
 *                   follow the plan)
 *   Display and     frontlight On/Off, brightness and warmth (0..100 %, applied when the slider is
 *   light           released; light.h, the same level as the overlay's quick panel and KOReader),
 *                   then the display mode for apps without their own (einkd CTL_PROFILE, stored
 *                   by einkd)
 *   Keys            one row per soft key with its action; a tap opens "Key N": the actions in groups
 *                   System, Apps (the app list), KOReader; a choice is stored (einkd CTL_KEYS,
 *                   /etc/b6-keys.conf) and the page goes back
 *   Info            battery, storage, network (per interface: state, IPv4, MAC), versions, uptime,
 *                   refreshed every 5 s while shown; "Check for updates" runs `apk update` and
 *                   `apk upgrade --simulate` and shows what would change, "Install updates" runs
 *                   `apk upgrade`; the output is shown below (last lines). Alpine packages and our
 *                   @b6 packages only: our own programs are copied files, not packages yet.
 * Page changes go out in the app's mode (Default: DU with the driver's auto clean); Niklas checks
 * whether that is clean enough without the full refresh the overlay uses (2026-12-07).
 * Env: B6_SYS (prefix for /sys and /etc files, tests), B6_APK (apk command, default "apk"),
 *      B6_ROOT_FS (file system shown as storage, default /), B6_FONT_DIR, EINKD_SOCK, B6_LIGHT,
 *      B6LIGHT_STATE (light.h).
 */
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/input.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "apps.h"
#include "b6lv.h"
#include "einkd.h"
#include "light.h"

#define MARGIN 24
#define HEADER_H 96
#define TOP (HEADER_H + 16)
#define ITEM_H 100
#define ITEM_GAP 16
#define BUTTON_H 90
#define UPDATE_Y 700     /* Info: update buttons; output below */
#define OUT_MAX 6000     /* output text kept (bytes, the end) */

enum { P_TOP, P_INFO, P_DISPLAY, P_KEYS, P_CHOICE, NPAGES };
static const char *const page_titles[NPAGES] = { "Settings", "Info", "Display and light", "Soft keys", "Key" };
static char choice_title[32];

static struct b6lv ui;
static lv_obj_t *pages[NPAGES], *title_l, *back_b;
static int stack[8], depth;          /* page stack, stack[depth - 1] shown */
static lv_obj_t *info_l[16], *info_v[16];
static int ninfo;
static lv_obj_t *check_b, *install_b, *install_l, *out_box, *out_l, *state_l;
static lv_timer_t *info_t, *job_t;
static lv_font_t *text_f, *bold_f, *small_f;

/* ---------------- helpers ---------------- */

static const char *sysroot(void)
{
	const char *r = getenv("B6_SYS");
	return r ? r : "";
}

static int read_line(const char *path, char *buf, size_t n)
{
	char p[512];
	snprintf(p, sizeof p, "%s%s", sysroot(), path);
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

static void human(double bytes, char *out, size_t n)
{
	const char *u[] = { "B", "KB", "MB", "GB", "TB" };
	int i = 0;
	while (bytes >= 1000 && i < 4) { bytes /= 1000; i++; }
	snprintf(out, n, i ? "%.1f %s" : "%.0f %s", bytes, u[i]);
}

/* ---------------- pages ---------------- */

static void show(void)
{
	int p = stack[depth - 1];
	for (int k = 0; k < NPAGES; k++) lv_obj_set_hidden(pages[k], k != p);
	lv_obj_set_hidden(back_b, depth < 2);
	set_text(title_l, p == P_CHOICE ? choice_title : page_titles[p]);
	if (info_t) lv_timer_pause(info_t);
	if (p == P_INFO && info_t) { lv_timer_resume(info_t); lv_timer_ready(info_t); }
	lv_obj_invalidate(lv_screen_active());
}

static void push(int p) { if (depth < 8) stack[depth++] = p; show(); }
static void pop(void) { if (depth > 1) depth--; show(); }

static void back_clicked(lv_event_t *e) { (void)e; pop(); }

static void on_key(struct b6lv *u, int code, int value)
{
	(void)u;
	if (code == KEY_BACK && value == 1 && depth > 1) pop();
}

/* ---------------- Info ---------------- */

static void info_row(int i, const char *label, const char *value)
{
	if (i >= ninfo) return;
	set_text(info_l[i], label);
	set_text(info_v[i], value);
	lv_obj_set_hidden(info_l[i], 0);
	lv_obj_set_hidden(info_v[i], 0);
}

static void info_update(lv_timer_t *t)
{
	if (t && !ui.visible) return;       /* another app in front: nothing to show */
	char a[128], b[128], v[512];
	int r = 0;
	/* battery */
	int cap = read_line("/sys/class/power_supply/battery/capacity", a, sizeof a) ? -1 : atoi(a);
	if (read_line("/sys/class/power_supply/battery/status", b, sizeof b)) snprintf(b, sizeof b, "unknown");
	for (char *c = b; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
	if (cap >= 0) snprintf(v, sizeof v, "%d %%, %s", cap, b); else snprintf(v, sizeof v, "unknown");
	info_row(r++, "Battery", v);
	/* storage */
	struct statvfs sv;
	const char *fs = getenv("B6_ROOT_FS") ? getenv("B6_ROOT_FS") : "/";
	if (statvfs(fs, &sv) == 0) {
		human((double)sv.f_bavail * sv.f_frsize, a, sizeof a);
		human((double)sv.f_blocks * sv.f_frsize, b, sizeof b);
		snprintf(v, sizeof v, "%s free of %s", a, b);
	} else {
		snprintf(v, sizeof v, "unknown");
	}
	info_row(r++, "Storage", v);
	/* network: every interface but lo, from /sys/class/net (state, MAC) and getifaddrs (IPv4) */
	v[0] = 0;
	char p[512];
	snprintf(p, sizeof p, "%s/sys/class/net", sysroot());
	DIR *d = opendir(p);
	struct ifaddrs *ifs = NULL;
	getifaddrs(&ifs);
	struct dirent *de;
	while (d && (de = readdir(d))) {
		if (de->d_name[0] == '.' || !strcmp(de->d_name, "lo")) continue;
		char st[32] = "?", mac[32] = "", ip[INET_ADDRSTRLEN] = "", f[300];
		snprintf(f, sizeof f, "/sys/class/net/%s/operstate", de->d_name);
		read_line(f, st, sizeof st);
		snprintf(f, sizeof f, "/sys/class/net/%s/address", de->d_name);
		read_line(f, mac, sizeof mac);
		for (struct ifaddrs *x = ifs; x; x = x->ifa_next)
			if (x->ifa_addr && x->ifa_addr->sa_family == AF_INET && !strcmp(x->ifa_name, de->d_name))
				inet_ntop(AF_INET, &((struct sockaddr_in *)x->ifa_addr)->sin_addr, ip, sizeof ip);
		size_t o = strlen(v);
		snprintf(v + o, sizeof v - o, "%s%s: %s%s%s%s%s", o ? "\n" : "", de->d_name, st,
			 ip[0] ? ", " : "", ip, mac[0] && strcmp(mac, "00:00:00:00:00:00") ? ", " : "",
			 mac[0] && strcmp(mac, "00:00:00:00:00:00") ? mac : "");
	}
	if (d) closedir(d);
	if (ifs) freeifaddrs(ifs);
	info_row(r++, "Network", v[0] ? v : "none");
	/* versions */
	struct utsname u;
	info_row(r++, "Kernel", uname(&u) == 0 ? u.release : "unknown");
	info_row(r++, "Alpine", read_line("/etc/alpine-release", a, sizeof a) ? "unknown" : a);
	info_row(r++, "System build", read_line("/etc/b6-release", a, sizeof a) ? "unknown (copied, not from an image)" : a);
	/* uptime */
	double up = 0;
	FILE *f = fopen("/proc/uptime", "r");
	if (f) { if (fscanf(f, "%lf", &up) != 1) up = 0; fclose(f); }
	long s = (long)up;
	snprintf(v, sizeof v, "%ldd %02ld:%02ld", s / 86400, s / 3600 % 24, s / 60 % 60);
	info_row(r++, "Uptime", v);
	for (int i = r; i < ninfo; i++) { lv_obj_set_hidden(info_l[i], 1); lv_obj_set_hidden(info_v[i], 1); }
}

/* ---------------- updates: one job at a time, output read by a timer ---------------- */

static struct { pid_t pid; int fd, phase, count; char out[OUT_MAX + 1]; } job = { -1, -1, 0, 0, "" };
enum { J_IDLE, J_CHECK_UPDATE, J_CHECK_SIM, J_INSTALL };

static const char *apk(void)
{
	const char *a = getenv("B6_APK");
	return a && *a ? a : "apk";
}

static void out_add(const char *s, size_t n)
{
	size_t l = strlen(job.out);
	if (l + n > OUT_MAX) {                         /* keep the end */
		size_t drop = l + n - OUT_MAX;
		if (drop > l) drop = l;
		memmove(job.out, job.out + drop, l - drop + 1);
		l -= drop;
	}
	if (n > OUT_MAX) { s += n - OUT_MAX; n = OUT_MAX; }
	memcpy(job.out + l, s, n);
	job.out[l + n] = 0;
}

static int job_start(const char *args)
{
	int pfd[2];
	if (pipe(pfd) < 0) return -1;
	pid_t p = fork();
	if (p < 0) { close(pfd[0]); close(pfd[1]); return -1; }
	if (p == 0) {
		dup2(pfd[1], 1);
		dup2(pfd[1], 2);
		int nul = open("/dev/null", O_RDONLY);
		if (nul >= 0) dup2(nul, 0);
		for (int fd = 3; fd < 1024; fd++) close(fd);
		signal(SIGPIPE, SIG_DFL);
		char cmd[512];
		snprintf(cmd, sizeof cmd, "%s %s", apk(), args);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	fcntl(pfd[0], F_SETFL, O_NONBLOCK);
	job.pid = p;
	job.fd = pfd[0];
	lv_timer_resume(job_t);
	char hdr[600];
	int n = snprintf(hdr, sizeof hdr, "$ apk %s\n", args);
	out_add(hdr, (size_t)n);
	return 0;
}

static void ui_state(const char *state)
{
	int busy = job.phase != J_IDLE;
	set_text(state_l, state);
	if (busy) lv_obj_add_state(check_b, LV_STATE_DISABLED); else lv_obj_remove_state(check_b, LV_STATE_DISABLED);
	lv_obj_set_hidden(install_b, busy || job.count <= 0);
	set_text(out_l, job.out);
	lv_obj_scroll_to_y(out_box, LV_COORD_MAX, LV_ANIM_OFF);
}

/* Lines of `apk upgrade --simulate` that change a package: "(1/5) Upgrading busybox (...)". */
static int count_changes(const char *s)
{
	int n = 0;
	for (const char *l = s; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
		if (l[0] == '(' && strchr("0123456789", l[1]) && strstr(l, ") ") && strstr(l, ") ") < strchr(l, '\n'))
			n++;
	return n;
}

static void job_poll(lv_timer_t *t)
{
	(void)t;
	if (job.pid < 0) return;
	char buf[1024];
	ssize_t n;
	int got = 0;
	while ((n = read(job.fd, buf, sizeof buf)) > 0) { out_add(buf, (size_t)n); got = 1; }
	int st;
	if (n == 0 && waitpid(job.pid, &st, WNOHANG) == job.pid) {
		close(job.fd);
		job.fd = job.pid = -1;
		int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
		char msg[96];
		if (job.phase == J_CHECK_UPDATE && code == 0) {
			job.phase = J_CHECK_SIM;
			if (job_start("upgrade --simulate") == 0) { ui_state("Checking..."); return; }
			code = 127;
		}
		if (job.phase == J_CHECK_SIM && code == 0) {
			const char *sim = strstr(job.out, "$ apk upgrade --simulate\n");
			job.count = sim ? count_changes(sim) : 0;
			snprintf(msg, sizeof msg, job.count ? "%d update%s available" : "System is up to date",
				 job.count, job.count == 1 ? "" : "s");
			char il[48];
			snprintf(il, sizeof il, "Install %d update%s", job.count, job.count == 1 ? "" : "s");
			lv_label_set_text(install_l, il);
		} else if (job.phase == J_INSTALL && code == 0) {
			job.count = 0;
			snprintf(msg, sizeof msg, "Updates installed (a restart may be needed)");
		} else {
			job.count = 0;
			snprintf(msg, sizeof msg, "Failed (exit %d)", code);
		}
		job.phase = J_IDLE;
		lv_timer_pause(job_t);                    /* no wake-ups while idle */
		ui.refresh_once = EINKD_RF_FULL;
		ui_state(msg);
		return;
	}
	if (got) {
		set_text(out_l, job.out);
		lv_obj_scroll_to_y(out_box, LV_COORD_MAX, LV_ANIM_OFF);
	}
}

static void check_clicked(lv_event_t *e)
{
	(void)e;
	if (job.phase != J_IDLE) return;
	job.out[0] = 0;
	job.count = 0;
	job.phase = J_CHECK_UPDATE;
	if (job_start("update") < 0) { job.phase = J_IDLE; ui_state("Cannot run apk"); return; }
	ui_state("Checking...");
}

static void install_clicked(lv_event_t *e)
{
	(void)e;
	if (job.phase != J_IDLE || job.count <= 0) return;
	job.phase = J_INSTALL;
	if (job_start("upgrade") < 0) { job.phase = J_IDLE; ui_state("Cannot run apk"); return; }
	ui_state("Installing...");
}

/* ---------------- building ---------------- */

static void style_button(lv_obj_t *b)
{
	lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(b, lv_color_white(), 0);
	lv_obj_set_style_border_width(b, 3, 0);
	lv_obj_set_style_border_color(b, lv_color_black(), 0);
	lv_obj_set_style_radius(b, 12, 0);
	lv_obj_set_style_text_color(b, lv_color_black(), 0);
	lv_obj_set_style_bg_color(b, lv_color_black(), LV_STATE_PRESSED);
	lv_obj_set_style_text_color(b, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_set_style_border_color(b, lv_color_make(0x99, 0x99, 0x99), LV_STATE_DISABLED);
	lv_obj_set_style_text_color(b, lv_color_make(0x99, 0x99, 0x99), LV_STATE_DISABLED);
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int w, int h, lv_event_cb_t cb,
			void *data, lv_obj_t **label)
{
	lv_obj_t *b = lv_button_create(parent);
	lv_obj_remove_style_all(b);
	lv_obj_set_pos(b, x, y);
	lv_obj_set_size(b, w, h);
	style_button(b);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, data);
	lv_obj_t *l = lv_label_create(b);
	if (text_f) lv_obj_set_style_text_font(l, text_f, 0);
	lv_label_set_text(l, text);
	lv_obj_center(l);
	if (label) *label = l;
	return b;
}

static lv_obj_t *page(lv_obj_t *scr, int w, int h)
{
	lv_obj_t *p = lv_obj_create(scr);
	lv_obj_remove_style_all(p);
	lv_obj_set_pos(p, 0, 0);
	lv_obj_set_size(p, w, h);
	lv_obj_set_scrollable(p, false);
	return p;
}

static void open_info(lv_event_t *e) { (void)e; push(P_INFO); }

/* ---------------- Frontlight ---------------- */

static lv_obj_t *light_m, *bright_s, *warm_s, *bright_l, *warm_l;
static const char *const onoff_map[] = { "Off", "On", "" };

static void light_page_read(void)
{
	int on, in, wa;
	light_read(&on, &in, &wa);
	lv_buttonmatrix_clear_button_ctrl_all(light_m, LV_BUTTONMATRIX_CTRL_CHECKED);
	lv_buttonmatrix_set_button_ctrl(light_m, on ? 1 : 0, LV_BUTTONMATRIX_CTRL_CHECKED);
	lv_slider_set_value(bright_s, in < 1 ? 1 : in, LV_ANIM_OFF);
	lv_slider_set_value(warm_s, wa, LV_ANIM_OFF);
	char t[48];
	snprintf(t, sizeof t, "Brightness: %d %%", (int)lv_slider_get_value(bright_s));
	set_text(bright_l, t);
	snprintf(t, sizeof t, "Warmth: %d %%", (int)lv_slider_get_value(warm_s));
	set_text(warm_l, t);
}

static void light_onoff(lv_event_t *e)
{
	(void)e;
	uint32_t i = lv_buttonmatrix_get_selected_button(light_m);
	if (i == 0) light_off();
	else if (i == 1) light_set((int)lv_slider_get_value(bright_s), (int)lv_slider_get_value(warm_s));
	light_page_read();
}

static void slider_moved(lv_event_t *e)      /* label only while dragging */
{
	lv_obj_t *s = lv_event_get_target(e);
	char t[48];
	snprintf(t, sizeof t, "%s: %d %%", s == bright_s ? "Brightness" : "Warmth", (int)lv_slider_get_value(s));
	set_text(s == bright_s ? bright_l : warm_l, t);
}

static void slider_released(lv_event_t *e)   /* apply (turns the light on) */
{
	(void)e;
	light_set((int)lv_slider_get_value(bright_s), (int)lv_slider_get_value(warm_s));
	light_page_read();
}


static lv_obj_t *slider(lv_obj_t *parent, int x, int y, int w, int min, int max)
{
	lv_obj_t *s = lv_slider_create(parent);
	lv_obj_set_pos(s, x, y);
	lv_obj_set_size(s, w, 40);
	lv_slider_set_range(s, min, max);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
	lv_obj_set_style_border_width(s, 3, LV_PART_MAIN);
	lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_MAIN);
	lv_obj_set_style_bg_color(s, lv_color_black(), LV_PART_INDICATOR);
	lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_KNOB);
	lv_obj_set_style_border_width(s, 4, LV_PART_KNOB);
	lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_KNOB);
	lv_obj_set_style_pad_all(s, 14, LV_PART_KNOB);
	lv_obj_set_ext_click_area(s, 30);
	lv_obj_add_event_cb(s, slider_moved, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(s, slider_released, LV_EVENT_RELEASED, NULL);
	return s;
}

/* ---------------- Display ---------------- */

static const char *const preset_map[] = { "Default", "Magazine", "Comic", "Video", "" };
static const char *const preset_names[] = { "default", "magazine", "comic", "video" };
static lv_obj_t *preset_m;

static void display_read(void)
{
	struct einkd_ctl_reply r;
	memset(&r, 0, sizeof r);
	lv_buttonmatrix_clear_button_ctrl_all(preset_m, LV_BUTTONMATRIX_CTRL_CHECKED);
	if (b6lv_ctl(EINKD_CTL_PROFILE, EINKD_PROFILE_BACK, &r) != 0) return;
	r.text[sizeof r.text - 1] = 0;
	for (int i = 0; i < 4; i++)
		if (!strcmp(r.text, preset_names[i])) lv_buttonmatrix_set_button_ctrl(preset_m, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED);
}

static void preset_changed(lv_event_t *e)
{
	(void)e;
	uint32_t i = lv_buttonmatrix_get_selected_button(preset_m);
	if (i < 4) b6lv_ctl(EINKD_CTL_PROFILE, (int)i, NULL);
	display_read();
}

static void open_display(lv_event_t *e) { (void)e; display_read(); light_page_read(); push(P_DISPLAY); }

/* ---------------- Keys ---------------- */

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
#define CHOICE_H 76
#define CHOICE_GAP 12
#define GROUP_H 50
#define KEY_ROW_H 90

struct group {
	const char *heading;
	struct action a[APPS_MAX > NKO ? (APPS_MAX > NSYS ? APPS_MAX : NSYS) : (NKO > NSYS ? NKO : NSYS)];
	int n;
	const char *map[64];
	lv_obj_t *m;
};
static struct group groups[3];
static struct app apps[APPS_MAX];
static int napps, cur_key;
static char app_values[APPS_MAX][56], app_titles[APPS_MAX][48], keys[NKEYS][64];
static lv_obj_t *key_labels[NKEYS];

static const char *action_title(const char *v)
{
	for (int g = 0; g < 3; g++)
		for (int i = 0; i < groups[g].n; i++)
			if (!strcmp(groups[g].a[i].value, v)) return groups[g].a[i].title;
	return v;
}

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
	for (int k = 0; k < NKEYS; k++) set_text(key_labels[k], action_title(keys[k]));
}

static void open_keys(lv_event_t *e) { (void)e; keys_read(); push(P_KEYS); }

static void key_row_clicked(lv_event_t *e)
{
	cur_key = (int)(intptr_t)lv_event_get_user_data(e);
	for (int g = 0; g < 3; g++) {
		if (!groups[g].m) continue;
		lv_buttonmatrix_clear_button_ctrl_all(groups[g].m, LV_BUTTONMATRIX_CTRL_CHECKED);
		for (int i = 0; i < groups[g].n; i++)
			if (!strcmp(groups[g].a[i].value, keys[cur_key]))
				lv_buttonmatrix_set_button_ctrl(groups[g].m, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED);
	}
	snprintf(choice_title, sizeof choice_title, "Key %d", cur_key + 1);
	push(P_CHOICE);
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
	pop();
}

static void style_matrix(lv_obj_t *m)
{
	lv_obj_remove_style_all(m);
	lv_obj_set_style_pad_column(m, 10, 0);
	lv_obj_set_style_pad_row(m, CHOICE_GAP, 0);
	lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS);
	lv_obj_set_style_bg_color(m, lv_color_white(), LV_PART_ITEMS);
	lv_obj_set_style_text_color(m, lv_color_black(), LV_PART_ITEMS);
	lv_obj_set_style_border_width(m, 3, LV_PART_ITEMS);
	lv_obj_set_style_border_color(m, lv_color_black(), LV_PART_ITEMS);
	lv_obj_set_style_radius(m, 12, LV_PART_ITEMS);
	lv_obj_set_style_bg_color(m, lv_color_black(), LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_text_color(m, lv_color_white(), LV_PART_ITEMS | LV_STATE_CHECKED);
	lv_obj_set_style_bg_color(m, lv_color_black(), LV_PART_ITEMS | LV_STATE_PRESSED);
	lv_obj_set_style_text_color(m, lv_color_white(), LV_PART_ITEMS | LV_STATE_PRESSED);
	if (text_f) lv_obj_set_style_text_font(m, text_f, LV_PART_ITEMS);
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_INFO) info_update(NULL);   /* back in front */
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_DISPLAY) light_page_read();
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	if (b6lv_init(&ui, EINKD_ROLE_APP, 0, "settings") < 0) return 1;
	ui.on_key = on_key;
	ui.on_msg = on_msg;
	text_f = b6lv_font(B6LV_FONT_TEXT, 34);
	bold_f = b6lv_font(B6LV_FONT_BOLD, 40);
	small_f = b6lv_font(B6LV_FONT_TEXT, 26);
	int w = ui.c.w, h = ui.c.h;

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

	/* header: title, Back, a line below */
	title_l = lv_label_create(scr);
	if (bold_f) lv_obj_set_style_text_font(title_l, bold_f, 0);
	lv_label_set_text(title_l, "");
	lv_obj_set_pos(title_l, MARGIN, 26);
	back_b = button(scr, "Back", w - MARGIN - 200, 8, 200, 80, back_clicked, NULL, NULL);
	lv_obj_t *line = lv_obj_create(scr);
	lv_obj_remove_style_all(line);
	lv_obj_set_pos(line, 0, HEADER_H - 4);
	lv_obj_set_size(line, w, 4);
	lv_obj_set_style_bg_color(line, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);

	/* top page: one button per section */
	lv_obj_t *pt = pages[P_TOP] = page(scr, w, h);
	lv_obj_move_background(pt);
	static const struct { const char *t; lv_event_cb_t cb; } top[] = {
		{ "Display and light", open_display }, { "Soft keys", open_keys }, { "Info", open_info },
	};
	for (int i = 0; i < (int)(sizeof top / sizeof top[0]); i++)
		button(pt, top[i].t, MARGIN, TOP + i * (ITEM_H + ITEM_GAP), w - 2 * MARGIN, ITEM_H, top[i].cb, NULL, NULL);

	/* Display and light page: frontlight (on/off, brightness, warmth), then the default display mode */
	lv_obj_t *pd = pages[P_DISPLAY] = page(scr, w, h);
	lv_obj_move_background(pd);
	lv_obj_t *fl = lv_label_create(pd);
	if (text_f) lv_obj_set_style_text_font(fl, text_f, 0);
	lv_label_set_text(fl, "Frontlight");
	lv_obj_set_pos(fl, MARGIN, TOP);
	light_m = lv_buttonmatrix_create(pd);
	style_matrix(light_m);
	lv_obj_set_pos(light_m, MARGIN, TOP + 60);
	lv_obj_set_size(light_m, w - 2 * MARGIN, BUTTON_H);
	lv_buttonmatrix_set_map(light_m, onoff_map);
	lv_buttonmatrix_set_button_ctrl_all(light_m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(light_m, true);
	lv_obj_add_event_cb(light_m, light_onoff, LV_EVENT_VALUE_CHANGED, NULL);
	bright_l = lv_label_create(pd);
	warm_l = lv_label_create(pd);
	if (text_f) { lv_obj_set_style_text_font(bright_l, text_f, 0); lv_obj_set_style_text_font(warm_l, text_f, 0); }
	lv_label_set_text(bright_l, "");
	lv_label_set_text(warm_l, "");
	lv_obj_set_pos(bright_l, MARGIN, TOP + 190);
	bright_s = slider(pd, MARGIN + 30, TOP + 250, w - 2 * MARGIN - 60, 1, 100);
	lv_obj_set_pos(warm_l, MARGIN, TOP + 330);
	warm_s = slider(pd, MARGIN + 30, TOP + 390, w - 2 * MARGIN - 60, 0, 100);
	lv_obj_t *dl = lv_label_create(pd);
	if (text_f) lv_obj_set_style_text_font(dl, text_f, 0);
	lv_label_set_text(dl, "Display mode for apps without their own");
	lv_obj_set_pos(dl, MARGIN, TOP + 500);
	preset_m = lv_buttonmatrix_create(pd);
	style_matrix(preset_m);
	lv_obj_set_pos(preset_m, MARGIN, TOP + 560);
	lv_obj_set_size(preset_m, w - 2 * MARGIN, BUTTON_H);
	lv_buttonmatrix_set_map(preset_m, preset_map);
	lv_buttonmatrix_set_button_ctrl_all(preset_m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(preset_m, true);
	lv_obj_add_event_cb(preset_m, preset_changed, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_t *dn = lv_label_create(pd);
	if (small_f) lv_obj_set_style_text_font(dn, small_f, 0);
	lv_obj_set_width(dn, w - 2 * MARGIN);
	lv_label_set_long_mode(dn, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(dn, "Per app (and per book in KOReader): the Eink Center, opened with a tap on the "
			      "status bar or the soft key set to it.");
	lv_obj_set_pos(dn, MARGIN, TOP + 560 + BUTTON_H + 24);

	/* Keys page: one row per soft key (button with its action) */
	napps = apps_load(apps, APPS_MAX);
	lv_obj_t *pk = pages[P_KEYS] = page(scr, w, h);
	lv_obj_move_background(pk);
	static const char *const key_names[NKEYS] = { "Key 1 (left)", "Key 2", "Key 3", "Key 4", "Key 5 (right)" };
	for (int k = 0; k < NKEYS; k++) {
		int y = TOP + k * (KEY_ROW_H + ITEM_GAP);
		lv_obj_t *l = lv_label_create(pk);
		if (text_f) lv_obj_set_style_text_font(l, text_f, 0);
		lv_label_set_text(l, key_names[k]);
		lv_obj_set_pos(l, MARGIN, y + KEY_ROW_H / 2 - 20);
		button(pk, "-", MARGIN + 260, y, w - 2 * MARGIN - 260, KEY_ROW_H, key_row_clicked, (void *)(intptr_t)k,
		       &key_labels[k]);
	}
	lv_obj_t *kn = lv_label_create(pk);
	if (small_f) lv_obj_set_style_text_font(kn, small_f, 0);
	lv_obj_set_width(kn, w - 2 * MARGIN);
	lv_label_set_long_mode(kn, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(kn, "The keys below the screen, left to right. KOReader actions work while a book or "
			      "the file browser is in front.");
	lv_obj_set_pos(kn, MARGIN, TOP + NKEYS * (KEY_ROW_H + ITEM_GAP) + 8);

	/* Choice page: System, Apps, KOReader */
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
	lv_obj_t *pc = pages[P_CHOICE] = page(scr, w, h);
	lv_obj_move_background(pc);
	int y = TOP;
	for (int g = 0; g < 3; g++) {
		struct group *gr = &groups[g];
		if (!gr->n) continue;
		lv_obj_t *l = lv_label_create(pc);
		if (bold_f) lv_obj_set_style_text_font(l, bold_f, 0);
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
		style_matrix(gr->m);
		lv_obj_set_pos(gr->m, MARGIN, y);
		lv_obj_set_size(gr->m, w - 2 * MARGIN, mh);
		lv_buttonmatrix_set_map(gr->m, gr->map);
		lv_buttonmatrix_set_button_ctrl_all(gr->m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
		lv_buttonmatrix_set_one_checked(gr->m, true);
		for (int i = 0; i < pad; i++)
			lv_buttonmatrix_set_button_ctrl(gr->m, (uint32_t)(gr->n + i), LV_BUTTONMATRIX_CTRL_HIDDEN);
		lv_obj_add_event_cb(gr->m, choice_changed, LV_EVENT_VALUE_CHANGED, gr);
		y += mh + 20;
	}

	/* Info page: label/value rows, then updates */
	lv_obj_t *pi = pages[P_INFO] = page(scr, w, h);
	lv_obj_move_background(pi);
	lv_obj_t *rows = lv_obj_create(pi);
	lv_obj_remove_style_all(rows);
	lv_obj_set_pos(rows, MARGIN, TOP);
	lv_obj_set_size(rows, w - 2 * MARGIN, UPDATE_Y - TOP - 16);
	lv_obj_set_scrollable(rows, false);
	lv_obj_set_layout(rows, LV_LAYOUT_GRID);
	static int32_t cols[] = { 240, LV_GRID_FR(1), LV_GRID_TEMPLATE_LAST };
	static int32_t rws[17];
	ninfo = 8;
	for (int i = 0; i < ninfo; i++) rws[i] = LV_GRID_CONTENT;
	rws[ninfo] = LV_GRID_TEMPLATE_LAST;
	lv_obj_set_grid_dsc_array(rows, cols, rws);
	lv_obj_set_style_pad_row(rows, 10, 0);
	for (int i = 0; i < ninfo; i++) {
		info_l[i] = lv_label_create(rows);
		info_v[i] = lv_label_create(rows);
		if (small_f) { lv_obj_set_style_text_font(info_l[i], small_f, 0); lv_obj_set_style_text_font(info_v[i], small_f, 0); }
		lv_label_set_text(info_l[i], "");
		lv_label_set_text(info_v[i], "");
		lv_label_set_long_mode(info_v[i], LV_LABEL_LONG_MODE_WRAP);
		lv_obj_set_grid_cell(info_l[i], LV_GRID_ALIGN_START, 0, 1, LV_GRID_ALIGN_START, i, 1);
		lv_obj_set_grid_cell(info_v[i], LV_GRID_ALIGN_STRETCH, 1, 1, LV_GRID_ALIGN_START, i, 1);
	}
	int bw = (w - 2 * MARGIN - ITEM_GAP) / 2;
	check_b = button(pi, "Check for updates", MARGIN, UPDATE_Y, bw, BUTTON_H, check_clicked, NULL, NULL);
	install_b = button(pi, "Install", MARGIN + bw + ITEM_GAP, UPDATE_Y, bw, BUTTON_H, install_clicked, NULL, &install_l);
	lv_obj_set_hidden(install_b, 1);
	state_l = lv_label_create(pi);
	if (small_f) lv_obj_set_style_text_font(state_l, small_f, 0);
	lv_label_set_text(state_l, "Alpine packages (our own programs are not packaged yet)");
	lv_obj_set_pos(state_l, MARGIN, UPDATE_Y + BUTTON_H + 12);
	out_box = lv_obj_create(pi);
	lv_obj_remove_style_all(out_box);
	int oy = UPDATE_Y + BUTTON_H + 56;
	lv_obj_set_pos(out_box, MARGIN, oy);
	lv_obj_set_size(out_box, w - 2 * MARGIN, h - oy - MARGIN);
	lv_obj_set_style_border_width(out_box, 2, 0);
	lv_obj_set_style_border_color(out_box, lv_color_black(), 0);
	lv_obj_set_style_pad_all(out_box, 10, 0);
	lv_obj_set_scroll_dir(out_box, LV_DIR_VER);
	out_l = lv_label_create(out_box);
	if (small_f) lv_obj_set_style_text_font(out_l, small_f, 0);
	lv_obj_set_width(out_l, lv_pct(100));
	lv_label_set_long_mode(out_l, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(out_l, "");

	info_t = lv_timer_create(info_update, 5000, NULL);
	lv_timer_pause(info_t);
	job_t = lv_timer_create(job_poll, 200, NULL);
	lv_timer_pause(job_t);
	stack[depth++] = P_TOP;
	show();
	return b6lv_run(&ui);
}
