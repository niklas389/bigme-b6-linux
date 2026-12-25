/*
 * b6light: frontlight (TI LM3630A, cold and warm LED channels) through the stock kernel driver's
 * misc device /dev/lm3630a. Interface taken from Bigme's libXrzebook_jni.so (system/lib64,
 * docs/hardware.md): open O_WRONLY, ioctl(fd, cmd, &int), no read-back ioctl.
 *   0x7901 cold brightness, 0x7902 warm brightness, 0x7905 screen state
 * Bigme's settings app uses values 0..~190 (0 = off); the LM3630A brightness register is 8 bits.
 * The last values set are kept in /run/b6light, since the driver cannot be queried.
 *
 * Mainline kernel (E3b+): no /dev/lm3630a; the upstream lm3630a_bl driver exposes the channels as backlight
 * devices /sys/class/backlight/frontlight-cold and -warm (0..255, value = LM3630A brightness register,
 * mainline/dts). When those exist, set() writes their "brightness" files instead of the ioctl. Same value
 * scale assumed as the stock ioctl (both 8-bit brightness register; stock mapping: guess, docs/hardware.md).
 * Env B6LIGHT_SYSFS: other backlight class directory (self-test).
 *
 * Fade (the owner 2026-12-08: Bigme fades between levels): a change steps linearly from the current levels
 * (/run/b6light) to the new ones, one step per FADE_STEP_MS, at most FADE_STEPS steps (~0.2 s for a large
 * change; small slider steps are short). No fade when the current levels are unknown (first set after boot),
 * with -n (dry run) or with -i (immediate). Env B6LIGHT_TRACE: print each step to stderr (self-test).
 *
 * Usage: b6light [-d dev] [-n] [-t] cold N | warm N | set C W | off | toggle | status | restore |
 *               preset NAME | preset reset | presets
 *   set     both channels at once (Settings app, overlay)
 *   toggle  off if on, else the last "on" values again (default cold 40 warm 40 if none are known:
 *           a guess for a medium level)
 * Every change to a level above 0 is also kept as the "on" level in /var/lib/b6light/on (survives a
 * reboot; "status" prints it as "on C W" while the light is off), so every user restores the same.
 * The current values are also kept in /var/lib/b6light/last (unless -t), and "restore" sets them at
 * boot (service b6light): the light comes back as it was before a reboot or shutdown (the owner
 * 2026-12-07: off after every boot). "restore" does nothing once the light was set since boot.
 * Presets (Bigme's light presets, docs/settings-app.md; the owner 2026-12-08): day, evening, night, custom,
 * each a channel pair, kept in /var/lib/b6light/presets with the active one ("active NAME" line).
 * "preset NAME" sets it and makes it active; every later change to a level above 0 (set, cold, warm,
 * toggle; not with -t, not "off") is stored into the active preset, so a preset remembers its
 * adjustments; "preset reset" restores the defaults (Bigme's steps 30/0, 20/10, 15/10, 30/0 =
 * levels 198/0, 162/102, 132/102, 198/0) and leaves the light as it is. "presets" lists them.
 *   -n  dry run: print the ioctls instead of calling them (self-test; state files only with B6LIGHT_STATE)
 *   -i  immediate: no fade
 *   -t  temporary: not kept in "last" (b6-suspend switching the light off for a sleep and back)
 * Env B6LIGHT_STATE: other state file (self-test; the "on" values then go to its name + ".on", the
 * kept values to its name + ".last", the presets to its name + ".presets").
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define LM_COLD 0x7901
#define LM_WARM 0x7902
static const char *STATE = "/run/b6light";
static char state_on[256], state_last[256], state_presets[256];

#define NPRESETS 4
static const char *const PRESET_NAMES[NPRESETS] = { "day", "evening", "night", "custom" };
static const int PRESET_DEFAULT[NPRESETS][2] = { { 198, 0 }, { 162, 102 }, { 132, 102 }, { 198, 0 } };
static int presets[NPRESETS][2], active = -1;     /* active: index or -1 (none chosen yet) */
static int temp;

static const char *dev = "/dev/lm3630a";
static int dry;

static const char *sysfs_dir(void)
{
	const char *d = getenv("B6LIGHT_SYSFS");
	return d && *d ? d : "/sys/class/backlight";
}

/* mainline backend: 1 when the backlight devices exist (written then), 0 to use the ioctl */
static int set_sysfs(int cmd, int val, int *ret)
{
	char path[300];
	FILE *f;

	snprintf(path, sizeof(path), "%s/frontlight-%s/brightness", sysfs_dir(), cmd == LM_COLD ? "cold" : "warm");
	if (access(path, F_OK))
		return 0;
	if (val < 0) val = 0;
	if (val > 255) val = 255;
	*ret = -1;
	if (!(f = fopen(path, "w"))) {
		fprintf(stderr, "b6light: %s: %s\n", path, strerror(errno));
		return 1;
	}
	if (fprintf(f, "%d\n", val) > 0 && !fclose(f))
		*ret = 0;
	else
		fprintf(stderr, "b6light: write %s: %s\n", path, strerror(errno));
	return 1;
}

static int set(int cmd, int val)
{
	int r;
	if (dry) { printf("ioctl 0x%x %d\n", cmd, val); return 0; }
	if (set_sysfs(cmd, val, &r))
		return r;
	int fd = open(dev, O_WRONLY | O_CLOEXEC);
	if (fd < 0) { fprintf(stderr, "b6light: %s: %s\n", dev, strerror(errno)); return -1; }
	r = ioctl(fd, cmd, &val);
	if (r < 0) fprintf(stderr, "b6light: ioctl 0x%x: %s\n", cmd, strerror(errno));
	close(fd);
	return r;
}

#define FADE_STEPS 16
#define FADE_STEP_MS 12
static int immediate;

/* both channels to (c, w), fading from (fc, fw) when those are known */
static int apply(int fc, int fw, int c, int w)
{
	int dc = c - fc, dw = w - fw;
	int n = abs(dc) > abs(dw) ? abs(dc) : abs(dw);
	const char *tr = getenv("B6LIGHT_TRACE");

	if (dry || immediate || fc < 0 || fw < 0)
		n = 0;
	if (n > FADE_STEPS)
		n = FADE_STEPS;
	for (int i = 1; i < n; i++) {
		int sc = fc + dc * i / n, sw = fw + dw * i / n;
		if (set(LM_COLD, sc) < 0 || set(LM_WARM, sw) < 0)
			return -1;
		if (tr && *tr)
			fprintf(stderr, "step %d %d\n", sc, sw);
		usleep(FADE_STEP_MS * 1000);
	}
	if (tr && *tr)
		fprintf(stderr, "final %d %d\n", c, w);
	return set(LM_COLD, c) < 0 || set(LM_WARM, w) < 0 ? -1 : 0;
}

static void state(int *cold, int *warm)
{
	FILE *f = fopen(STATE, "r");
	*cold = *warm = -1;
	if (f) { if (fscanf(f, "%d %d", cold, warm) != 2) *cold = *warm = -1; fclose(f); }
}

/* write "C W" to path (its directory created), via a temporary file: a reboot never leaves half a file */
static void put(const char *path, int cold, int warm)
{
	char dir[256], tmp[300];
	int oc, ow;
	FILE *of = fopen(path, "r");                     /* unchanged: no write (b6-suspend restoring the light
	                                                  * after a sleep waited 160 ms for the eMMC to resume) */
	if (of) {
		int same = fscanf(of, "%d %d", &oc, &ow) == 2 && oc == cold && ow == warm;
		fclose(of);
		if (same) return;
	}
	snprintf(dir, sizeof dir, "%s", path);
	char *sl = strrchr(dir, '/');
	if (sl && sl != dir) { *sl = 0; mkdir(dir, 0755); }
	snprintf(tmp, sizeof tmp, "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fprintf(f, "%d %d\n", cold, warm);
	if (fclose(f) == 0) rename(tmp, path); else unlink(tmp);
}

static void presets_load(void)
{
	memcpy(presets, PRESET_DEFAULT, sizeof presets);
	active = -1;
	FILE *f = fopen(state_presets, "r");
	if (!f) return;
	char name[32];
	int c, w;
	char line[128];
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, "active %31s", name) == 1) {
			for (int i = 0; i < NPRESETS; i++) if (!strcmp(name, PRESET_NAMES[i])) active = i;
		} else if (sscanf(line, "%31s %d %d", name, &c, &w) == 3 && c >= 0 && c <= 255 && w >= 0 && w <= 255) {
			for (int i = 0; i < NPRESETS; i++) if (!strcmp(name, PRESET_NAMES[i])) { presets[i][0] = c; presets[i][1] = w; }
		}
	}
	fclose(f);
}

static void presets_save(void)
{
	if (dry && !(getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE"))) return;
	char dir[256], tmp[300];
	snprintf(dir, sizeof dir, "%s", state_presets);
	char *sl = strrchr(dir, '/');
	if (sl && sl != dir) { *sl = 0; mkdir(dir, 0755); }
	snprintf(tmp, sizeof tmp, "%s.new", state_presets);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < NPRESETS; i++) fprintf(f, "%s %d %d\n", PRESET_NAMES[i], presets[i][0], presets[i][1]);
	if (active >= 0) fprintf(f, "active %s\n", PRESET_NAMES[active]);
	if (fclose(f) == 0) rename(tmp, state_presets); else unlink(tmp);
}

static void save(int cold, int warm)
{
	if (dry && !(getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE"))) return;   /* dry: only test state */
	FILE *f = fopen(STATE, "w");
	if (f) { fprintf(f, "%d %d\n", cold, warm); fclose(f); }
	if (cold + warm > 0) put(state_on, cold, warm);  /* the level "on" restores */
	if (!temp) put(state_last, cold, warm);          /* the level "restore" sets at boot */
	if (!temp && cold + warm > 0 && active >= 0 &&   /* the active preset remembers the change */
	    (presets[active][0] != cold || presets[active][1] != warm)) {
		presets[active][0] = cold;
		presets[active][1] = warm;
		presets_save();
	}
}

int main(int argc, char **argv)
{
	int c;
	while ((c = getopt(argc, argv, "d:nti")) != -1) {
		if (c == 'd') dev = optarg;
		else if (c == 'n') dry = 1;
		else if (c == 'i') immediate = 1;
		else if (c == 't') temp = 1;
		else goto usage;
	}
	if (getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE")) STATE = getenv("B6LIGHT_STATE");
	if (getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE")) {
		snprintf(state_on, sizeof state_on, "%s.on", STATE);
		snprintf(state_last, sizeof state_last, "%s.last", STATE);
		snprintf(state_presets, sizeof state_presets, "%s.presets", STATE);
	} else {
		snprintf(state_on, sizeof state_on, "/var/lib/b6light/on");
		snprintf(state_last, sizeof state_last, "/var/lib/b6light/last");
		snprintf(state_presets, sizeof state_presets, "/var/lib/b6light/presets");
	}
	presets_load();
	int n = argc - optind;
	if (n < 1) goto usage;
	const char *cmd = argv[optind];
	int cold, warm;
	state(&cold, &warm);
	int oc = -1, ow = -1;                         /* the kept "on" level */
	FILE *of = fopen(state_on, "r");
	if (of) {
		if (fscanf(of, "%d %d", &oc, &ow) != 2 || oc < 0 || oc > 255 || ow < 0 || ow > 255 || oc + ow == 0)
			oc = ow = -1;
		fclose(of);
	}
	if (!strcmp(cmd, "status") && n == 1) {
		if (cold < 0) printf("unknown (not set since boot)\n");
		else printf("cold %d warm %d\n", cold, warm);
		if (oc >= 0) printf("on %d %d\n", oc, ow);
		return 0;
	}
	if (!strcmp(cmd, "presets") && n == 1) {
		for (int i = 0; i < NPRESETS; i++)
			printf("%s %d %d%s\n", PRESET_NAMES[i], presets[i][0], presets[i][1], i == active ? " active" : "");
		return 0;
	}
	if (!strcmp(cmd, "preset") && n == 2) {
		const char *name = argv[optind + 1];
		if (!strcmp(name, "reset")) {
			memcpy(presets, PRESET_DEFAULT, sizeof presets);
			presets_save();
			return 0;
		}
		int k = -1;
		for (int i = 0; i < NPRESETS; i++) if (!strcmp(name, PRESET_NAMES[i])) k = i;
		if (k < 0) { fprintf(stderr, "b6light: presets: day evening night custom (or reset)\n"); return 2; }
		active = k;
		presets_save();
		if (apply(cold, warm, presets[k][0], presets[k][1]) < 0) return 1;
		save(presets[k][0], presets[k][1]);
		return 0;
	}
	if (!strcmp(cmd, "restore") && n == 1) {
		if (cold >= 0) return 0;                  /* set since boot: keep */
		int lc = -1, lw = -1;
		FILE *lf = fopen(state_last, "r");
		if (lf) {
			if (fscanf(lf, "%d %d", &lc, &lw) != 2 || lc < 0 || lc > 255 || lw < 0 || lw > 255) lc = lw = -1;
			fclose(lf);
		}
		if (lc < 0) return 0;                     /* nothing kept: stays off */
		if (apply(cold, warm, lc, lw) < 0) return 1;
		temp = 1;                                 /* "last" stays as it is */
		save(lc, lw);
		return 0;
	}
	if (!strcmp(cmd, "set") && n == 3) {
		long v[2];
		for (int k = 0; k < 2; k++) {
			char *end;
			v[k] = strtol(argv[optind + 1 + k], &end, 10);
			if (*end || end == argv[optind + 1 + k] || v[k] < 0 || v[k] > 255) {
				fprintf(stderr, "b6light: value must be 0..255\n");
				return 2;
			}
		}
		if (apply(cold, warm, (int)v[0], (int)v[1]) < 0) return 1;
		save((int)v[0], (int)v[1]);
		return 0;
	}
	if (!strcmp(cmd, "off") && n == 1) {
		if (apply(cold, warm, 0, 0) < 0) return 1;
		save(0, 0);
		return 0;
	}
	if (!strcmp(cmd, "toggle") && n == 1) {
		if (cold > 0 || warm > 0) {               /* the "on" level is already kept (save) */
			if (apply(cold, warm, 0, 0) < 0) return 1;
			save(0, 0);
			return 0;
		}
		int c2 = oc >= 0 ? oc : 40, w2 = oc >= 0 ? ow : 40;
		if (apply(cold, warm, c2, w2) < 0) return 1;
		save(c2, w2);
		return 0;
	}
	if ((!strcmp(cmd, "cold") || !strcmp(cmd, "warm")) && n == 2) {
		char *end;
		long v = strtol(argv[optind + 1], &end, 10);
		if (*end || end == argv[optind + 1] || v < 0 || v > 255) {
			fprintf(stderr, "b6light: value must be 0..255\n");
			return 2;
		}
		int is_cold = cmd[0] == 'c';
		if (cold < 0) {
			if (set(is_cold ? LM_COLD : LM_WARM, (int)v) < 0) return 1;
			cold = warm = 0;
		} else if (apply(cold, warm, is_cold ? (int)v : cold, is_cold ? warm : (int)v) < 0)
			return 1;
		if (is_cold) cold = (int)v; else warm = (int)v;
		save(cold, warm);
		return 0;
	}
usage:
	fprintf(stderr, "usage: b6light [-d dev] [-n] [-t] [-i] cold N | warm N | set C W | off | toggle | status | restore |\n"
		"               preset day|evening|night|custom|reset | presets   (levels 0..255)\n");
	return 2;
}
