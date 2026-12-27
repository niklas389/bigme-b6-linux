/*
 * einkctl: command-line client for einkd (protocol: einkd_proto.h).
 *
 *   einkctl profile [default|magazine|comic|video]    default for apps without their own profile
 *                                (stored by einkd); without an argument print it
 *   einkctl app-profile default|magazine|comic|video  profile of the focused app (stored per app)
 *   einkctl overlay open|close|power   the overlay over the focused app (power: on the power menu
 *                                page; b6keys runs it when the power key is held 1.5 s)
 *   einkctl app-policy [key=value ...]
 *                                focused app's display policy: without arguments print it, else change
 *                                its Custom values (selects Custom) or preset=NAME (docs/eink-center.md)
 *   einkctl keys [N=ACTION ...]  soft key actions (1..5, left to right): print, or set and store
 *   einkctl launch NAME          start or focus the app NAME (launcher; closes the overlay)
 *   einkctl idle [MINUTES]       auto sleep after MINUTES without input (0 = off); no argument: query
 *   einkctl rotate [ROT]         system rotation: 0 portrait, 1 landscape (device turned clockwise, soft
 *                                keys left), 2 upside down, 3 landscape (counter-clockwise, keys right);
 *                                names portrait|left|upside-down|right; no argument: query
 *   einkctl sleep-mode [MODE]    how the sleep screen is drawn: gc16 (one full refresh in 16 greys), hd, regal
 *                                (flash, then a pass in that mode), app (as the app sends it); stored; no
 *                                argument: query
 *   einkctl keyboard [us|de]     key layout of external keyboards; stored; no argument: query
 *   einkctl clean                full GC16 update of the screen
 *   einkctl sleep                let the focused app draw its sleep screen, wait until the panel is
 *                                done; einkd then sends nothing to the panel until "resume"
 *   einkctl resume
 *   einkctl list                 clients and their surfaces
 *   einkctl home                 launcher to the front (as the Home key)
 *   einkctl focus ID             app with this surface id (see list) to the front
 *   einkctl show [-F] [-m refresh] [-t secs] VALUE|FILE.pgm [x y]
 *                                test app: fill its surface with a gray value (0 black .. 255 white)
 *                                or draw a binary PGM (P5, maxval 255) at x,y; stays until killed or
 *                                for secs seconds. -F full screen. refresh: auto full partial ui fast a2
 * Exit status: 0 ok, 1 einkd refused or failed, 2 usage.
 */
#include <signal.h>
#include <stdio.h>

#include "einkd.h"
#include "einkd_client.h"

static int ctl_full(int op, int arg, const char *text, int print, int timeout_ms)
{
	struct einkd_conn c;
	if (einkd_connect(&c, EINKD_ROLE_CONTROL, 0, "einkctl") < 0) {
		perror("einkctl: connect to einkd (is it running?)");
		return 1;
	}
	struct einkd_ctl_reply r;
	memset(&r, 0, sizeof r);
	int st = einkd_ctl_text(&c, op, arg, text, &r, timeout_ms);
	einkd_close(&c);
	if (st < 0) { perror("einkctl: einkd"); return 1; }
	r.text[sizeof r.text - 1] = 0;
	if (st) { fprintf(stderr, "einkctl: %s (%s)\n", r.text[0] ? r.text : "failed", strerror(st)); return 1; }
	if (print && r.text[0]) {
		fputs(r.text, stdout);
		if (r.text[strlen(r.text) - 1] != '\n') fputc('\n', stdout);
	}
	return 0;
}

static int ctl(int op, int arg, int print, int timeout_ms) { return ctl_full(op, arg, NULL, print, timeout_ms); }

/* text "" = no text (report) */
static int ctl_text(int op, const char *text, int timeout_ms) { return ctl_full(op, 0, *text ? text : NULL, 1, timeout_ms); }

/* Read one PGM header token, skipping whitespace and comments. */
static long pgm_num(FILE *f)
{
	int ch;
	for (;;) {
		ch = fgetc(f);
		if (ch == '#') { while ((ch = fgetc(f)) != '\n' && ch != EOF) ; continue; }
		if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') continue;
		break;
	}
	long v = 0;
	if (ch < '0' || ch > '9') return -1;
	while (ch >= '0' && ch <= '9') { v = v * 10 + (ch - '0'); ch = fgetc(f); }
	return v;          /* the single whitespace after maxval is consumed here */
}

static int pgm(struct einkd_conn *c, const char *path, int x, int y)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); return -1; }
	char magic[2];
	long pw, ph, maxv;
	if (fread(magic, 1, 2, f) != 2 || magic[0] != 'P' || magic[1] != '5' ||
	    (pw = pgm_num(f)) <= 0 || (ph = pgm_num(f)) <= 0 || (maxv = pgm_num(f)) != 255) {
		fprintf(stderr, "%s: need binary PGM (P5) with maxval 255\n", path);
		fclose(f);
		return -1;
	}
	uint8_t *row = malloc((size_t)pw);
	if (!row) { fclose(f); return -1; }
	for (long r = 0; r < ph; r++) {
		if (fread(row, 1, (size_t)pw, f) != (size_t)pw) { fprintf(stderr, "%s: short read\n", path); break; }
		if (y + r >= c->h) continue;
		long n = pw;
		if (x + n > c->w) n = c->w - x;
		if (n > 0) memcpy(c->mem + (size_t)(y + r) * c->stride + x, row, (size_t)n);
	}
	free(row);
	fclose(f);
	return 0;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static int show(int argc, char **argv)
{
	int fullscreen = 0, refresh = EINKD_RF_FULL, secs = -1, o;
	optind = 1;
	while ((o = getopt(argc, argv, "Fm:t:")) != -1) {
		switch (o) {
		case 'F': fullscreen = 1; break;
		case 'm': refresh = einkd_lookup(einkd_refresh_names, EINKD_RF_N, optarg); break;
		case 't': secs = atoi(optarg); break;
		default: return 2;
		}
	}
	int n = argc - optind;
	char **a = argv + optind;
	if (refresh < 0 || (n != 1 && n != 3)) return 2;
	int x = n == 3 ? atoi(a[1]) : 0, y = n == 3 ? atoi(a[2]) : 0;
	char *e;
	long value = strtol(a[0], &e, 0);
	int is_fill = !*e;
	if ((is_fill && (value < 0 || value > 255)) || x < 0 || y < 0) return 2;

	struct einkd_conn c;
	if (einkd_connect(&c, EINKD_ROLE_APP, fullscreen ? EINKD_FL_FULLSCREEN : 0, "einkctl show") < 0) {
		perror("einkctl: connect to einkd (is it running?)");
		return 1;
	}
	memset(c.mem, is_fill ? (int)value : 0xff, c.len);
	if (!is_fill && pgm(&c, a[0], x, y) < 0) { einkd_close(&c); return 1; }
	einkd_damage(&c, 0, 0, 0, 0, refresh);
	printf("surface %u %dx%d+%d+%d\n", c.surface, c.w, c.h, c.x, c.y);
	fflush(stdout);
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	for (int waited = 0; !stop && (secs < 0 || waited < secs * 10); waited++) {
		struct pollfd p = { c.fd, POLLIN, 0 };
		if (poll(&p, 1, 100) > 0) {
			union einkd_msg m;
			int t = einkd_recv(&c, &m);
			if (t <= 0) { fprintf(stderr, "einkctl: einkd closed the connection\n"); break; }
			if (t == EINKD_VISIBLE || t == EINKD_HIDDEN) {
				printf("%s\n", t == EINKD_VISIBLE ? "visible" : "hidden");
				fflush(stdout);
			}
		}
	}
	einkd_close(&c);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) goto usage;
	const char *cmd = argv[1];
	if (!strcmp(cmd, "profile") && argc == 2) return ctl(EINKD_CTL_PROFILE, EINKD_PROFILE_BACK, 1, 2000);
	if (!strcmp(cmd, "profile") && argc == 3) {
		int p = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, argv[2]);
		if (p < 0) goto usage;
		return ctl(EINKD_CTL_PROFILE, p, 0, 2000);
	}
	if (!strcmp(cmd, "app-profile") && argc == 3) {
		int p = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, argv[2]);
		if (p < 0) goto usage;
		return ctl(EINKD_CTL_APP_PROFILE, p, 0, 2000);
	}
	if (!strcmp(cmd, "app-policy")) {
		char text[EINKD_CTL_TEXT_MAX] = "";
		size_t o = 0;
		for (int k = 2; k < argc; k++) {
			int w = snprintf(text + o, sizeof text - o, "%s%s", k > 2 ? " " : "", argv[k]);
			if (w < 0 || (size_t)w >= sizeof text - o) goto usage;
			o += (size_t)w;
		}
		return ctl_text(EINKD_CTL_APP_POLICY, text, 2000);
	}
	if (!strcmp(cmd, "idle") && argc <= 3) {
		long m = EINKD_PROFILE_BACK;
		if (argc == 3) {
			char *e;
			m = strtol(argv[2], &e, 10);
			if (*e || m < 0 || m > 1440) goto usage;
		}
		return ctl(EINKD_CTL_IDLE, (int)m, 1, 2000);
	}
	if (!strcmp(cmd, "sleep-mode") && argc <= 3) {
		static const char *const names[4] = { "app", "gc16", "hd", "regal" };
		int m = EINKD_PROFILE_BACK;
		if (argc == 3) {
			m = -1;
			for (int k = 0; k < 4; k++)
				if (!strcmp(argv[2], names[k])) m = k;
			if (m < 0) goto usage;
		}
		return ctl(EINKD_CTL_SLEEP_MODE, m, 1, 2000);
	}
	if (!strcmp(cmd, "keyboard") && argc <= 3)
		return ctl_text(EINKD_CTL_KEYBOARD, argc == 3 ? argv[2] : "", 2000);
	if (argc == 3 && !strcmp(cmd, "sleep") && !strcmp(argv[2], "clock"))   /* with the clock on the sleep screen */
		return ctl(EINKD_CTL_SLEEP, 1, 0, 6000);
	if (argc == 3 && !strcmp(cmd, "sleep-clock") && !strcmp(argv[2], "off"))
		return ctl(EINKD_CTL_SLEEP_CLOCK, 0, 0, 6000);
	if (!strcmp(cmd, "sleep-screen")) {            /* options as words; none = query */
		char text[96] = "";
		for (int k = 2; k < argc; k++) {
			if (strlen(text) + strlen(argv[k]) + 2 > sizeof text) goto usage;
			if (*text) strcat(text, " ");
			strcat(text, argv[k]);
		}
		return ctl_full(EINKD_CTL_SLEEP_SCREEN, 0, *text ? text : NULL, 1, 2000);
	}
	if (!strcmp(cmd, "rotate") && argc <= 3) {
		static const char *const names[4] = { "portrait", "left", "upside-down", "right" };
		long r = EINKD_PROFILE_BACK;
		if (argc == 3) {
			char *e;
			r = strtol(argv[2], &e, 10);
			if (*e || e == argv[2]) {
				r = -1;
				for (int k = 0; k < 4; k++)
					if (!strcmp(argv[2], names[k])) r = k;
			}
			if (r < 0 || r > 3) goto usage;
		}
		return ctl(EINKD_CTL_ROTATE, (int)r, 1, 2000);
	}
	if (!strcmp(cmd, "launch") && argc == 3) return ctl_text(EINKD_CTL_LAUNCH, argv[2], 2000);
	if (!strcmp(cmd, "keys")) {
		char text[EINKD_CTL_TEXT_MAX] = "";
		size_t o = 0;
		for (int k = 2; k < argc; k++) {
			int w = snprintf(text + o, sizeof text - o, "%s\n", argv[k]);
			if (w < 0 || (size_t)w >= sizeof text - o) goto usage;
			o += (size_t)w;
		}
		return ctl_text(EINKD_CTL_KEYS, text, 2000);
	}
	if (!strcmp(cmd, "overlay") && argc == 3 && (!strcmp(argv[2], "open") || !strcmp(argv[2], "close") ||
						      !strcmp(argv[2], "power")))
		return ctl(EINKD_CTL_OVERLAY, !strcmp(argv[2], "open") ? 1 : !strcmp(argv[2], "power") ? 2 : 0, 0, 2000);
	if (!strcmp(cmd, "focus") && argc == 3) {
		char *e;
		long id = strtol(argv[2], &e, 10);
		if (*e || id <= 0 || id > 65535) goto usage;
		return ctl(EINKD_CTL_FOCUS, (int)id, 0, 2000);
	}
	if (argc == 2) {
		if (!strcmp(cmd, "clean")) return ctl(EINKD_CTL_CLEAN, 0, 0, 2000);
		if (!strcmp(cmd, "sleep")) return ctl(EINKD_CTL_SLEEP, 0, 0, 6000);
		if (!strcmp(cmd, "sleep-clock")) return ctl(EINKD_CTL_SLEEP_CLOCK, 1, 0, 6000);
		if (!strcmp(cmd, "resume")) return ctl(EINKD_CTL_RESUME, 0, 1, 2000);   /* prints "redraw" or nothing */
		if (!strcmp(cmd, "list")) return ctl(EINKD_CTL_LIST, 0, 1, 2000);
		if (!strcmp(cmd, "home")) return ctl(EINKD_CTL_HOME, 0, 0, 2000);
	}
	if (!strcmp(cmd, "show")) {
		int r = show(argc - 1, argv + 1);
		if (r != 2) return r;
	}
usage:
	fprintf(stderr,
		"usage: einkctl profile|app-profile default|magazine|comic|video\n"
		"       einkctl overlay open|close|power\n"
		"       einkctl app-policy [preset=NAME] [key=value ...]\n"
		"       einkctl keys [N=ACTION ...]   (none menu home back overlay refresh sleep light next\n"
		"                                    prev app:NAME ko:ACTION)\n"
		"       einkctl launch NAME\n"
		"       einkctl idle [MINUTES]   (auto sleep; 0 = off)\n"
		"       einkctl rotate [0|1|2|3|portrait|left|upside-down|right]\n"
		"       einkctl keyboard [us|de]   (layout of external keyboards)\n"
		"       einkctl sleep-mode [gc16|hd|regal|app]   (how the sleep screen is drawn)\n"
		"       einkctl sleep-screen [screen=dim|keep] [blur=0..4] [wake=app|page] [clock=off|charging|always]\n"
		"                            [cover=keep|frost] [digits=fine|dots]\n"
		"       einkctl sleep clock | sleep-clock [off]   (clock on the sleep screen: b6-suspend)\n"
		"       einkctl clean | sleep | resume | list | home\n"
		"       einkctl focus ID\n"
		"       einkctl show [-F] [-m refresh] [-t secs] VALUE|FILE.pgm [x y]\n"
		"refresh: auto full partial ui fast a2\n");
	return 2;
}
