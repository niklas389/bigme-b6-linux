/* b6lv: LVGL on an einkd surface. API and usage: b6lv.h */
#include <signal.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include "b6lv.h"

#include <linux/input.h>
#include <stdio.h>
#include <time.h>

long long b6lv_now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int debug;

static uint32_t tick(void) { return (uint32_t)b6lv_now_ms(); }

const char *b6lv_utf8(uint32_t cp, char *b)
{
	if (cp < 0x80) { b[0] = (char)cp; b[1] = 0; }
	else if (cp < 0x800) { b[0] = (char)(0xc0 | cp >> 6); b[1] = (char)(0x80 | (cp & 0x3f)); b[2] = 0; }
	else if (cp < 0x10000) {
		b[0] = (char)(0xe0 | cp >> 12); b[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
		b[2] = (char)(0x80 | (cp & 0x3f)); b[3] = 0;
	} else {
		b[0] = (char)(0xf0 | cp >> 18); b[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
		b[2] = (char)(0x80 | ((cp >> 6) & 0x3f)); b[3] = (char)(0x80 | (cp & 0x3f)); b[4] = 0;
	}
	return b;
}

/* Font files, loaded once */
static struct { char path[256]; void *data; size_t size; } files[8];

lv_font_t *b6lv_font(const char *file, int px)
{
	const char *dir = getenv("B6_FONT_DIR");
	char path[256];
	snprintf(path, sizeof path, "%s/%s", dir && *dir ? dir : "/usr/share/fonts", file);
	size_t i;
	for (i = 0; i < sizeof files / sizeof files[0] && files[i].data; i++)
		if (!strcmp(files[i].path, path)) break;
	if (i == sizeof files / sizeof files[0]) return NULL;
	if (!files[i].data) {
		FILE *f = fopen(path, "rb");
		if (!f) { fprintf(stderr, "b6lv: font %s: %s\n", path, strerror(errno)); return NULL; }
		fseek(f, 0, SEEK_END);
		long n = ftell(f);
		fseek(f, 0, SEEK_SET);
		void *d = n > 0 ? malloc((size_t)n) : NULL;
		if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); fclose(f); return NULL; }
		fclose(f);
		snprintf(files[i].path, sizeof files[i].path, "%s", path);
		files[i].data = d;
		files[i].size = (size_t)n;
	}
	return lv_tiny_ttf_create_data(files[i].data, files[i].size, px);
}

int b6lv_ctl_text(int op, int arg, const char *text, struct einkd_ctl_reply *reply)
{
	struct einkd_conn c;
	if (einkd_connect(&c, EINKD_ROLE_CONTROL, 0, "b6lv") < 0) return -1;
	int r = einkd_ctl_text(&c, op, arg, text, reply, 3000);
	einkd_close(&c);
	return r;
}

int b6lv_ctl(int op, int arg, struct einkd_ctl_reply *reply) { return b6lv_ctl_text(op, arg, NULL, reply); }

int b6lv_spawn(const char *cmd)
{
	pid_t p = fork();
	if (p < 0) return -1;
	if (p == 0) {
		setsid();
		if (fork() != 0) _exit(0);
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); }
		for (int fd = 3; fd < 1024; fd++) close(fd);
		signal(SIGPIPE, SIG_DFL);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	waitpid(p, NULL, 0);
	return 0;
}

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
	(void)px;
	struct b6lv *ui = lv_display_get_user_data(d);
	if (debug) fprintf(stderr, "b6lv: flush %d,%d %dx%d\n", (int)a->x1, (int)a->y1,
			   (int)(a->x2 - a->x1 + 1), (int)(a->y2 - a->y1 + 1));
	einkd_damage(&ui->c, a->x1, a->y1, a->x2 - a->x1 + 1, a->y2 - a->y1 + 1,
		     ui->refresh_once ? ui->refresh_once : ui->refresh);
	ui->flushed = 1;
	lv_display_flush_ready(d);
}

static void touch_read(lv_indev_t *in, lv_indev_data_t *data)
{
	struct b6lv *ui = lv_indev_get_user_data(in);
	data->point.x = ui->tx;
	data->point.y = ui->ty;
	data->state = ui->pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

int b6lv_init(struct b6lv *ui, int role, uint32_t flags, const char *name)
{
	memset(ui, 0, sizeof *ui);
	debug = getenv("B6LV_DEBUG") != NULL;
	ui->refresh = EINKD_RF_UI;
	if (einkd_connect(&ui->c, role, flags, name) < 0) {
		fprintf(stderr, "%s: einkd (%s): %s\n", name, einkd_sock_path(), strerror(errno));
		return -1;
	}
	lv_init();
	lv_tick_set_cb(tick);
	ui->disp = lv_display_create(ui->c.w, ui->c.h);
	lv_display_set_color_format(ui->disp, LV_COLOR_FORMAT_L8);
	lv_display_set_buffers(ui->disp, ui->c.mem, NULL, (uint32_t)ui->c.len, LV_DISPLAY_RENDER_MODE_DIRECT);
	lv_display_set_flush_cb(ui->disp, flush);
	lv_display_set_user_data(ui->disp, ui);
	/* no periodic refresh timer: b6lv_run renders after events and timers (no idle wake-ups) */
	lv_display_delete_refr_timer(ui->disp);
	ui->touch = lv_indev_create();
	lv_indev_set_type(ui->touch, LV_INDEV_TYPE_POINTER);
	lv_indev_set_read_cb(ui->touch, touch_read);
	lv_indev_set_user_data(ui->touch, ui);
	lv_indev_set_mode(ui->touch, LV_INDEV_MODE_EVENT);       /* read when INPUT arrives, no polling */
	lv_obj_set_style_bg_color(lv_screen_active(), lv_color_white(), 0);
	lv_obj_set_style_text_color(lv_screen_active(), lv_color_black(), 0);   /* theme default is gray */
	return 0;
}

static void on_input(struct b6lv *ui, const struct einkd_input *in)
{
	static int slot;
	for (unsigned k = 0; k < in->count && k < EINKD_INPUT_MAX; k++) {
		const struct einkd_event *e = &in->ev[k];
		if (e->type == EV_ABS && e->code == ABS_MT_SLOT) slot = e->value;
		else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_X && slot == 0) ui->tx = e->value;
		else if (e->type == EV_ABS && e->code == ABS_MT_POSITION_Y && slot == 0) ui->ty = e->value;
		else if (e->type == EV_KEY && e->code == BTN_TOUCH) { ui->pressed = e->value != 0; slot = 0; }
		else if (e->type == EV_KEY && ui->on_key) ui->on_key(ui, e->code, e->value);
		else if (e->type == EV_SYN && e->code == SYN_REPORT) lv_indev_read(ui->touch);  /* every frame */
	}
}

int b6lv_run(struct b6lv *ui)
{
	int fl = fcntl(ui->c.fd, F_GETFL);
	fcntl(ui->c.fd, F_SETFL, fl | O_NONBLOCK);
	lv_display_refr_timer(NULL);   /* our only display; refresh timer deleted */
	for (;;) {
		uint32_t next = lv_timer_handler();
		ui->flushed = 0;
		lv_display_refr_timer(NULL);   /* our only display; refresh timer deleted */
		if (ui->flushed) ui->refresh_once = 0;   /* that render used it */
		struct pollfd p = { ui->c.fd, POLLIN, 0 };
		int r = poll(&p, 1, next == LV_NO_TIMER_READY ? -1 : (int)next);
		if (r < 0 && errno != EINTR) return 1;
		if (r <= 0) continue;
		for (;;) {
			union einkd_msg m;
			int t = einkd_recv(&ui->c, &m);
			if (t == 0) return 0;                            /* einkd gone */
			if (t < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) break; return 1; }
			if (debug) fprintf(stderr, "b6lv: message 0x%x\n", t);
			if (ui->on_msg) ui->on_msg(ui, &m);
			if (t == EINKD_INPUT) on_input(ui, &m.input);
			else if (t == EINKD_VISIBLE) ui->visible = 1;
			else if (t == EINKD_HIDDEN) ui->visible = 0;
			else if (t == EINKD_PREPARE_SLEEP) einkd_sleep_ready(&ui->c, m.sleep.serial);
		}
	}
}
