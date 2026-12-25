/*
 * b6-settings: Settings app (einkd app, launcher tile "Settings"; docs/settings-app.md).
 *
 * A page stack: the header shows the page title and, below the top page, a Back button (the Back
 * soft key does the same; on the top page it is passed on, nothing happens).
 *   Settings        top page: one button per section (WiFi, Display and light, Keys, Info; the
 *                   others follow the plan)
 *   WiFi            Off/On (service b6-wifi, as the overlay's quick panel), the connection (network,
 *                   IPv4), Scan, the networks in range and the saved ones (current first, then by
 *                   signal); a tap opens the network's page: saved: Connect / Forget; new: password
 *                   (on-screen keyboard; WPA2/WPA3 passphrase 8..63 characters) and Connect. A new
 *                   network is stored only once the connection is up (else removed again); after a
 *                   connection the DHCP client renews (SIGUSR1). wpa_supplicant control socket (wpa.h).
 *   Sleep and       battery (percent, charging), use per hour awake and asleep (last 24 h), time since
 *   power           the last charge, a 24 h graph of battery % (b6-battlog's log, battlog.h); "Sleep
 *                   after" Off/2/5/10/15/30/60 min (AUTO_SLEEP in /etc/b6-power.conf + einkd CTL_IDLE);
 *                   "Stay awake on USB to a computer" (USB_STAY_AWAKE), "Wake when USB is plugged in" (USB_WAKE),
 *                   "Wake when the cover is opened" (COVER_WAKE). Refreshed every minute while
 *                   shown.
 *   Date and time   current date and time; time zone (region, then city: pages of 10 rows; tz.h); network
 *                   time: last sync and "Sync now" (b6-clock sync: NTP over WiFi); set by hand (+/- for day,
 *                   month, year, hour, minute; "Set" = b6-clock set EPOCH, system clock and RTC); clock
 *                   format 24/12 h (CLOCK_FORMAT in /etc/b6-time.conf, read by the status bar).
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
 * Page changes go out in the app's mode (Default: DU with the driver's auto clean); the owner checks
 * whether that is clean enough without the full refresh the overlay uses (2026-12-07).
 * Env: B6_SYS (prefix for /sys and /etc files, tests), B6_APK (apk command, default "apk"),
 *      B6_ROOT_FS (file system shown as storage, default /), B6_FONT_DIR, EINKD_SOCK, B6_LIGHT,
 *      B6LIGHT_STATE (light.h), B6_WIFI_CMD (default "rc-service b6-wifi"), B6_WPA_CTRL (wpa.h),
 *      B6_UDHCPC_PID (default /run/udhcpc.wlan0.pid), B6_POWER_CONF (default /etc/b6-power.conf),
 *      B6_BATTLOG_FILE (default /var/lib/b6/battery.log), B6_TIME_CONF (default /etc/b6-time.conf),
 *      B6_CLOCK_CMD (default /usr/local/sbin/b6-clock), B6_CLOCK_LAST (default /var/lib/b6/clock.last),
 *      B6_ZONEINFO, B6_LOCALTIME, B6_TIMEZONE_FILE (tz.h).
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
#include <time.h>
#include <unistd.h>

#include "src/widgets/buttonmatrix/lv_buttonmatrix_private.h"   /* key areas (LVGL pinned: ui/build.sh) */

#include "apps.h"
#include "b6lv.h"
#include "battlog.h"
#include "einkd.h"
#include "light.h"
#include "style.h"
#include "tz.h"
#include "wpa.h"

#define MARGIN ST_MARGIN
#define HEADER_H ST_HEADER_H
#define TOP (HEADER_H + 16)
#define ITEM_H 100
#define ITEM_GAP 16
#define BUTTON_H 90
#define UPDATE_Y 700     /* Info: update buttons; output below */
#define OUT_MAX 6000     /* output text kept (bytes, the end) */

enum { P_TOP, P_INFO, P_DISPLAY, P_KEYS, P_CHOICE, P_WIFI, P_NET, P_POWER, P_TIME, P_ZREGION, P_ZCITY, NPAGES };
static const char *const page_titles[NPAGES] = { "Settings", "Info", "Display and light", "Soft keys", "Key", "WiFi", "",
						 "Sleep and power", "Date and time", "Time zone", "" };
static char choice_title[32], net_title[160], zone_title[48];
static lv_timer_t *wifi_t, *power_t, *time_tm;

static struct b6lv ui;
static lv_obj_t *pages[NPAGES], *title_l, *back_b;
static lv_obj_t *top_v[6];           /* top page: values right of the entries */
static void top_values(void);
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

static lv_obj_t *kb;

/* While the on-screen keyboard is shown, typing goes out in A2 (fastest, black and white). Opening the
 * page is one full refresh (the page drawn in A2 over the network list ghosted strongly), and so is
 * leaving it (A2's own ghosting). The owner 2026-12-07. */
static void refresh_mode(void)
{
	static int was;
	int on = stack[depth - 1] == P_NET && kb && !lv_obj_is_hidden(kb);
	ui.refresh = on ? EINKD_RF_A2 : EINKD_RF_UI;
	if (was != on) ui.refresh_once = EINKD_RF_FULL;   /* opening it too: A2 over the old page ghosts */
	was = on;
}

static void show(void)
{
	int p = stack[depth - 1];
	for (int k = 0; k < NPAGES; k++) lv_obj_set_hidden(pages[k], k != p);
	lv_obj_set_hidden(back_b, depth < 2);
	lv_obj_set_x(title_l, depth < 2 ? MARGIN : HEADER_H);
	st_set_title(title_l, p == P_CHOICE ? choice_title : p == P_NET ? net_title : p == P_ZCITY ? zone_title : page_titles[p]);
	if (p == P_TOP) top_values();
	if (info_t) lv_timer_pause(info_t);
	if (p == P_INFO && info_t) { lv_timer_resume(info_t); lv_timer_ready(info_t); }
	if (wifi_t) lv_timer_pause(wifi_t);
	if ((p == P_WIFI || p == P_NET) && wifi_t) { lv_timer_resume(wifi_t); lv_timer_ready(wifi_t); }
	if (power_t) lv_timer_pause(power_t);
	if (p == P_POWER && power_t) { lv_timer_resume(power_t); lv_timer_ready(power_t); }
	if (time_tm) lv_timer_pause(time_tm);
	if (p == P_TIME && time_tm) { lv_timer_resume(time_tm); lv_timer_ready(time_tm); }
	refresh_mode();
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
	/* network: one line per interface with an IPv4 address ("wlan0 192.168.1.5"); the kernel's
	 * unused stubs (sit0, ip6tnl0, dummy0, p2p0, ...) filled the page (panel 2026-12-07) */
	v[0] = 0;
	struct ifaddrs *ifs = NULL;
	getifaddrs(&ifs);
	for (struct ifaddrs *x = ifs; x; x = x->ifa_next) {
		if (!x->ifa_addr || x->ifa_addr->sa_family != AF_INET || !strcmp(x->ifa_name, "lo")) continue;
		char ip[INET_ADDRSTRLEN];
		inet_ntop(AF_INET, &((struct sockaddr_in *)x->ifa_addr)->sin_addr, ip, sizeof ip);
		size_t o = strlen(v);
		snprintf(v + o, sizeof v - o, "%s%s  %s", o ? "\n" : "", x->ifa_name, ip);
	}
	if (ifs) freeifaddrs(ifs);
	info_row(r++, "Network", v[0] ? v : "not connected");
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
	lv_obj_set_style_border_width(b, ST_BORDER, 0);
	lv_obj_set_style_border_color(b, lv_color_black(), 0);
	lv_obj_set_style_radius(b, ST_RADIUS, 0);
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

static lv_obj_t *light_m, *bright_s, *warm_s, *bright_l, *warm_l, *lpreset_m, *lreset_l;
static const char *lpreset_map[LIGHT_NPRESETS + 1];

static void light_page_read(void)
{
	int on, in, wa;
	light_read(&on, &in, &wa);
	lv_obj_set_state(light_m, LV_STATE_CHECKED, on);
	lv_slider_set_value(bright_s, in < 1 ? 1 : in, LV_ANIM_OFF);
	lv_slider_set_value(warm_s, wa, LV_ANIM_OFF);
	char t[48];
	snprintf(t, sizeof t, "Brightness: %d %%", (int)lv_slider_get_value(bright_s));
	set_text(bright_l, t);
	snprintf(t, sizeof t, "Warmth: %d %%", (int)lv_slider_get_value(warm_s));
	set_text(warm_l, t);
	int k = light_active_preset();
	lv_buttonmatrix_clear_button_ctrl_all(lpreset_m, LV_BUTTONMATRIX_CTRL_CHECKED);
	if (k >= 0) lv_buttonmatrix_set_button_ctrl(lpreset_m, k, LV_BUTTONMATRIX_CTRL_CHECKED);
}

/* light presets (b6light): a tap applies one (light on); changes are stored into the active one */
static void lpreset_changed(lv_event_t *e)
{
	(void)e;
	uint32_t k = lv_buttonmatrix_get_selected_button(lpreset_m);
	if (k < LIGHT_NPRESETS) light_preset((int)k);
	set_text(lreset_l, "");
	light_page_read();
}

static void lreset_clicked(lv_event_t *e)
{
	(void)e;
	light_presets_reset();
	set_text(lreset_l, "Presets back to Day, Evening, Night, Custom defaults");
	light_page_read();
}

static void light_onoff(lv_event_t *e)
{
	(void)e;
	if (!lv_obj_has_state(light_m, LV_STATE_CHECKED)) light_off();
	else light_on();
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
	st_slider(s);
	lv_obj_set_pos(s, x, y + 12);
	lv_obj_set_size(s, w, 16);
	lv_slider_set_range(s, min, max);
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

/* pressed: black while pressed. Without it no style exists for the pressed state, so a press does not
 * redraw the whole matrix (LVGL redraws a widget on a state change if any style is registered for that
 * state, even an empty one: lv_obj_style_state_compare). */
static void style_matrix_ex(lv_obj_t *m, int pressed)
{
	st_choice_ex(m, pressed);            /* pills (docs/ui-design.md) */
	lv_obj_set_style_pad_row(m, CHOICE_GAP, 0);
	if (!pressed) lv_obj_set_style_radius(m, ST_RADIUS, LV_PART_ITEMS);   /* keyboard: keys, not pills */
	if (text_f) lv_obj_set_style_text_font(m, text_f, LV_PART_ITEMS);
}

static void style_matrix(lv_obj_t *m) { style_matrix_ex(m, 1); }

/* ---------------- WiFi ---------------- */

#define NNET 24
#define NET_ROWS 8
#define NET_ROW_H 90
#define NET_ICON 44                  /* lock and signal icons in a network row */
#define CONNECT_S 25             /* a connection attempt gives up after this */

struct net {
	char ssid[140];          /* as wpa_supplicant prints it (escaped) */
	int dbm;                 /* 0 = not in range */
	int secure;              /* 0 open, 1 WPA-PSK (or PSK+SAE), 2 SAE only, 3 other (EAP, WEP: unsupported) */
	int id;                  /* saved network id, -1 = not saved */
	int current;
};
static struct net nets[NNET], cur_net;

/* an SSID for display (wpa_ssid_text); four rotating buffers, so one printf can show two */
static const char *show_ssid(const char *esc)
{
	static char b[4][140];
	static int k;
	k = (k + 1) % 4;
	wpa_ssid_text(esc, b[k], sizeof b[k]);
	return b[k];
}
static int nnets;
static lv_obj_t *wifi_m, *wifi_state_l, *scan_b, *net_rows[NET_ROWS], *net_name_l[NET_ROWS], *net_info_l[NET_ROWS],
	*net_lock_i[NET_ROWS], *net_bars_i[NET_ROWS];
static lv_obj_t *net_info, *net_msg, *connect_b, *forget_b, *pw_l, *pw_ta, *pw_show_b;
static int wifi_want = -1;       /* service switching: the state asked for */
static int pending = -1, pending_new;  /* connection attempt: network id, added by us */
static time_t pending_until, scan_until;
static char wifi_msg[256];

static int wifi_service_on(void)
{
	char p[256];
	snprintf(p, sizeof p, "%s/run/openrc/started/b6-wifi", sysroot());
	return access(p, F_OK) == 0;
}

static const char *sec_text(int s) { return s == 0 ? "open" : s == 3 ? "unsupported security" : "secured"; }

static int net_cmp(const void *a, const void *b)
{
	const struct net *x = a, *y = b;
	if (x->current != y->current) return y->current - x->current;
	if (!x->dbm != !y->dbm) return !x->dbm - !y->dbm;          /* in range first */
	if (x->dbm != y->dbm) return y->dbm - x->dbm;
	return strcmp(x->ssid, y->ssid);
}

static struct net *net_find(const char *ssid)
{
	for (int i = 0; i < nnets; i++) if (!strcmp(nets[i].ssid, ssid)) return &nets[i];
	if (nnets >= NNET) return NULL;
	struct net *n = &nets[nnets++];
	memset(n, 0, sizeof *n);
	snprintf(n->ssid, sizeof n->ssid, "%s", ssid);
	n->id = -1;
	n->secure = -1;
	return n;
}

/* the networks: saved (LIST_NETWORKS) and in range (SCAN_RESULTS), merged by SSID */
static void nets_read(int cur_id)
{
	static char r[16384];
	nnets = 0;
	if (wpa_request("LIST_NETWORKS", r, sizeof r) > 0) {
		/* network id / ssid / bssid / flags */
		for (char *l = strchr(r, '\n'); l && *++l; l = strchr(l, '\n')) {
			char *f[4] = { l, NULL, NULL, NULL };
			char *e = strchr(l, '\n');
			if (e) *e = 0;
			for (int k = 1; k < 4 && f[k - 1]; k++) { f[k] = strchr(f[k - 1], '\t'); if (f[k]) *f[k]++ = 0; }
			if (f[1] && *f[1]) {
				struct net *n = net_find(f[1]);
				if (n) { n->id = atoi(f[0]); n->current = n->id == cur_id || (f[3] && strstr(f[3], "[CURRENT]")); }
			}
			if (!e) break;
			*e = '\n';
			l = e;
		}
	}
	if (wpa_request("SCAN_RESULTS", r, sizeof r) > 0) {
		/* bssid / frequency / signal level / flags / ssid */
		for (char *l = strchr(r, '\n'); l && *++l; ) {
			char *e = strchr(l, '\n');
			if (e) *e = 0;
			char *f[5] = { l };
			int k = 1;
			for (; k < 5 && f[k - 1]; k++) { f[k] = strchr(f[k - 1], '\t'); if (f[k]) *f[k]++ = 0; }
			if (k == 5 && f[4] && *f[4] && strncmp(f[4], "\\x00", 4)) {     /* hidden networks left out */
				struct net *n = net_find(f[4]);
				int dbm = atoi(f[2]);
				if (n && (!n->dbm || dbm > n->dbm)) {
					n->dbm = dbm ? dbm : -99;
					const char *fl = f[3];
					int psk = strstr(fl, "PSK") != NULL, sae = strstr(fl, "SAE") != NULL;
					n->secure = psk ? 1 : sae ? 2 : (strstr(fl, "EAP") || strstr(fl, "WEP")) ? 3 :
						    (strstr(fl, "WPA") ? 3 : 0);
				}
			}
			if (!e) break;
			l = e;
		}
	}
	qsort(nets, (size_t)nnets, sizeof nets[0], net_cmp);
}

static void wifi_rows(void)
{
	for (int i = 0; i < NET_ROWS; i++) {
		int on = i < nnets;
		lv_obj_set_hidden(net_rows[i], !on);
		if (!on) continue;
		struct net *n = &nets[i];
		set_text(net_name_l[i], show_ssid(n->ssid));
		/* text: state only; security as a lock, signal as bars (the owner 2026-12-08) */
		set_text(net_info_l[i], n->current ? "connected" : n->secure == 3 ? sec_text(3) :
					 n->id >= 0 ? "saved" : "");
		st_set_icon(net_lock_i[i], n->secure < 0 ? 0 : n->secure == 0 ? TI_LOCK_OPEN : TI_LOCK);
		int q = n->dbm ? wpa_quality(n->dbm) : -1;
		st_set_icon(net_bars_i[i], q < 0 ? TI_ANTENNA_BARS_OFF : TI_ANTENNA_BARS_1 + (q >= 80 ? 4 : q >= 60 ? 3 :
											   q >= 40 ? 2 : q >= 20 ? 1 : 0));
	}
}

static void renew_dhcp(void)
{
	const char *p = getenv("B6_UDHCPC_PID");
	char b[32];
	if (read_line(p && *p ? p : "/run/udhcpc.wlan0.pid", b, sizeof b) == 0 && atoi(b) > 1) kill(atoi(b), SIGUSR1);
}

static void net_page_update(void);

/* STATUS, the lists and a connection attempt in progress; every 2 s while a WiFi page is shown */
static void wifi_update(lv_timer_t *timer)
{
	(void)timer;
	int on = wifi_service_on();
	if (wifi_want >= 0 && on == wifi_want) wifi_want = -1;
	lv_obj_set_state(wifi_m, LV_STATE_CHECKED, wifi_want >= 0 ? wifi_want : on);
	char st[2048] = "", state[48], ssid[140], ip[48], id[16];
	int up = on && wpa_available() && wpa_request("STATUS", st, sizeof st) > 0;
	wpa_field(st, "wpa_state", state, sizeof state);
	wpa_field(st, "ssid", ssid, sizeof ssid);
	wpa_field(st, "ip_address", ip, sizeof ip);
	wpa_field(st, "id", id, sizeof id);
	int completed = !strcmp(state, "COMPLETED");
	time_t now = time(NULL);

	if (pending >= 0 && up) {
		if (completed && id[0] && atoi(id) == pending) {
			wpa_ok("ENABLE_NETWORK all");
			wpa_ok("SAVE_CONFIG");
			renew_dhcp();
			snprintf(wifi_msg, sizeof wifi_msg, "Connected to %s", show_ssid(ssid));
			pending = -1;
			if (stack[depth - 1] == P_NET) pop();
		} else if (now >= pending_until) {
			char c[48];
			if (pending_new) { snprintf(c, sizeof c, "REMOVE_NETWORK %d", pending); wpa_ok(c); }
			wpa_ok("ENABLE_NETWORK all");
			snprintf(wifi_msg, sizeof wifi_msg, "Could not connect to %s (wrong password or too far away)", show_ssid(cur_net.ssid));
			pending = -1;
		}
	}

	char t[600];
	if (wifi_want >= 0) snprintf(t, sizeof t, wifi_want ? "Switching on ..." : "Switching off ...");
	else if (!on) snprintf(t, sizeof t, "WiFi is off");
	else if (!up) snprintf(t, sizeof t, "Starting ...");
	else if (pending >= 0) snprintf(t, sizeof t, "Connecting to %s ...", show_ssid(cur_net.ssid));
	else if (completed) snprintf(t, sizeof t, "Connected: %s%s%s", show_ssid(ssid), ip[0] ? ", " : ", no address yet", ip);
	else snprintf(t, sizeof t, "Not connected (%s)", state[0] ? state : "?");
	if (wifi_msg[0] && pending < 0) { size_t l = strlen(t); snprintf(t + l, sizeof t - l, "\n%s", wifi_msg); }
	set_text(wifi_state_l, t);

	static int was_up;
	if (up && !was_up) { char r[64]; if (wpa_request("SCAN", r, sizeof r) > 0) scan_until = now + 5; }
	was_up = up;
	if (up) {
		nets_read(completed && id[0] ? atoi(id) : -1);
		if (scan_until && now >= scan_until) scan_until = 0;
	} else nnets = 0;
	set_text(lv_obj_get_child(scan_b, 0), scan_until ? "Scanning ..." : "Scan");
	if (up) lv_obj_remove_state(scan_b, LV_STATE_DISABLED); else lv_obj_add_state(scan_b, LV_STATE_DISABLED);
	wifi_rows();
	if (stack[depth - 1] == P_NET) net_page_update();
}

static void wifi_scan(void)
{
	char r[64];
	if (wpa_request("SCAN", r, sizeof r) > 0) scan_until = time(NULL) + 5;
}

static void scan_clicked(lv_event_t *e) { (void)e; wifi_scan(); wifi_update(NULL); }

static void wifi_onoff(lv_event_t *e)
{
	(void)e;
	int i = lv_obj_has_state(wifi_m, LV_STATE_CHECKED);
	if (wifi_want >= 0 || i == wifi_service_on()) { wifi_update(NULL); return; }
	const char *c = getenv("B6_WIFI_CMD");
	char cmd[200];
	wifi_want = (int)i;
	wifi_msg[0] = 0;
	snprintf(cmd, sizeof cmd, "%s %s", c && *c ? c : "rc-service b6-wifi", wifi_want ? "start" : "stop");
	b6lv_spawn(cmd);
	wifi_update(NULL);
}

static void open_wifi(lv_event_t *e)
{
	(void)e;
	wifi_msg[0] = 0;
	if (wifi_service_on() && wpa_available()) wifi_scan();
	push(P_WIFI);
}

/* network page */

static void pw_clear(void) { if (pw_ta) lv_textarea_set_text(pw_ta, ""); }

static void net_page_update(void)
{
	char t[200];
	int saved = cur_net.id >= 0;
	snprintf(t, sizeof t, "%s%s%s", saved ? "Saved · " : "", cur_net.secure >= 0 ? sec_text(cur_net.secure) : "",
		 cur_net.secure >= 0 ? " · " : "");
	size_t l = strlen(t);
	if (cur_net.dbm) snprintf(t + l, sizeof t - l, "signal %d %%", wpa_quality(cur_net.dbm));
	else snprintf(t + l, sizeof t - l, "not in range");
	set_text(net_info, t);
	int need_pw = !saved && cur_net.secure >= 1 && cur_net.secure <= 2;
	lv_obj_set_hidden(pw_l, !need_pw);
	lv_obj_set_hidden(pw_ta, !need_pw);
	lv_obj_set_hidden(pw_show_b, !need_pw);
	lv_obj_set_hidden(kb, !need_pw);
	refresh_mode();
	lv_obj_set_hidden(forget_b, !saved);
	int y = need_pw ? TOP + 260 : TOP + 80;
	lv_obj_set_y(connect_b, y);
	lv_obj_set_y(forget_b, y);
	lv_obj_set_y(net_msg, y + BUTTON_H + 24);
	if (cur_net.secure == 3) lv_obj_add_state(connect_b, LV_STATE_DISABLED);
	else lv_obj_remove_state(connect_b, LV_STATE_DISABLED);
	set_text(net_msg, pending >= 0 ? "Connecting ..." : cur_net.secure == 3 ?
		 "This network's security (enterprise or WEP) is not supported here." : wifi_msg);
}

static void net_clicked(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (i >= nnets) return;
	cur_net = nets[i];
	snprintf(net_title, sizeof net_title, "%s", show_ssid(cur_net.ssid));
	wifi_msg[0] = 0;
	pw_clear();
	net_page_update();
	push(P_NET);
}

static void connect_clicked(lv_event_t *e)
{
	(void)e;
	char c[200], r[64];
	if (pending >= 0) return;
	wifi_msg[0] = 0;
	int id = cur_net.id;
	pending_new = 0;
	if (id < 0) {
		const char *pw = lv_textarea_get_text(pw_ta);
		int need_pw = cur_net.secure == 1 || cur_net.secure == 2;
		size_t pl = strlen(pw);
		if (need_pw && (pl < 8 || pl > 63)) {
			snprintf(wifi_msg, sizeof wifi_msg, "The password has 8 to 63 characters.");
			net_page_update();
			return;
		}
		unsigned char raw[32];
		char hex[65];
		int n = wpa_ssid_decode(cur_net.ssid, raw);
		if (n <= 0 || wpa_request("ADD_NETWORK", r, sizeof r) <= 0 || r[0] < '0' || r[0] > '9') {
			snprintf(wifi_msg, sizeof wifi_msg, "wpa_supplicant did not add the network.");
			net_page_update();
			return;
		}
		id = atoi(r);
		pending_new = 1;
		wpa_hex(raw, n, hex);
		snprintf(c, sizeof c, "SET_NETWORK %d ssid %s", id, hex);
		int ok = wpa_ok(c) == 0;
		if (need_pw) {
			static char pc[128];                 /* the passphrase: only in this request */
			snprintf(pc, sizeof pc, "SET_NETWORK %d psk \"%s\"", id, pw);
			ok = ok && wpa_ok(pc) == 0;
			memset(pc, 0, sizeof pc);
			/* newest method both sides support: wpa_supplicant prefers SAE (WPA3) over PSK-SHA256 over PSK
			 * and drops what the driver or the AP lacks; management frame protection optional, required
			 * for SAE-only networks (WPA3 mandates it)
			 */
			snprintf(c, sizeof c, "SET_NETWORK %d key_mgmt SAE WPA-PSK WPA-PSK-SHA256", id);
			ok = ok && wpa_ok(c) == 0;
			snprintf(c, sizeof c, "SET_NETWORK %d ieee80211w %d", id, cur_net.secure == 2 ? 2 : 1);
			ok = ok && wpa_ok(c) == 0;
		} else {
			snprintf(c, sizeof c, "SET_NETWORK %d key_mgmt NONE", id);
			ok = ok && wpa_ok(c) == 0;
		}
		pw_clear();
		if (!ok) {
			snprintf(c, sizeof c, "REMOVE_NETWORK %d", id);
			wpa_ok(c);
			snprintf(wifi_msg, sizeof wifi_msg, "wpa_supplicant refused the settings.");
			net_page_update();
			return;
		}
	}
	snprintf(c, sizeof c, "SELECT_NETWORK %d", id);
	if (wpa_ok(c) < 0) {
		snprintf(wifi_msg, sizeof wifi_msg, "wpa_supplicant did not switch.");
		net_page_update();
		return;
	}
	pending = id;
	pending_until = time(NULL) + CONNECT_S;
	cur_net.id = id;
	net_page_update();
	wifi_update(NULL);
}

static void forget_clicked(lv_event_t *e)
{
	(void)e;
	char c[48];
	if (cur_net.id < 0) return;
	snprintf(c, sizeof c, "REMOVE_NETWORK %d", cur_net.id);
	wpa_ok(c);
	wpa_ok("SAVE_CONFIG");
	snprintf(wifi_msg, sizeof wifi_msg, "Forgot %.139s", show_ssid(cur_net.ssid));
	pop();
	wifi_update(NULL);
}

static void pw_show_clicked(lv_event_t *e)
{
	(void)e;
	int show = lv_textarea_get_password_mode(pw_ta);
	lv_textarea_set_password_mode(pw_ta, !show);
	set_text(lv_obj_get_child(pw_show_b, 0), show ? "Hide" : "Show");
}

/* on-screen keyboard: own maps (text only; LVGL's use symbol glyphs our fonts lack) */
static const char *const kb_lower[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
	"a", "s", "d", "f", "g", "h", "j", "k", "l", "Del", "\n",
	"ABC", "z", "x", "c", "v", "b", "n", "m", ".", "-", "\n",
	"#+=", "space", "@", "_", "" };
static const char *const kb_upper[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
	"A", "S", "D", "F", "G", "H", "J", "K", "L", "Del", "\n",
	"abc", "Z", "X", "C", "V", "B", "N", "M", ",", "-", "\n",
	"#+=", "space", "@", "_", "" };
static const char *const kb_sym[] = {
	"1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
	"!", "\"", "#", "$", "%", "&", "'", "(", ")", "*", "\n",
	"+", ",", "/", ":", ";", "<", "=", ">", "?", "Del", "\n",
	"abc", "[", "\\", "]", "^", "`", "{", "|", "}", "~", "\n",
	"ABC", "space", "@", "_", "" };
static const lv_buttonmatrix_ctrl_t kb_ctrl[] = {
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
	2, 6, 1, 1 };

static void kb_set(const char *const *map)
{
	lv_buttonmatrix_set_map(kb, map);
	lv_buttonmatrix_set_ctrl_map(kb, kb_ctrl);
}

/* Press feedback: a black box with the key's text over the pressed key only (the matrix itself has no
 * pressed look: that redrew the whole keyboard). */
static lv_obj_t *kb_hl, *kb_hl_l;
static uint32_t kb_hl_id = LV_BUTTONMATRIX_BUTTON_NONE;

static void kb_feedback(lv_event_t *e)
{
	lv_event_code_t code = lv_event_get_code(e);
	lv_buttonmatrix_t *m = (lv_buttonmatrix_t *)kb;
	uint32_t id = code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING ? m->btn_id_sel : LV_BUTTONMATRIX_BUTTON_NONE;
	if (id == kb_hl_id) return;
	kb_hl_id = id;
	if (id == LV_BUTTONMATRIX_BUTTON_NONE || id >= m->btn_cnt) { lv_obj_set_hidden(kb_hl, true); return; }
	const lv_area_t *a = &m->button_areas[id];
	lv_obj_set_pos(kb_hl, lv_obj_get_x(kb) + a->x1, lv_obj_get_y(kb) + a->y1);
	lv_obj_set_size(kb_hl, a->x2 - a->x1 + 1, a->y2 - a->y1 + 1);
	const char *t = lv_buttonmatrix_get_button_text(kb, id);
	lv_label_set_text(kb_hl_l, t ? t : "");
	lv_obj_set_hidden(kb_hl, false);
}

static void kb_clicked(lv_event_t *e)
{
	(void)e;
	uint32_t i = lv_buttonmatrix_get_selected_button(kb);
	if (i == LV_BUTTONMATRIX_BUTTON_NONE) return;
	const char *t = lv_buttonmatrix_get_button_text(kb, i);
	if (!t) return;
	if (!strcmp(t, "Del")) lv_textarea_delete_char(pw_ta);
	else if (!strcmp(t, "ABC")) kb_set(kb_upper);
	else if (!strcmp(t, "abc")) kb_set(kb_lower);
	else if (!strcmp(t, "#+=")) kb_set(kb_sym);
	else if (!strcmp(t, "space")) lv_textarea_add_text(pw_ta, " ");
	else lv_textarea_add_text(pw_ta, t);
}

static void wifi_pages(lv_obj_t *scr, int w, int h)
{
	/* WiFi page */
	lv_obj_t *pw = pages[P_WIFI] = page(scr, w, h);
	lv_obj_move_background(pw);
	lv_obj_t *wl = lv_label_create(pw);
	if (text_f) lv_obj_set_style_text_font(wl, text_f, 0);
	lv_label_set_text(wl, "WiFi");
	lv_obj_set_pos(wl, MARGIN, TOP + 22);
	wifi_m = st_switch(pw, w - MARGIN - 128, TOP + 8);
	lv_obj_add_event_cb(wifi_m, wifi_onoff, LV_EVENT_VALUE_CHANGED, NULL);
	wifi_state_l = lv_label_create(pw);
	if (text_f) lv_obj_set_style_text_font(wifi_state_l, text_f, 0);
	lv_obj_set_width(wifi_state_l, w - 2 * MARGIN);
	lv_label_set_long_mode(wifi_state_l, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(wifi_state_l, "");
	lv_obj_set_pos(wifi_state_l, MARGIN, TOP + BUTTON_H + 20);
	lv_obj_t *nl = lv_label_create(pw);
	if (bold_f) lv_obj_set_style_text_font(nl, bold_f, 0);
	lv_label_set_text(nl, "Networks");
	lv_obj_set_pos(nl, MARGIN, TOP + 250);
	scan_b = button(pw, "Scan", w - MARGIN - 300, TOP + 230, 300, BUTTON_H, scan_clicked, NULL, NULL);
	for (int i = 0; i < NET_ROWS; i++) {
		int y = TOP + 340 + i * (NET_ROW_H + 12);
		net_rows[i] = button(pw, "", MARGIN, y, w - 2 * MARGIN, NET_ROW_H, net_clicked, (void *)(intptr_t)i,
				     &net_name_l[i]);
		lv_obj_align(net_name_l[i], LV_ALIGN_LEFT_MID, 20, 0);
		lv_label_set_long_mode(net_name_l[i], LV_LABEL_LONG_MODE_DOTS);
		lv_obj_set_width(net_name_l[i], (w - 2 * MARGIN) / 2);
		net_info_l[i] = lv_label_create(net_rows[i]);
		if (small_f) lv_obj_set_style_text_font(net_info_l[i], small_f, 0);
		lv_label_set_text(net_info_l[i], "");
		lv_obj_align(net_info_l[i], LV_ALIGN_RIGHT_MID, -20 - 2 * NET_ICON - 14 - 24, 0);
		lv_font_t *nf = st_font(ST_ICON_SMALL, NET_ICON);   /* colour inherited: inverted when pressed */
		lv_font_t *bf = st_font(ST_ICON_SMALL, NET_ICON + 14);   /* the bars glyph is drawn small */
		net_lock_i[i] = lv_label_create(net_rows[i]);
		net_bars_i[i] = lv_label_create(net_rows[i]);
		if (nf) lv_obj_set_style_text_font(net_lock_i[i], nf, 0);
		if (bf) lv_obj_set_style_text_font(net_bars_i[i], bf, 0);
		lv_label_set_text(net_lock_i[i], "");
		lv_label_set_text(net_bars_i[i], "");
		lv_obj_align(net_lock_i[i], LV_ALIGN_RIGHT_MID, -20 - NET_ICON - 14 - 12, 0);
		lv_obj_align(net_bars_i[i], LV_ALIGN_RIGHT_MID, -20, 0);
		lv_obj_set_hidden(net_rows[i], true);
	}

	/* network page */
	lv_obj_t *pn = pages[P_NET] = page(scr, w, h);
	lv_obj_move_background(pn);
	net_info = lv_label_create(pn);
	if (text_f) lv_obj_set_style_text_font(net_info, text_f, 0);
	lv_label_set_text(net_info, "");
	lv_obj_set_pos(net_info, MARGIN, TOP);
	pw_l = lv_label_create(pn);
	if (text_f) lv_obj_set_style_text_font(pw_l, text_f, 0);
	lv_label_set_text(pw_l, "Password");
	lv_obj_set_pos(pw_l, MARGIN, TOP + 70);
	pw_ta = lv_textarea_create(pn);
	lv_obj_remove_style_all(pw_ta);
	lv_obj_set_pos(pw_ta, MARGIN, TOP + 130);
	lv_obj_set_size(pw_ta, w - 2 * MARGIN - 220, BUTTON_H);
	lv_textarea_set_one_line(pw_ta, true);
	lv_textarea_set_password_mode(pw_ta, true);
	lv_textarea_set_password_bullet(pw_ta, "*");
	lv_textarea_set_password_show_time(pw_ta, 0);
	lv_textarea_set_max_length(pw_ta, 63);
	if (text_f) lv_obj_set_style_text_font(pw_ta, text_f, 0);
	lv_obj_set_style_border_width(pw_ta, 3, 0);
	lv_obj_set_style_border_color(pw_ta, lv_color_black(), 0);
	lv_obj_set_style_radius(pw_ta, 12, 0);
	lv_obj_set_style_pad_hor(pw_ta, 16, 0);
	lv_obj_set_style_pad_top(pw_ta, 22, 0);
	lv_obj_set_style_text_color(pw_ta, lv_color_black(), 0);
	/* cursor: a fixed bar, no blinking (every blink would be a panel update) */
	lv_obj_set_style_border_side(pw_ta, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
	lv_obj_set_style_border_width(pw_ta, 3, LV_PART_CURSOR);
	lv_obj_set_style_border_color(pw_ta, lv_color_black(), LV_PART_CURSOR);
	lv_obj_set_style_anim_duration(pw_ta, 0, LV_PART_CURSOR);
	lv_obj_add_state(pw_ta, LV_STATE_FOCUSED);
	pw_show_b = button(pn, "Show", w - MARGIN - 200, TOP + 130, 200, BUTTON_H, pw_show_clicked, NULL, NULL);
	int bw = (w - 2 * MARGIN - 16) / 2;
	connect_b = button(pn, "Connect", MARGIN, TOP + 80, bw, BUTTON_H, connect_clicked, NULL, NULL);
	forget_b = button(pn, "Forget", MARGIN + bw + 16, TOP + 80, bw, BUTTON_H, forget_clicked, NULL, NULL);
	net_msg = lv_label_create(pn);
	if (text_f) lv_obj_set_style_text_font(net_msg, text_f, 0);
	lv_obj_set_width(net_msg, w - 2 * MARGIN);
	lv_label_set_long_mode(net_msg, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(net_msg, "");
	lv_obj_set_pos(net_msg, MARGIN, TOP + 200);
	kb = lv_buttonmatrix_create(pn);
	/* no pressed look: with it LVGL redrew the whole keyboard (~1048x480) on press and release, which
	 * made typing take ~1 s per key on the panel (einkd -v log 2026-12-07). Now a key changes only the
	 * text field: one small update. */
	style_matrix_ex(kb, 0);
	lv_obj_set_style_pad_row(kb, 10, 0);
	lv_obj_set_pos(kb, MARGIN / 2, h - 5 * 96 - MARGIN - 12);   /* room to the bottom edge */
	lv_obj_set_size(kb, w - MARGIN, 5 * 96);
	kb_set(kb_lower);
	lv_obj_add_event_cb(kb, kb_clicked, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(kb, kb_feedback, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(kb, kb_feedback, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(kb, kb_feedback, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(kb, kb_feedback, LV_EVENT_PRESS_LOST, NULL);
	kb_hl = lv_obj_create(pn);
	lv_obj_remove_style_all(kb_hl);
	lv_obj_set_clickable(kb_hl, false);
	lv_obj_set_style_bg_color(kb_hl, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(kb_hl, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(kb_hl, 12, 0);
	kb_hl_l = lv_label_create(kb_hl);
	if (text_f) lv_obj_set_style_text_font(kb_hl_l, text_f, 0);
	lv_obj_set_style_text_color(kb_hl_l, lv_color_white(), 0);
	lv_label_set_text(kb_hl_l, "");
	lv_obj_center(kb_hl_l);
	lv_obj_set_hidden(kb_hl, true);

	wifi_t = lv_timer_create(wifi_update, 2000, NULL);
	lv_timer_pause(wifi_t);
}

/* ---------------- Sleep and power ---------------- */

#define BATT_MAX 4000                /* log lines read (b6-battlog keeps at most 4000) */
#define GRAPH_PTS 145                /* 24 h, every 10 min */

static const char *const sleep_map[] = { "Off", "2", "5", "10", "15", "30", "60", "" };
static const int sleep_min[] = { 0, 2, 5, 10, 15, 30, 60 };
static lv_obj_t *batt_l, *awake_l, *asleep_l, *charge_l, *graph, *sleep_m, *usb_m, *usbwake_m, *cover_m;
static lv_chart_series_t *graph_s;

static const char *power_conf(void)
{
	const char *p = getenv("B6_POWER_CONF");
	return p && *p ? p : "/etc/b6-power.conf";
}

/* KEY=value of a shell-style config (quotes removed) into out; -1 if absent */
static int conf_get_at(const char *path, const char *key, char *out, size_t n)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	char l[256];
	size_t kl = strlen(key);
	int found = -1;
	while (fgets(l, sizeof l, f)) {
		if (strncmp(l, key, kl) || l[kl] != '=') continue;
		char *v = l + kl + 1;
		v[strcspn(v, "\n")] = 0;
		if (*v == '"' || *v == '\'') { v++; v[strcspn(v, "\"'")] = 0; }
		snprintf(out, n, "%s", v);
		found = 0;
	}
	fclose(f);
	return found;
}

/* Set KEY=value in a shell-style config: replaces the line or appends it; written atomically. */
static int conf_set_at(const char *path, const char *key, const char *val)
{
	static char buf[16384], out[16600];
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0, kl = strlen(key), o = 0;
	if (f) fclose(f);
	buf[n] = 0;
	int done = 0;
	for (char *l = buf; *l; ) {
		char *e = strchr(l, '\n');
		size_t len = e ? (size_t)(e - l) + 1 : strlen(l);
		if (!strncmp(l, key, kl) && l[kl] == '=') {
			if (!done) o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", key, val);
			done = 1;
		} else if (o + len < sizeof out) {
			memcpy(out + o, l, len);
			o += len;
		}
		l += len;
	}
	if (!done) {
		if (o && out[o - 1] != '\n') out[o++] = '\n';
		o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", key, val);
	}
	char tmp[300];
	snprintf(tmp, sizeof tmp, "%s.new", path);
	f = fopen(tmp, "w");
	if (!f) return -1;
	int ok = fwrite(out, 1, o, f) == o;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(tmp, path) < 0) { unlink(tmp); return -1; }
	return 0;
}

static int conf_get(const char *key, char *out, size_t n) { return conf_get_at(power_conf(), key, out, n); }
static int conf_set(const char *key, const char *val) { return conf_set_at(power_conf(), key, val); }

static void power_update(lv_timer_t *timer)
{
	(void)timer;
	static struct batt_rec r[BATT_MAX];
	static int32_t pts[GRAPH_PTS];
	char p[256], cap[16] = "?", st[48] = "", t[200], a[32];
	snprintf(p, sizeof p, "%s/sys/class/power_supply/battery/capacity", sysroot());
	read_line(p, cap, sizeof cap);
	snprintf(p, sizeof p, "%s/sys/class/power_supply/battery/status", sysroot());
	read_line(p, st, sizeof st);
	for (char *c = st; *c; c++) *c = (char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
	snprintf(t, sizeof t, "Battery: %s %%%s%s%s", atoi(cap) < 0 ? "?" : cap, st[0] ? " (" : "", st, st[0] ? ")" : "");
	set_text(batt_l, t);

	const char *lp = getenv("B6_BATTLOG_FILE");
	int n = batt_read(lp && *lp ? lp : "/var/lib/b6/battery.log", r, BATT_MAX);
	long now = (long)time(NULL);
	struct batt_usage u;
	batt_usage(r, n, now, 86400, &u);
	/* one line each: together they wrapped into the next line (the owner 2026-12-07) */
	if (u.awake_ph >= 0) snprintf(t, sizeof t, "Awake: %.1f %% per hour (last 24 h)", u.awake_ph);
	else snprintf(t, sizeof t, "Awake: not enough data yet");
	set_text(awake_l, t);
	if (u.asleep_ph >= 0) snprintf(t, sizeof t, "Asleep: %.1f %% per hour (last 24 h)", u.asleep_ph);
	else snprintf(t, sizeof t, "Asleep: not enough data yet");
	set_text(asleep_l, t);
	if (u.charging_now) snprintf(t, sizeof t, "On the charger");
	else if (u.last_charge) { batt_ago(now - u.last_charge, a, sizeof a); snprintf(t, sizeof t, "Last charged %s ago", a); }
	else snprintf(t, sizeof t, "Last charge: not in the history yet");
	set_text(charge_l, t);
	batt_series(r, n, now, 86400, GRAPH_PTS, pts, LV_CHART_POINT_NONE);
	lv_chart_set_series_values(graph, graph_s, pts, GRAPH_PTS);
	lv_chart_refresh(graph);
}

static void power_read(void)
{
	char v[32];
	struct einkd_ctl_reply r;
	int m = 10;
	if (b6lv_ctl(EINKD_CTL_IDLE, EINKD_PROFILE_BACK, &r) == 0 && r.status == 0) m = atoi(r.text);
	else if (conf_get("AUTO_SLEEP", v, sizeof v) == 0) m = atoi(v);
	lv_buttonmatrix_clear_button_ctrl_all(sleep_m, LV_BUTTONMATRIX_CTRL_CHECKED);
	for (int i = 0; i < (int)(sizeof sleep_min / sizeof sleep_min[0]); i++)
		if (sleep_min[i] == m) lv_buttonmatrix_set_button_ctrl(sleep_m, (uint32_t)i, LV_BUTTONMATRIX_CTRL_CHECKED);
	int usb = conf_get("USB_STAY_AWAKE", v, sizeof v) < 0 || !strcmp(v, "yes");
	lv_obj_set_state(usb_m, LV_STATE_CHECKED, usb);
	/* b6-suspend defaults: yes */
	lv_obj_set_state(usbwake_m, LV_STATE_CHECKED, conf_get("USB_WAKE", v, sizeof v) < 0 || !strcmp(v, "yes"));
	lv_obj_set_state(cover_m, LV_STATE_CHECKED, conf_get("COVER_WAKE", v, sizeof v) < 0 || !strcmp(v, "yes"));
}

static void sleep_changed(lv_event_t *e)
{
	(void)e;
	uint32_t i = lv_buttonmatrix_get_selected_button(sleep_m);
	if (i >= sizeof sleep_min / sizeof sleep_min[0]) return;
	char v[16];
	snprintf(v, sizeof v, "%d", sleep_min[i]);
	if (conf_set("AUTO_SLEEP", v) < 0) fprintf(stderr, "b6-settings: %s: %s\n", power_conf(), strerror(errno));
	b6lv_ctl(EINKD_CTL_IDLE, sleep_min[i], NULL);
	power_read();
}

/* a power switch: user data = the config key */
static void power_switch_changed(lv_event_t *e)
{
	lv_obj_t *sw = lv_event_get_target_obj(e);
	const char *key = lv_event_get_user_data(e);
	if (conf_set(key, lv_obj_has_state(sw, LV_STATE_CHECKED) ? "yes" : "no") < 0)
		fprintf(stderr, "b6-settings: %s: %s\n", power_conf(), strerror(errno));
	power_read();
}

static void open_power(lv_event_t *e) { (void)e; power_read(); push(P_POWER); }

static lv_obj_t *plain_label(lv_obj_t *parent, const lv_font_t *f, const char *text, int x, int y, int w)
{
	lv_obj_t *l = lv_label_create(parent);
	if (f) lv_obj_set_style_text_font(l, f, 0);
	if (w > 0) { lv_obj_set_width(l, w); lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP); }
	lv_label_set_text(l, text);
	lv_obj_set_pos(l, x, y);
	return l;
}

static void power_page(lv_obj_t *scr, int w, int h)
{
	lv_obj_t *pp = pages[P_POWER] = page(scr, w, h);
	lv_obj_move_background(pp);
	int cw = w - 2 * MARGIN;
	batt_l = plain_label(pp, bold_f, "", MARGIN, TOP, cw);
	awake_l = plain_label(pp, text_f, "", MARGIN, TOP + 60, 0);
	asleep_l = plain_label(pp, text_f, "", MARGIN, TOP + 108, 0);
	charge_l = plain_label(pp, text_f, "", MARGIN, TOP + 156, 0);
	/* 24 h graph: battery % as a black line, 0/25/50/75/100 % lines */
	int gy = TOP + 230, gh = 300, lw = 110;
	graph = lv_chart_create(pp);
	lv_obj_remove_style_all(graph);
	lv_obj_set_pos(graph, MARGIN + lw, gy);
	lv_obj_set_size(graph, cw - lw, gh);
	lv_chart_set_type(graph, LV_CHART_TYPE_LINE);
	lv_chart_set_point_count(graph, GRAPH_PTS);
	lv_chart_set_axis_range(graph, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
	lv_chart_set_div_line_count(graph, 5, 0);
	lv_chart_set_update_mode(graph, LV_CHART_UPDATE_MODE_SHIFT);
	lv_obj_set_style_border_width(graph, 2, 0);
	lv_obj_set_style_border_color(graph, lv_color_black(), 0);
	lv_obj_set_style_line_color(graph, lv_color_make(0x99, 0x99, 0x99), LV_PART_MAIN);
	lv_obj_set_style_line_width(graph, 1, LV_PART_MAIN);
	lv_obj_set_style_line_width(graph, 4, LV_PART_ITEMS);
	lv_obj_set_style_width(graph, 0, LV_PART_INDICATOR);       /* no point markers */
	lv_obj_set_style_height(graph, 0, LV_PART_INDICATOR);
	graph_s = lv_chart_add_series(graph, lv_color_black(), LV_CHART_AXIS_PRIMARY_Y);
	static const char *const pct[] = { "100 %", "50 %", "0 %" };
	for (int k = 0; k < 3; k++) plain_label(pp, small_f, pct[k], MARGIN, gy + k * (gh / 2) - (k ? (k == 2 ? 30 : 15) : 0), 0);
	plain_label(pp, small_f, "-24 h", MARGIN + lw, gy + gh + 6, 0);
	lv_obj_t *nl = plain_label(pp, small_f, "now", 0, gy + gh + 6, 0);
	lv_obj_align_to(nl, graph, LV_ALIGN_OUT_BOTTOM_RIGHT, 0, 6);

	int y = gy + gh + 70;
	plain_label(pp, text_f, "Sleep after (minutes without touch or key)", MARGIN, y, cw);
	sleep_m = lv_buttonmatrix_create(pp);
	style_matrix(sleep_m);
	lv_obj_set_pos(sleep_m, MARGIN, y + 56);
	lv_obj_set_size(sleep_m, cw, BUTTON_H);
	lv_buttonmatrix_set_map(sleep_m, sleep_map);
	lv_obj_add_event_cb(sleep_m, sleep_changed, LV_EVENT_VALUE_CHANGED, NULL);
	y += 56 + BUTTON_H + 36;
	plain_label(pp, text_f, "Stay awake while USB is connected to a computer", MARGIN, y, cw - 170);
	usb_m = st_switch(pp, MARGIN + cw - 128, y + 10);
	lv_obj_add_event_cb(usb_m, power_switch_changed, LV_EVENT_VALUE_CHANGED, (void *)"USB_STAY_AWAKE");
	y += 110;
	plain_label(pp, text_f, "Wake when USB is plugged in", MARGIN, y, cw - 170);
	usbwake_m = st_switch(pp, MARGIN + cw - 128, y + 10);
	lv_obj_add_event_cb(usbwake_m, power_switch_changed, LV_EVENT_VALUE_CHANGED, (void *)"USB_WAKE");
	y += 110;
	plain_label(pp, text_f, "Wake when the cover is opened", MARGIN, y, cw - 170);
	cover_m = st_switch(pp, MARGIN + cw - 128, y + 10);
	lv_obj_add_event_cb(cover_m, power_switch_changed, LV_EVENT_VALUE_CHANGED, (void *)"COVER_WAKE");
	y += 110;
	plain_label(pp, small_f, "A wall charger wakes the reader but does not keep it awake. WiFi is switched off "
				 "during sleep and on again after it.", MARGIN, y, cw);

	power_t = lv_timer_create(power_update, 60000, NULL);
	lv_timer_pause(power_t);
}

/* ---------------- Date and time ---------------- */

#define ZROWS 10                     /* zone list rows per page */
#define ZROW_H 90
#define ZROW_GAP 10
#define ZMAX 400                     /* cities per region (America: ~150) */

enum { ST_DAY, ST_MON, ST_YEAR, ST_HOUR, ST_MIN, NSTEP };
static lv_obj_t *now_l, *zone_l, *sync_l, *fmt_m, *step_l[NSTEP], *set_note_l;
static int step_v[NSTEP];
static char sync_before[64];         /* clock.last when "Sync now" was pressed */
static long long sync_started;       /* monotonic ms; 0 = no sync running */
static const char *const fmt_map[] = { "24 h", "12 h", "" };

struct zlist {
	lv_obj_t *row[ZROWS], *row_l[ZROWS], *prev, *next, *pg_l;
	char (*items)[TZ_NAME];
	int n, first;
	char cur[TZ_NAME];               /* item to mark as current */
};
static struct zlist zreg, zcity;
static char city_items[ZMAX][TZ_NAME], reg_items[TZ_NREGIONS][TZ_NAME];

static const char *time_conf(void)
{
	const char *p = getenv("B6_TIME_CONF");
	return p && *p ? p : "/etc/b6-time.conf";
}

static const char *clock_cmd(void)
{
	const char *p = getenv("B6_CLOCK_CMD");
	return p && *p ? p : "/usr/local/sbin/b6-clock";
}

static long long mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int clock_12h(void)
{
	char v[16];
	return conf_get_at(time_conf(), "CLOCK_FORMAT", v, sizeof v) == 0 && !strcmp(v, "12");
}

static void read_last(char *out, size_t n)
{
	const char *p = getenv("B6_CLOCK_LAST");
	FILE *f = fopen(p && *p ? p : "/var/lib/b6/clock.last", "r");
	out[0] = 0;
	if (!f) return;
	if (!fgets(out, (int)n, f)) out[0] = 0;
	fclose(f);
	out[strcspn(out, "\n")] = 0;
}

static int days_in(int mon, int year)
{
	static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	int leap = (year % 4 == 0 && year % 100) || year % 400 == 0;
	return mon == 2 && leap ? 29 : d[mon - 1];
}

static void steps_show(void)
{
	static const char *const mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	char b[16];
	snprintf(b, sizeof b, "%d", step_v[ST_DAY]);
	set_text(step_l[ST_DAY], b);
	set_text(step_l[ST_MON], mon[step_v[ST_MON] - 1]);
	snprintf(b, sizeof b, "%d", step_v[ST_YEAR]);
	set_text(step_l[ST_YEAR], b);
	snprintf(b, sizeof b, "%02d", step_v[ST_HOUR]);
	set_text(step_l[ST_HOUR], b);
	snprintf(b, sizeof b, "%02d", step_v[ST_MIN]);
	set_text(step_l[ST_MIN], b);
}

static void steps_from_now(void)
{
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	step_v[ST_DAY] = tm.tm_mday;
	step_v[ST_MON] = tm.tm_mon + 1;
	step_v[ST_YEAR] = tm.tm_year + 1900;
	step_v[ST_HOUR] = tm.tm_hour;
	step_v[ST_MIN] = tm.tm_min;
	if (step_v[ST_YEAR] < 2024) step_v[ST_YEAR] = 2024;
	if (step_v[ST_YEAR] > 2099) step_v[ST_YEAR] = 2099;
	steps_show();
	set_text(set_note_l, "");
}

static void step_clicked(lv_event_t *e)
{
	int a = (int)(intptr_t)lv_event_get_user_data(e), k = a / 2, d = a % 2 ? -1 : 1;
	static const int lo[] = { 1, 1, 2024, 0, 0 }, hi[] = { 31, 12, 2099, 23, 59 };
	int h = k == ST_DAY ? days_in(step_v[ST_MON], step_v[ST_YEAR]) : hi[k];
	step_v[k] += d;
	if (step_v[k] > h) step_v[k] = lo[k];
	if (step_v[k] < lo[k]) step_v[k] = h;
	int dm = days_in(step_v[ST_MON], step_v[ST_YEAR]);
	if (step_v[ST_DAY] > dm) step_v[ST_DAY] = dm;
	steps_show();
	set_text(set_note_l, "");
}

static void set_clicked(lv_event_t *e)
{
	(void)e;
	struct tm tm = { .tm_mday = step_v[ST_DAY], .tm_mon = step_v[ST_MON] - 1, .tm_year = step_v[ST_YEAR] - 1900,
			 .tm_hour = step_v[ST_HOUR], .tm_min = step_v[ST_MIN], .tm_isdst = -1 };
	time_t t = mktime(&tm);
	if (t == (time_t)-1) return;
	char cmd[400];
	snprintf(cmd, sizeof cmd, "%s set %lld", clock_cmd(), (long long)t);
	b6lv_spawn(cmd);
	set_text(set_note_l, "Set. Network time replaces it once WiFi is connected.");
}

static void time_update(lv_timer_t *timer)
{
	(void)timer;
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	char wd[16], mo[16], d[64], hm[32], b[160];
	strftime(wd, sizeof wd, "%A", &tm);
	strftime(mo, sizeof mo, "%B", &tm);
	snprintf(d, sizeof d, "%s, %d %s %d", wd, tm.tm_mday, mo, tm.tm_year + 1900);
	if (clock_12h()) snprintf(hm, sizeof hm, "%d:%02d %s", (tm.tm_hour + 11) % 12 + 1, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
	else snprintf(hm, sizeof hm, "%02d:%02d", tm.tm_hour, tm.tm_min);
	snprintf(b, sizeof b, "%s, %s", d, hm);
	set_text(now_l, b);

	char z[TZ_NAME], r[32], c[TZ_NAME], dc[96];
	tz_current(z, sizeof z);
	tz_split(z, r, sizeof r, c, sizeof c);
	tz_display(c, dc, sizeof dc);
	snprintf(b, sizeof b, "Time zone: %s", !z[0] ? "unknown" : !c[0] ? "UTC" : dc);
	set_text(zone_l, b);

	char last[64], ago[32], src[16] = "";
	read_last(last, sizeof last);
	long when = 0;
	sscanf(last, "%ld %15s", &when, src);
	if (sync_started && strcmp(last, sync_before)) sync_started = 0;
	if (sync_started && mono_ms() - sync_started > 40000) {
		sync_started = 0;
		set_text(sync_l, "Sync failed. Is WiFi connected?");
		return;
	}
	if (sync_started) { set_text(sync_l, "Synchronising..."); return; }
	if (!when) { set_text(sync_l, "Last sync: none yet"); return; }
	batt_ago((long)t - when, ago, sizeof ago);
	snprintf(b, sizeof b, "Last sync: %s ago (%s)", ago,
		 !strcmp(src, "network") ? "WiFi" : !strcmp(src, "host") ? "USB" : !strcmp(src, "manual") ? "set by hand" : src);
	set_text(sync_l, b);
}

static void sync_clicked(lv_event_t *e)
{
	(void)e;
	char cmd[300];
	read_last(sync_before, sizeof sync_before);
	sync_started = mono_ms();
	snprintf(cmd, sizeof cmd, "%s sync", clock_cmd());
	b6lv_spawn(cmd);
	time_update(NULL);
}

static void fmt_read(void)
{
	lv_buttonmatrix_clear_button_ctrl_all(fmt_m, LV_BUTTONMATRIX_CTRL_CHECKED);
	lv_buttonmatrix_set_button_ctrl(fmt_m, clock_12h() ? 1 : 0, LV_BUTTONMATRIX_CTRL_CHECKED);
}

static void fmt_changed(lv_event_t *e)
{
	(void)e;
	uint32_t i = lv_buttonmatrix_get_selected_button(fmt_m);
	if (i > 1) return;
	if (conf_set_at(time_conf(), "CLOCK_FORMAT", i ? "12" : "24") < 0)
		fprintf(stderr, "b6-settings: %s: %s\n", time_conf(), strerror(errno));
	fmt_read();
	time_update(NULL);
}

static void open_time(lv_event_t *e)
{
	(void)e;
	char z[TZ_NAME];
	tz_current(z, sizeof z);
	if (z[0]) tz_apply(z);                     /* the zone may have changed since start */
	steps_from_now();
	fmt_read();
	push(P_TIME);
}

/* zone lists: pages of ZROWS rows, Previous / Next */
static void zlist_show(struct zlist *zl, int city)
{
	char b[TZ_NAME + 40], dn[TZ_NAME + 16];
	for (int i = 0; i < ZROWS; i++) {
		int k = zl->first + i;
		lv_obj_set_hidden(zl->row[i], k >= zl->n);
		if (k >= zl->n) continue;
		if (city) tz_display(zl->items[k], dn, sizeof dn); else snprintf(dn, sizeof dn, "%s", zl->items[k]);
		snprintf(b, sizeof b, "%s%s", dn, !strcmp(zl->items[k], zl->cur) ? "  (current)" : "");
		set_text(zl->row_l[i], b);
	}
	int pages = (zl->n + ZROWS - 1) / ZROWS;
	lv_obj_set_hidden(zl->prev, pages < 2);
	lv_obj_set_hidden(zl->next, pages < 2);
	snprintf(b, sizeof b, pages > 1 ? "%d / %d" : "", zl->first / ZROWS + 1, pages);
	set_text(zl->pg_l, b);
}

static void zone_done(const char *zone)
{
	if (tz_set(zone) < 0) { fprintf(stderr, "b6-settings: time zone %s: %s\n", zone, strerror(errno)); return; }
	while (depth > 1 && stack[depth - 1] != P_TIME) depth--;
	steps_from_now();
	show();
	time_update(NULL);
}

static void zrow_clicked(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	if (stack[depth - 1] == P_ZREGION) {
		const char *reg = zreg.items[zreg.first + i];
		if (!strcmp(reg, "UTC")) { zone_done("Etc/UTC"); return; }
		snprintf(zone_title, sizeof zone_title, "%s", reg);
		zcity.n = tz_cities(reg, city_items, ZMAX);
		zcity.first = 0;
		char z[TZ_NAME], r[32];
		tz_current(z, sizeof z);
		tz_split(z, r, sizeof r, zcity.cur, sizeof zcity.cur);
		if (strcmp(r, reg)) zcity.cur[0] = 0;
		for (int k = 0; k < zcity.n; k++)
			if (zcity.cur[0] && !strcmp(city_items[k], zcity.cur)) zcity.first = k / ZROWS * ZROWS;
		zlist_show(&zcity, 1);
		push(P_ZCITY);
	} else {
		char z[TZ_NAME * 2];
		snprintf(z, sizeof z, "%s/%s", zone_title, zcity.items[zcity.first + i]);
		zone_done(z);
	}
}

static void zpage_clicked(lv_event_t *e)
{
	int d = (int)(intptr_t)lv_event_get_user_data(e);
	int city = stack[depth - 1] == P_ZCITY;
	struct zlist *zl = city ? &zcity : &zreg;
	int pages = (zl->n + ZROWS - 1) / ZROWS, pg = zl->first / ZROWS;
	pg = (pg + d + pages) % pages;
	zl->first = pg * ZROWS;
	zlist_show(zl, city);                      /* normal UI refresh (REGAL): a forced full refresh
						    * flashed every row as a black box (the owner 2026-12-07) */
}

static void open_zones(lv_event_t *e)
{
	(void)e;
	char z[TZ_NAME], c[TZ_NAME];
	tz_current(z, sizeof z);
	tz_split(z, zreg.cur, sizeof zreg.cur, c, sizeof c);
	if (!z[0]) zreg.cur[0] = 0;
	zreg.first = 0;
	zlist_show(&zreg, 0);
	push(P_ZREGION);
}

static void zlist_page(lv_obj_t *scr, int w, int h, int pg, struct zlist *zl, char (*items)[TZ_NAME])
{
	lv_obj_t *p = pages[pg] = page(scr, w, h);
	lv_obj_move_background(p);
	zl->items = items;
	for (int i = 0; i < ZROWS; i++) {
		zl->row[i] = button(p, "", MARGIN, TOP + i * (ZROW_H + ZROW_GAP), w - 2 * MARGIN, ZROW_H, zrow_clicked,
				    (void *)(intptr_t)i, &zl->row_l[i]);
		lv_obj_align(zl->row_l[i], LV_ALIGN_LEFT_MID, 24, 0);
	}
	int y = TOP + ZROWS * (ZROW_H + ZROW_GAP) + 10;
	zl->prev = button(p, "Previous", MARGIN, y, 300, ZROW_H, zpage_clicked, (void *)(intptr_t)-1, NULL);
	zl->next = button(p, "Next", w - MARGIN - 300, y, 300, ZROW_H, zpage_clicked, (void *)(intptr_t)1, NULL);
	zl->pg_l = plain_label(p, text_f, "", 0, 0, 0);
	lv_obj_align(zl->pg_l, LV_ALIGN_TOP_MID, 0, y + 24);
}

static void time_pages(lv_obj_t *scr, int w, int h)
{
	lv_obj_t *p = pages[P_TIME] = page(scr, w, h);
	lv_obj_move_background(p);
	int cw = w - 2 * MARGIN;
	now_l = plain_label(p, bold_f, "", MARGIN, TOP, cw);
	button(p, "", MARGIN, TOP + 70, cw, BUTTON_H, open_zones, NULL, &zone_l);
	lv_obj_align(zone_l, LV_ALIGN_LEFT_MID, 24, 0);
	sync_l = plain_label(p, text_f, "", MARGIN, TOP + 200, cw - 320);
	button(p, "Sync now", w - MARGIN - 300, TOP + 180, 300, BUTTON_H, sync_clicked, NULL, NULL);

	plain_label(p, text_f, "Clock format", MARGIN, TOP + 310, cw);
	fmt_m = lv_buttonmatrix_create(p);
	style_matrix(fmt_m);
	lv_obj_set_pos(fmt_m, MARGIN, TOP + 366);
	lv_obj_set_size(fmt_m, cw, BUTTON_H);
	lv_buttonmatrix_set_map(fmt_m, fmt_map);
	lv_obj_add_event_cb(fmt_m, fmt_changed, LV_EVENT_VALUE_CHANGED, NULL);

	/* set by hand: one column per field, + / value / - */
	int y = TOP + 500, gap = 16, colw = (cw - (NSTEP - 1) * gap) / NSTEP;
	plain_label(p, text_f, "Set by hand", MARGIN, y, cw);
	static const char *const head[] = { "Day", "Month", "Year", "Hour", "Minute" };
	for (int k = 0; k < NSTEP; k++) {
		int x = MARGIN + k * (colw + gap);
		lv_obj_t *hl = plain_label(p, small_f, head[k], 0, 0, colw);
		lv_obj_set_style_text_align(hl, LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(hl, x, y + 60);
		button(p, "+", x, y + 100, colw, 80, step_clicked, (void *)(intptr_t)(k * 2), NULL);
		step_l[k] = plain_label(p, bold_f, "", 0, 0, colw);
		lv_obj_set_style_text_align(step_l[k], LV_TEXT_ALIGN_CENTER, 0);
		lv_obj_set_pos(step_l[k], x, y + 196);
		button(p, "-", x, y + 260, colw, 80, step_clicked, (void *)(intptr_t)(k * 2 + 1), NULL);
	}
	button(p, "Set", MARGIN, y + 370, 300, BUTTON_H, set_clicked, NULL, NULL);
	set_note_l = plain_label(p, small_f, "", MARGIN + 330, y + 382, cw - 330);
	plain_label(p, small_f, "With WiFi the clock is set from the network (pool.ntp.org) every hour, over USB from "
				 "the computer.", MARGIN, y + 490, cw);

	zlist_page(scr, w, h, P_ZREGION, &zreg, reg_items);
	zreg.n = TZ_NREGIONS;
	for (int i = 0; i < TZ_NREGIONS; i++) snprintf(reg_items[i], TZ_NAME, "%s", tz_regions[i]);
	zlist_page(scr, w, h, P_ZCITY, &zcity, city_items);

	time_tm = lv_timer_create(time_update, 2000, NULL);
	lv_timer_pause(time_tm);
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_INFO) info_update(NULL);   /* back in front */
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_DISPLAY) light_page_read();
	if (m->h.type == EINKD_VISIBLE && (stack[depth - 1] == P_WIFI || stack[depth - 1] == P_NET)) wifi_update(NULL);
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_POWER) { power_read(); power_update(NULL); }
	if (m->h.type == EINKD_VISIBLE && stack[depth - 1] == P_TIME) { fmt_read(); time_update(NULL); }
}

/* the top page's values: WiFi network, light, auto sleep, time zone */
static void top_values(void)
{
	char b[160], v[32];
	if (!wifi_service_on()) snprintf(b, sizeof b, "Off");
	else snprintf(b, sizeof b, "%s", cur_net.ssid[0] && cur_net.current ? show_ssid(cur_net.ssid) : "On");
	set_text(top_v[0], b);
	int on, in, wa;
	light_read(&on, &in, &wa);
	if (on) snprintf(b, sizeof b, "Light %d %%", in); else snprintf(b, sizeof b, "Light off");
	set_text(top_v[1], b);
	int m = conf_get("AUTO_SLEEP", v, sizeof v) == 0 ? atoi(v) : 10;
	if (m > 0) snprintf(b, sizeof b, "Sleep after %d min", m); else snprintf(b, sizeof b, "No auto sleep");
	set_text(top_v[2], b);
	char z[TZ_NAME], r[32], c[TZ_NAME], dc[96];
	tz_current(z, sizeof z);
	tz_split(z, r, sizeof r, c, sizeof c);
	tz_display(c, dc, sizeof dc);
	set_text(top_v[3], !z[0] ? "" : !c[0] ? "UTC" : dc);
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	if (b6lv_init(&ui, EINKD_ROLE_APP, 0, "settings") < 0) return 1;
	ui.on_key = on_key;
	ui.on_msg = on_msg;
	text_f = st_font(ST_TEXT, 34);
	bold_f = st_font(ST_BOLD, ST_TITLE_PX);
	small_f = st_font(ST_TEXT, ST_NOTE_PX);
	int w = ui.c.w, h = ui.c.h;

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

	/* header (docs/ui-design.md): back arrow (below the top page), upper-case title, a line below */
	title_l = st_header(scr, w, "", back_clicked, NULL);
	back_b = lv_obj_get_child(scr, 0);

	/* top page: one button per section */
	lv_obj_t *pt = pages[P_TOP] = page(scr, w, h);
	lv_obj_move_background(pt);
	static const struct { const char *t; lv_event_cb_t cb; uint32_t icon; } top[] = {
		{ "WiFi", open_wifi, TI_WIFI }, { "Display and light", open_display, TI_SUN },
		{ "Sleep and power", open_power, TI_BATTERY_1 + 2 }, { "Date and time", open_time, TI_CLOCK },
		{ "Soft keys", open_keys, TI_KEYBOARD }, { "Info", open_info, TI_INFO },
	};
	lv_obj_t *top_b[sizeof top / sizeof top[0]];
	for (int i = 0; i < (int)(sizeof top / sizeof top[0]); i++)
		top_b[i] = st_row(pt, 0, HEADER_H + i * ST_ROW_H, w, top[i].icon, top[i].t, top[i].cb, NULL, &top_v[i]);

	/* Display and light page: frontlight (on/off, presets, brightness, warmth, reset), then the default
	 * display mode */
	enum { LY = 110 };                        /* below the presets row */
	lv_obj_t *pd = pages[P_DISPLAY] = page(scr, w, h);
	lv_obj_move_background(pd);
	lv_obj_t *fl = lv_label_create(pd);
	if (text_f) lv_obj_set_style_text_font(fl, text_f, 0);
	lv_label_set_text(fl, "Frontlight");
	lv_obj_set_pos(fl, MARGIN, TOP + 40);
	light_m = st_switch(pd, w - MARGIN - 128, TOP + 26);
	lv_obj_add_event_cb(light_m, light_onoff, LV_EVENT_VALUE_CHANGED, NULL);
	st_hline(pd, MARGIN, TOP + 130, w - 2 * MARGIN, 1);
	for (int i = 0; i < LIGHT_NPRESETS; i++) lpreset_map[i] = LIGHT_PRESET_LABELS[i];
	lpreset_map[LIGHT_NPRESETS] = "";
	lpreset_m = lv_buttonmatrix_create(pd);
	style_matrix(lpreset_m);
	lv_obj_set_pos(lpreset_m, MARGIN, TOP + 160);
	lv_obj_set_size(lpreset_m, w - 2 * MARGIN, BUTTON_H);
	lv_buttonmatrix_set_map(lpreset_m, lpreset_map);
	lv_buttonmatrix_set_button_ctrl_all(lpreset_m, LV_BUTTONMATRIX_CTRL_CHECKABLE);
	lv_buttonmatrix_set_one_checked(lpreset_m, true);
	lv_obj_add_event_cb(lpreset_m, lpreset_changed, LV_EVENT_VALUE_CHANGED, NULL);
	bright_l = lv_label_create(pd);
	warm_l = lv_label_create(pd);
	if (text_f) { lv_obj_set_style_text_font(bright_l, text_f, 0); lv_obj_set_style_text_font(warm_l, text_f, 0); }
	lv_label_set_text(bright_l, "");
	lv_label_set_text(warm_l, "");
	lv_obj_set_pos(bright_l, MARGIN, TOP + LY + 190);
	bright_s = slider(pd, MARGIN + 30, TOP + LY + 250, w - 2 * MARGIN - 60, 1, 100);
	lv_obj_set_pos(warm_l, MARGIN, TOP + LY + 330);
	warm_s = slider(pd, MARGIN + 30, TOP + LY + 390, w - 2 * MARGIN - 60, 0, 100);
	button(pd, "Reset light presets", MARGIN, TOP + LY + 460, 440, BUTTON_H, lreset_clicked, NULL, NULL);
	lreset_l = lv_label_create(pd);
	if (small_f) lv_obj_set_style_text_font(lreset_l, small_f, 0);
	lv_obj_set_width(lreset_l, w - 2 * MARGIN - 440 - 24);
	lv_label_set_long_mode(lreset_l, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(lreset_l, "");
	lv_obj_set_pos(lreset_l, MARGIN + 440 + 24, TOP + LY + 470);
	lv_obj_t *dl = lv_label_create(pd);
	if (text_f) lv_obj_set_style_text_font(dl, text_f, 0);
	lv_label_set_text(dl, "Display mode for apps without their own");
	lv_obj_set_pos(dl, MARGIN, TOP + LY + 610);
	preset_m = lv_buttonmatrix_create(pd);
	style_matrix(preset_m);
	lv_obj_set_pos(preset_m, MARGIN, TOP + LY + 670);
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
	lv_obj_set_pos(dn, MARGIN, TOP + LY + 670 + BUTTON_H + 24);

	wifi_pages(scr, w, h);
	power_page(scr, w, h);
	time_pages(scr, w, h);

	/* Keys page: one row per soft key (button with its action) */
	napps = apps_load(apps, APPS_MAX);
	lv_obj_t *pk = pages[P_KEYS] = page(scr, w, h);
	lv_obj_move_background(pk);
	static const char *const key_names[NKEYS] = { "Key 1 (left)", "Key 2", "Key 3", "Key 4", "Key 5 (right)" };
	for (int k = 0; k < NKEYS; k++) {
		st_row(pk, 0, HEADER_H + k * ST_ROW_H, w, 0, key_names[k], key_row_clicked, (void *)(intptr_t)k,
		       &key_labels[k]);
		lv_obj_set_style_text_color(key_labels[k], lv_color_black(), 0);   /* the action: the row's value */
	}
	lv_obj_t *kn = lv_label_create(pk);
	if (small_f) lv_obj_set_style_text_font(kn, small_f, 0);
	lv_obj_set_width(kn, w - 2 * MARGIN);
	lv_label_set_long_mode(kn, LV_LABEL_LONG_MODE_WRAP);
	lv_label_set_text(kn, "The keys below the screen, left to right. KOReader actions work while a book or "
			      "the file browser is in front.");
	lv_obj_set_pos(kn, MARGIN, HEADER_H + NKEYS * ST_ROW_H + 24);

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
	/* B6_SETTINGS_OPEN=N: start on top entry N (0 = WiFi; tools/ui_shots.py) */
	const char *op = getenv("B6_SETTINGS_OPEN");
	if (op && *op >= '0' && atoi(op) < (int)(sizeof top / sizeof top[0]))
		lv_obj_send_event(top_b[atoi(op)], LV_EVENT_CLICKED, NULL);
	return b6lv_run(&ui);
}
