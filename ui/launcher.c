/*
 * b6-launcher: einkd launcher (role launcher; the Home key brings it to the front).
 * A grid of large tiles, 2 columns, one per app of the app list (apps.h). A tap focuses the app if
 * it runs (einkd LIST: an app client with the entry's client name), else starts its exec line
 * detached (/bin/sh -c, output appended to /var/log/b6-apps.log, env B6_LAUNCH_LOG). einkd LAUNCH
 * (a soft key set to app:NAME) does the same for the app with that name (case ignored).
 * Env: B6_APPS, B6_FONT_DIR, B6_LAUNCH_LOG, EINKD_SOCK.
 */
#include <signal.h>
#include <stdio.h>
#include <strings.h>
#include <sys/wait.h>

#include "apps.h"
#include "b6lv.h"

#define COLS 2
#define MARGIN 40
#define TILE_H 340
#define STATUS_MS 20000

static struct b6lv ui;
static struct app apps[APPS_MAX];
static int napps;
static lv_obj_t *status_l;
static lv_timer_t *status_t;

static void status(const char *text)
{
	if (strcmp(lv_label_get_text(status_l), text)) lv_label_set_text(status_l, text);
	if (status_t) { lv_timer_delete(status_t); status_t = NULL; }
}

static void status_clear(lv_timer_t *t)
{
	(void)t;
	status_t = NULL;
	status("");
}

/* einkd surface id of the running app with this client name, 0 if none */
static unsigned running(const char *client)
{
	struct einkd_ctl_reply r;
	if (!client[0] || b6lv_ctl(EINKD_CTL_LIST, 0, &r) != 0) return 0;
	size_t n = strlen(client);
	for (char *l = r.text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		unsigned i;
		int off = 0;
		/* "<id> app <name> <w>x<h>+<x>+<y> ..." (the name may contain spaces) */
		if (sscanf(l, "%u app %n", &i, &off) == 1 && off && !strncmp(l + off, client, n) &&
		    l[off + n] == ' ' && l[off + n + 1] >= '0' && l[off + n + 1] <= '9')
			return i;
	}
	return 0;
}

static int spawn(const char *cmd)
{
	pid_t p = fork();
	if (p < 0) return -1;
	if (p == 0) {                        /* child: new session, second fork, so no zombie stays */
		setsid();
		if (fork() != 0) _exit(0);
		const char *log = getenv("B6_LAUNCH_LOG");
		int in = open("/dev/null", O_RDONLY);
		int out = open(log && *log ? log : "/var/log/b6-apps.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (in >= 0) dup2(in, 0);
		if (out >= 0) { dup2(out, 1); dup2(out, 2); }
		for (int fd = 3; fd < 256; fd++) close(fd);
		signal(SIGPIPE, SIG_DFL);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	int st;
	waitpid(p, &st, 0);
	return 0;
}

/* Start the app, or bring it to the front if it runs (tile tap, einkd LAUNCH from a soft key). */
static void launch(struct app *a)
{
	char b[96];
	unsigned id = running(a->client);
	if (id) {
		if (b6lv_ctl(EINKD_CTL_FOCUS, (int)id, NULL) != 0) {
			snprintf(b, sizeof b, "%.47s: focus failed", a->name);
			status(b);
		}
		return;
	}
	if (!a->exec[0] || spawn(a->exec) < 0) {
		snprintf(b, sizeof b, "%.47s: cannot start", a->name);
		status(b);
		return;
	}
	snprintf(b, sizeof b, "Starting %.47s …", a->name);
	status(b);
	status_t = lv_timer_create(status_clear, STATUS_MS, NULL);
	lv_timer_set_repeat_count(status_t, 1);
}

static void clicked(lv_event_t *e) { launch(lv_event_get_user_data(e)); }

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_HIDDEN) status("");      /* the app came up (or Home elsewhere) */
	if (m->h.type == EINKD_LAUNCH && m->h.len >= sizeof m->launch) {
		char name[sizeof m->launch.app + 1];
		memcpy(name, m->launch.app, sizeof m->launch.app);
		name[sizeof m->launch.app] = 0;
		for (int i = 0; i < napps; i++)
			if (!strcasecmp(apps[i].name, name)) { launch(&apps[i]); return; }
		fprintf(stderr, "launcher: no app \"%s\"\n", name);
	}
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	if (b6lv_init(&ui, EINKD_ROLE_LAUNCHER, 0, "launcher") < 0) return 1;
	ui.refresh = EINKD_RF_FAST;                     /* tile press feedback; focus changes are GC16 */
	ui.on_msg = on_msg;
	napps = apps_load(apps, APPS_MAX);
	lv_font_t *name_f = b6lv_font(B6LV_FONT_TEXT, 44);
	lv_font_t *icon_f = b6lv_font(B6LV_FONT_ICONS, 140);
	lv_font_t *small_f = b6lv_font(B6LV_FONT_TEXT, 32);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	int tile_w = (ui.c.w - (COLS + 1) * MARGIN) / COLS;
	for (int i = 0; i < napps; i++) {
		lv_obj_t *t = lv_button_create(scr);
		lv_obj_remove_style_all(t);
		lv_obj_set_size(t, tile_w, TILE_H);
		lv_obj_set_pos(t, MARGIN + (i % COLS) * (tile_w + MARGIN), MARGIN + (i / COLS) * (TILE_H + MARGIN));
		lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
		lv_obj_set_style_bg_color(t, lv_color_white(), 0);
		lv_obj_set_style_bg_color(t, lv_color_black(), LV_STATE_PRESSED);
		lv_obj_set_style_text_color(t, lv_color_black(), 0);
		lv_obj_set_style_text_color(t, lv_color_white(), LV_STATE_PRESSED);
		lv_obj_set_style_border_width(t, 4, 0);
		lv_obj_set_style_border_color(t, lv_color_black(), 0);
		lv_obj_set_style_radius(t, 24, 0);
		lv_obj_set_flex_flow(t, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(t, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_row(t, 24, 0);
		lv_obj_add_event_cb(t, clicked, LV_EVENT_CLICKED, &apps[i]);
		if (apps[i].icon && icon_f) {
			char b[5];
			lv_obj_t *ic = lv_label_create(t);
			lv_obj_set_style_text_font(ic, icon_f, 0);
			lv_label_set_text(ic, b6lv_utf8(apps[i].icon, b));
		}
		lv_obj_t *l = lv_label_create(t);
		if (name_f) lv_obj_set_style_text_font(l, name_f, 0);
		lv_label_set_text(l, apps[i].name);
	}
	status_l = lv_label_create(scr);
	if (small_f) lv_obj_set_style_text_font(status_l, small_f, 0);
	lv_obj_set_style_text_color(status_l, lv_color_black(), 0);
	lv_obj_align(status_l, LV_ALIGN_BOTTOM_MID, 0, -MARGIN - 12);   /* room to the bottom edge */
	lv_label_set_text(status_l, "");
	if (!napps) {
		char b[300];
		snprintf(b, sizeof b, "No apps in %s", apps_dir());
		status(b);
	}
	return b6lv_run(&ui);
}
