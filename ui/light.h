/*
 * Frontlight for the UI apps (header-only; docs/settings-app.md step 3). The system owns the light:
 * b6light keeps the current channels in /run/b6light and the last "on" level in /var/lib/b6light/on;
 * everyone (overlay, Settings app, KOReader's powerd, soft key, sleep handling) reads and sets it
 * through these. Intensity 0..100 = level of the stronger channel up to 190 (Bigme's per-channel
 * maximum, docs/hardware.md); warmth 0..100 moves light from cold to warm: 0 = cold only, 50 = both
 * at the level, 100 = warm only. The same mapping as koreader/frontend/device/b6/powerd.lua.
 * Env: B6_LIGHT (b6light command), B6LIGHT_STATE (state file; the "on" level then in its name + ".on").
 */
#ifndef B6_LIGHT_H
#define B6_LIGHT_H
#include <stdio.h>
#include <stdlib.h>

#define LIGHT_MAX 190

static inline int light_pair(const char *path, int *c, int *w)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int ok = fscanf(f, "%d %d", c, w) == 2 && *c >= 0 && *w >= 0;
	fclose(f);
	return ok ? 0 : -1;
}

static inline void light_paths(char *state, char *on, size_t n)
{
	const char *st = getenv("B6LIGHT_STATE");
	if (st && *st) { snprintf(state, n, "%s", st); snprintf(on, n, "%s.on", st); }
	else { snprintf(state, n, "/run/b6light"); snprintf(on, n, "/var/lib/b6light/on"); }
}

static inline void light_to(int cold, int warm, int *intensity, int *warmth)
{
	int b = cold > warm ? cold : warm;
	*intensity = b <= 0 ? 0 : (b * 100 + LIGHT_MAX / 2) / LIGHT_MAX;
	if (*intensity > 100) *intensity = 100;
	if (b <= 0) return;
	if (cold >= warm) *warmth = (warm * 50 + b / 2) / b;              /* warm = b * 2w/100 */
	else *warmth = 100 - (cold * 50 + b / 2) / b;                     /* cold = b * 2(100-w)/100 */
}

static inline void light_channels(int intensity, int warmth, int *cold, int *warm)
{
	int b = (intensity * LIGHT_MAX + 50) / 100;
	*cold = warmth <= 50 ? b : (b * (100 - warmth) * 2 + 50) / 100;
	*warm = warmth >= 50 ? b : (b * warmth * 2 + 50) / 100;
}

/* *on: light on now; *intensity, *warmth: the current level, or while off the one "on" restores. */
static inline void light_read(int *on, int *intensity, int *warmth)
{
	char st[256], onp[256];
	light_paths(st, onp, sizeof st);
	int c = 0, w = 0;
	*on = 0;
	*intensity = 21;                              /* b6light's default "on" level 40/40 */
	*warmth = 50;
	if (light_pair(st, &c, &w) == 0 && c + w > 0) { *on = 1; light_to(c, w, intensity, warmth); return; }
	if (light_pair(onp, &c, &w) == 0 && c + w > 0) light_to(c, w, intensity, warmth);
}

static inline int light_cmd(const char *args)
{
	const char *b = getenv("B6_LIGHT");
	char cmd[300];
	snprintf(cmd, sizeof cmd, "%s %s >/dev/null 2>&1", b && *b ? b : "/usr/local/bin/b6light", args);
	return system(cmd);
}

static inline void light_set(int intensity, int warmth)
{
	if (intensity < 0) intensity = 0;
	if (intensity > 100) intensity = 100;
	int cold, warm;
	light_channels(intensity, warmth, &cold, &warm);
	char a[64];
	snprintf(a, sizeof a, "set %d %d", cold, warm);
	light_cmd(a);
}

static inline void light_off(void) { light_cmd("off"); }

#endif
