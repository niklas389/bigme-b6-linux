/*
 * Frontlight for the UI apps (header-only; docs/settings-app.md step 3). The system owns the light:
 * b6light keeps the current channels in /run/b6light and the last "on" level in /var/lib/b6light/on;
 * everyone (overlay, Settings app, KOReader's powerd, soft key, sleep handling) reads and sets it
 * through these. Intensity 0..100 = level of the stronger channel on Bigme's curve (its 37 slider steps,
 * table LIGHT_CURVE, interpolated: 100 % = step 36 = 210; docs/settings-app.md); warmth 0..100 moves
 * light from cold to warm: 0 = cold only, 50 = both at the level, 100 = warm only. The same mapping as
 * koreader/frontend/device/b6/powerd.lua. Presets (day, evening, night, custom) live in b6light.
 * Env: B6_LIGHT (b6light command), B6LIGHT_STATE (state file; the "on" level then in its name + ".on",
 * the presets in its name + ".presets").
 */
#ifndef B6_LIGHT_H
#define B6_LIGHT_H
#include <stdio.h>
#include <stdlib.h>

#include <string.h>

#define LIGHT_MAX 210
#define LIGHT_STEPS 36
static const int LIGHT_CURVE[LIGHT_STEPS + 1] = {   /* Bigme's warmLightBW2 (xMenu.apk LightUtils) */
	0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 102, 108, 114, 120, 126, 132, 138, 144, 150, 156, 162, 168, 174,
	180, 184, 188, 190, 192, 194, 196, 198, 200, 202, 204, 206, 208, 210 };

/* intensity 0..100 -> channel level 0..210 */
static inline int light_level(int pct)
{
	if (pct <= 0) return 0;
	if (pct >= 100) return LIGHT_MAX;
	int x = pct * LIGHT_STEPS, i = x / 100, f = x % 100;  /* step i + f/100 */
	return LIGHT_CURVE[i] + ((LIGHT_CURVE[i + 1] - LIGHT_CURVE[i]) * f + 50) / 100;
}

/* channel level -> intensity 0..100: the percentage whose level is nearest (the highest of equals, so
 * a slider set to p reads back as p: above ~70 % two neighbouring percentages can share one level) */
static inline int light_pct(int level)
{
	if (level <= 0) return 0;
	int best = 100, bd = 1 << 30;
	for (int p = 1; p <= 100; p++) {
		int d = light_level(p) - level;
		if (d < 0) d = -d;
		if (d <= bd) { bd = d; best = p; }
	}
	return best;
}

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
	*intensity = light_pct(b);
	if (b <= 0) return;
	if (cold >= warm) *warmth = (warm * 50 + b / 2) / b;              /* warm = b * 2w/100 */
	else *warmth = 100 - (cold * 50 + b / 2) / b;                     /* cold = b * 2(100-w)/100 */
}

static inline void light_channels(int intensity, int warmth, int *cold, int *warm)
{
	int b = light_level(intensity);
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

/* on again at exactly the kept "on" level (b6light toggle while off; no percent round trip that would
 * drift the active preset) */
static inline void light_on(void)
{
	int on, in, wa;
	light_read(&on, &in, &wa);
	if (!on) light_cmd("toggle");
}

#define LIGHT_NPRESETS 4
static const char *const LIGHT_PRESETS[LIGHT_NPRESETS] = { "day", "evening", "night", "custom" };
static const char *const LIGHT_PRESET_LABELS[LIGHT_NPRESETS] = { "Day", "Evening", "Night", "Custom" };

/* the active preset (index) or -1, from b6light's presets file */
static inline int light_active_preset(void)
{
	const char *st = getenv("B6LIGHT_STATE");
	char path[300], line[128], name[32];
	if (st && *st) snprintf(path, sizeof path, "%s.presets", st);
	else snprintf(path, sizeof path, "/var/lib/b6light/presets");
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int k = -1;
	while (fgets(line, sizeof line, f))
		if (sscanf(line, "active %31s", name) == 1)
			for (int i = 0; i < LIGHT_NPRESETS; i++) if (!strcmp(name, LIGHT_PRESETS[i])) k = i;
	fclose(f);
	return k;
}

static inline void light_preset(int k)
{
	if (k < 0 || k >= LIGHT_NPRESETS) return;
	char a[64];
	snprintf(a, sizeof a, "preset %s", LIGHT_PRESETS[k]);
	light_cmd(a);
}

static inline void light_presets_reset(void) { light_cmd("preset reset"); }

#endif
