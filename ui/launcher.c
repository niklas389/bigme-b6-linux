/*
 * b6-launcher: einkd launcher (role launcher; the Home key brings it to the front). Design:
 * docs/ui-design.md. Top: the last book (KOReader plugin b6home writes /var/lib/b6/lastbook with
 * path=, title=, author=, percent= and the cover as lastbook.png; read again when the file changes);
 * a tap starts or focuses KOReader and leaves the book's path in /run/b6/koreader-open for the plugin.
 * Below: the apps of the app list (apps.h), 3 columns, icon + name. A tap focuses the app if
 * it runs (einkd LIST: an app client with the entry's client name), else starts its exec line
 * detached (/bin/sh -c, output appended to /var/log/b6-apps.log, env B6_LAUNCH_LOG). einkd LAUNCH
 * (a soft key set to app:NAME) does the same for the app with that name (case ignored).
 * Env: B6_APPS, B6_FONT_DIR, B6_LAUNCH_LOG, EINKD_SOCK, B6_LASTBOOK (default /var/lib/b6/lastbook),
 * B6_OPEN_REQUEST (default /run/b6/koreader-open).
 */
#include <signal.h>
#include <stdio.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "apps.h"
#include "b6lv.h"
#include "style.h"

#define COLS 3
#define CELL_H 270
#define CIRCLE 176
#define COVER_W 240
#define COVER_H 340
#define CARD_Y 40
#define GRID_Y (CARD_Y + COVER_H + 2 * 40)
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

/* ---- last book ---- */
static struct { char path[512], title[160], author[120]; int percent; } book;
static lv_obj_t *cover_i, *cover_none, *title_l, *author_l, *bar, *pct_l, *cont_l;
static struct timespec book_mtime = { -1, 0 };

static const char *lastbook_file(void)
{
	const char *p = getenv("B6_LASTBOOK");
	return p && *p ? p : "/var/lib/b6/lastbook";
}

static void book_load(void)
{
	struct stat st;
	if (stat(lastbook_file(), &st) < 0) st.st_mtim = (struct timespec){ 0, 0 };
	if (st.st_mtim.tv_sec == book_mtime.tv_sec && st.st_mtim.tv_nsec == book_mtime.tv_nsec) return;
	book_mtime = st.st_mtim;
	memset(&book, 0, sizeof book);
	FILE *f = fopen(lastbook_file(), "r");
	char line[600];
	while (f && fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *v = strchr(line, '=');
		if (!v) continue;
		*v++ = 0;
		if (!strcmp(line, "path")) snprintf(book.path, sizeof book.path, "%s", v);
		else if (!strcmp(line, "title")) snprintf(book.title, sizeof book.title, "%s", v);
		else if (!strcmp(line, "author")) snprintf(book.author, sizeof book.author, "%s", v);
		else if (!strcmp(line, "percent")) book.percent = atoi(v);
	}
	if (f) fclose(f);
	static char src[600];
	snprintf(src, sizeof src, "A:%s.png", lastbook_file());
	lv_image_header_t hd;
	int cover = book.path[0] && lastbook_file()[0] == '/' && lv_image_decoder_get_info(src, &hd) == LV_RESULT_OK;
	if (cover) { lv_image_set_src(cover_i, NULL); lv_image_set_src(cover_i, src); }  /* no image cache (LV_CACHE_DEF_SIZE 0) */
	lv_obj_set_hidden(cover_i, !cover);
	lv_obj_set_hidden(cover_none, cover);
	lv_obj_set_style_border_width(lv_obj_get_parent(cover_i), cover ? 0 : 2, 0);   /* frame: placeholder only */
	if (!book.path[0]) {
		st_set_text(title_l, "No book yet");
		st_set_text(author_l, "Books opened in KOReader appear here.");
		lv_obj_set_hidden(bar, 1);
		st_set_text(pct_l, "");
		st_set_text(cont_l, "Open KOReader");
		return;
	}
	const char *slash = strrchr(book.path, '/');
	st_set_text(title_l, book.title[0] ? book.title : slash ? slash + 1 : book.path);
	st_set_text(author_l, book.author);
	lv_obj_set_hidden(bar, 0);
	int pc = book.percent < 0 ? 0 : book.percent > 100 ? 100 : book.percent;
	lv_bar_set_value(bar, pc, LV_ANIM_OFF);
	char b[16];
	snprintf(b, sizeof b, "%d %%", pc);
	st_set_text(pct_l, b);
	st_set_text(cont_l, "Continue reading");
}

static void book_clicked(lv_event_t *e)
{
	(void)e;
	for (int i = 0; i < napps; i++) {
		if (strcmp(apps[i].client, "koreader")) continue;
		if (book.path[0]) {
			const char *r = getenv("B6_OPEN_REQUEST");
			r = r && *r ? r : "/run/b6/koreader-open";
			char dir[256];
			snprintf(dir, sizeof dir, "%s", r);
			char *sl = strrchr(dir, '/');
			if (sl && sl != dir) { *sl = 0; mkdir(dir, 0755); }
			FILE *f = fopen(r, "w");
			if (f) { fprintf(f, "%s\n", book.path); fclose(f); }
		}
		launch(&apps[i]);
		return;
	}
	status("KOReader is not in the app list");
}

static void book_card(lv_obj_t *scr, int w)
{
	lv_obj_t *c = lv_button_create(scr);
	lv_obj_remove_style_all(c);
	lv_obj_set_pos(c, 0, CARD_Y - 20);
	lv_obj_set_size(c, w, COVER_H + 40);
	st_invert_states(c, LV_PART_MAIN, 0);
	lv_obj_add_event_cb(c, book_clicked, LV_EVENT_CLICKED, NULL);
	lv_obj_t *frame = st_box(c, ST_MARGIN, 20, COVER_W, COVER_H);
	lv_obj_set_style_border_width(frame, 2, 0);
	lv_obj_set_style_border_color(frame, lv_color_black(), 0);
	lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(frame, lv_color_white(), 0);
	cover_i = lv_image_create(frame);
	lv_obj_set_size(cover_i, COVER_W, COVER_H);
	lv_image_set_inner_align(cover_i, LV_IMAGE_ALIGN_CONTAIN);
	lv_obj_center(cover_i);
	cover_none = st_icon(frame, TI_BOOK, 120);
	lv_obj_center(cover_none);
	int tx = ST_MARGIN + COVER_W + 40, tw = w - tx - ST_MARGIN;
	title_l = st_label(c, ST_BOLD, 44, "");
	lv_obj_set_width(title_l, tw);
	lv_obj_set_height(title_l, 2 * 60);
	lv_label_set_long_mode(title_l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_pos(title_l, tx, 20);
	author_l = st_label(c, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_set_style_text_color(author_l, ST_GRAY, 0);
	lv_obj_set_width(author_l, tw);
	lv_label_set_long_mode(author_l, LV_LABEL_LONG_MODE_WRAP);
	lv_obj_set_pos(author_l, tx, 20 + 130);
	bar = lv_bar_create(c);
	lv_obj_remove_style_all(bar);
	lv_obj_set_pos(bar, tx, 20 + 230);
	lv_obj_set_size(bar, tw - 120, 14);
	lv_obj_set_style_border_width(bar, 2, LV_PART_MAIN);
	lv_obj_set_style_border_color(bar, lv_color_black(), LV_PART_MAIN);
	lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
	lv_obj_set_style_bg_color(bar, lv_color_black(), LV_PART_INDICATOR);
	lv_bar_set_range(bar, 0, 100);
	pct_l = st_label(c, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_set_width(pct_l, 104);
	lv_obj_set_style_text_align(pct_l, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_set_pos(pct_l, tx + tw - 104, 20 + 210);
	cont_l = st_label(c, ST_BOLD, ST_BUTTON_PX, "");
	lv_obj_set_pos(cont_l, tx, 20 + COVER_H - 50);
	lv_obj_t *ch = st_icon(c, TI_CHEVRON_RIGHT, 48);
	lv_obj_align_to(ch, cont_l, LV_ALIGN_OUT_RIGHT_MID, 8, 0);
	lv_obj_set_pos(ch, tx + tw - 40, 20 + COVER_H - 56);
	lv_obj_t *kids[] = { title_l, author_l, pct_l, cont_l, ch, cover_none };
	for (unsigned k = 0; k < sizeof kids / sizeof kids[0]; k++)
		lv_obj_set_style_text_color(kids[k], lv_color_white(), LV_STATE_PRESSED);
	st_hline(scr, ST_MARGIN, GRID_Y - 40, w - 2 * ST_MARGIN, 1);
}

/* app cell: icon in a circle (white; black while pressed, as PocketBook), name below */
static void app_cell(lv_obj_t *scr, struct app *a, int x, int y, int cw)
{
	lv_obj_t *t = lv_button_create(scr);
	lv_obj_remove_style_all(t);
	lv_obj_set_pos(t, x, y);
	lv_obj_set_size(t, cw, CELL_H);
	lv_obj_add_event_cb(t, clicked, LV_EVENT_CLICKED, a);
	lv_obj_t *circle = st_box(t, (cw - CIRCLE) / 2, 0, CIRCLE, CIRCLE);
	lv_obj_set_event_bubble(circle, true);
	lv_obj_set_clickable(circle, false);
	lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, 0);
	lv_obj_set_style_bg_color(circle, lv_color_white(), 0);
	lv_obj_t *ic = st_icon(circle, a->icon ? a->icon : TI_SETTINGS, 112);
	lv_obj_center(ic);
	/* pressed: the cell's state reaches the circle and the icon through style selectors on the cell */
	lv_obj_set_style_bg_color(circle, lv_color_black(), LV_STATE_PRESSED);
	lv_obj_set_style_text_color(ic, lv_color_white(), LV_STATE_PRESSED);
	lv_obj_t *l = st_label(t, ST_TEXT, ST_BUTTON_PX, a->name);
	lv_obj_set_width(l, cw);
	lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
	lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_pos(l, 0, CIRCLE + 14);
	lv_obj_set_user_data(t, circle);
}

/* LVGL does not pass PRESSED to children: mirror it onto the circle and its icon */
static void cell_state(lv_event_t *e)
{
	lv_obj_t *t = lv_event_get_target_obj(e);
	lv_obj_t *circle = lv_obj_get_user_data(t);
	if (!circle) return;
	int down = lv_event_get_code(e) == LV_EVENT_PRESSED;
	lv_obj_t *ic = lv_obj_get_child(circle, 0);
	if (down) { lv_obj_add_state(circle, LV_STATE_PRESSED); lv_obj_add_state(ic, LV_STATE_PRESSED); }
	else { lv_obj_remove_state(circle, LV_STATE_PRESSED); lv_obj_remove_state(ic, LV_STATE_PRESSED); }
}

static void on_msg(struct b6lv *u, const union einkd_msg *m)
{
	(void)u;
	if (m->h.type == EINKD_HIDDEN) status("");      /* the app came up (or Home elsewhere) */
	if (m->h.type == EINKD_VISIBLE || m->h.type == EINKD_FOCUS) book_load();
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

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	int w = ui.c.w, cw = (w - 2 * ST_MARGIN) / COLS;
	book_card(scr, w);
	for (int i = 0; i < napps; i++) {
		app_cell(scr, &apps[i], ST_MARGIN + (i % COLS) * cw, GRID_Y + (i / COLS) * (CELL_H + 30), cw);
		lv_obj_t *t = lv_obj_get_child(scr, -1);
		lv_obj_add_event_cb(t, cell_state, LV_EVENT_PRESSED, NULL);
		lv_obj_add_event_cb(t, cell_state, LV_EVENT_RELEASED, NULL);
		lv_obj_add_event_cb(t, cell_state, LV_EVENT_PRESS_LOST, NULL);
	}
	book_load();
	status_l = st_label(scr, ST_TEXT, ST_SMALL_PX, "");
	lv_obj_align(status_l, LV_ALIGN_BOTTOM_MID, 0, -ST_MARGIN - 12);   /* room to the bottom edge */
	if (!napps) {
		char b[300];
		snprintf(b, sizeof b, "No apps in %s", apps_dir());
		status(b);
	}
	return b6lv_run(&ui);
}
