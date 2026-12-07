/*
 * b6light: frontlight (TI LM3630A, cold and warm LED channels) through the stock kernel driver's
 * misc device /dev/lm3630a. Interface taken from Bigme's libXrzebook_jni.so (system/lib64,
 * docs/hardware.md): open O_WRONLY, ioctl(fd, cmd, &int), no read-back ioctl.
 *   0x7901 cold brightness, 0x7902 warm brightness, 0x7905 screen state
 * Bigme's settings app uses values 0..~190 (0 = off); the LM3630A brightness register is 8 bits.
 * The last values set are kept in /run/b6light, since the driver cannot be queried.
 *
 * Usage: b6light [-d dev] [-n] cold N | warm N | set C W | off | toggle | status
 *   set     both channels at once (Settings app, overlay)
 *   toggle  off if on, else the last "on" values again (default cold 40 warm 40 if none are known:
 *           a guess for a medium level)
 * Every change to a level above 0 is also kept as the "on" level in /var/lib/b6light/on (survives a
 * reboot; "status" prints it as "on C W" while the light is off), so every user restores the same.
 *   -n  dry run: print the ioctls instead of calling them (self-test)
 * Env B6LIGHT_STATE: other state file (self-test; the "on" values then go to its name + ".on").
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
static char state_on[256];

static const char *dev = "/dev/lm3630a";
static int dry;

static int set(int cmd, int val)
{
	if (dry) { printf("ioctl 0x%x %d\n", cmd, val); return 0; }
	int fd = open(dev, O_WRONLY | O_CLOEXEC);
	if (fd < 0) { fprintf(stderr, "b6light: %s: %s\n", dev, strerror(errno)); return -1; }
	int r = ioctl(fd, cmd, &val);
	if (r < 0) fprintf(stderr, "b6light: ioctl 0x%x: %s\n", cmd, strerror(errno));
	close(fd);
	return r;
}

static void state(int *cold, int *warm)
{
	FILE *f = fopen(STATE, "r");
	*cold = *warm = -1;
	if (f) { if (fscanf(f, "%d %d", cold, warm) != 2) *cold = *warm = -1; fclose(f); }
}

static void save(int cold, int warm)
{
	if (dry) return;
	FILE *f = fopen(STATE, "w");
	if (f) { fprintf(f, "%d %d\n", cold, warm); fclose(f); }
	if (cold + warm > 0) {                       /* the level "on" restores */
		char dir[256];
		snprintf(dir, sizeof dir, "%s", state_on);
		char *sl = strrchr(dir, '/');
		if (sl && sl != dir) { *sl = 0; mkdir(dir, 0755); }
		f = fopen(state_on, "w");
		if (f) { fprintf(f, "%d %d\n", cold, warm); fclose(f); }
	}
}

int main(int argc, char **argv)
{
	int c;
	while ((c = getopt(argc, argv, "d:n")) != -1) {
		if (c == 'd') dev = optarg;
		else if (c == 'n') dry = 1;
		else goto usage;
	}
	if (getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE")) STATE = getenv("B6LIGHT_STATE");
	if (getenv("B6LIGHT_STATE") && *getenv("B6LIGHT_STATE")) snprintf(state_on, sizeof state_on, "%s.on", STATE);
	else snprintf(state_on, sizeof state_on, "/var/lib/b6light/on");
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
		if (set(LM_COLD, (int)v[0]) < 0 || set(LM_WARM, (int)v[1]) < 0) return 1;
		save((int)v[0], (int)v[1]);
		return 0;
	}
	if (!strcmp(cmd, "off") && n == 1) {
		if (set(LM_COLD, 0) < 0 || set(LM_WARM, 0) < 0) return 1;
		save(0, 0);
		return 0;
	}
	if (!strcmp(cmd, "toggle") && n == 1) {
		if (cold > 0 || warm > 0) {               /* the "on" level is already kept (save) */
			if (set(LM_COLD, 0) < 0 || set(LM_WARM, 0) < 0) return 1;
			save(0, 0);
			return 0;
		}
		int c2 = oc >= 0 ? oc : 40, w2 = oc >= 0 ? ow : 40;
		if (set(LM_COLD, c2) < 0 || set(LM_WARM, w2) < 0) return 1;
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
		if (set(is_cold ? LM_COLD : LM_WARM, (int)v) < 0) return 1;
		if (cold < 0) cold = warm = 0;
		if (is_cold) cold = (int)v; else warm = (int)v;
		save(cold, warm);
		return 0;
	}
usage:
	fprintf(stderr, "usage: b6light [-d dev] [-n] cold N | warm N | set C W | off | toggle | status   (0..255)\n");
	return 2;
}
