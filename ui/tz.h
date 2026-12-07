/*
 * Time zones for the Settings app's "Date and time" page (header-only; docs/settings-app.md step 6).
 * Zones come from the tzdata tree (B6_ZONEINFO, default /usr/share/zoneinfo): a fixed list of regions,
 * the cities of a region one subdirectory deep ("Argentina/Buenos_Aires"), only real TZif files. The
 * current zone is the target of /etc/localtime (B6_LOCALTIME); setting it replaces the link atomically and
 * writes /etc/timezone (B6_TIMEZONE_FILE). musl caches the zone per process, so a running program sees a
 * new zone only via TZ (tz_apply). Self-test: tools/tests/test_tz.py.
 */
#ifndef B6_TZ_H
#define B6_TZ_H
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TZ_NAME 64

/* "UTC" is offered as its own entry (zone Etc/UTC); Arctic (only Longyearbyen) and the old aliases
 * (US/, Brazil/, ...) are left out. */
static const char *const tz_regions[] = { "Africa", "America", "Antarctica", "Asia", "Atlantic", "Australia",
					  "Europe", "Indian", "Pacific", "UTC" };
#define TZ_NREGIONS ((int)(sizeof tz_regions / sizeof tz_regions[0]))

static inline const char *tz_dir(void)
{
	const char *p = getenv("B6_ZONEINFO");
	return p && *p ? p : "/usr/share/zoneinfo";
}

static inline const char *tz_link(void)
{
	const char *p = getenv("B6_LOCALTIME");
	return p && *p ? p : "/etc/localtime";
}

static inline int tz_is_tzif(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f) return 0;
	char m[4];
	int ok = fread(m, 1, 4, f) == 4 && !memcmp(m, "TZif", 4);
	fclose(f);
	return ok;
}

static inline int tz_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static inline void tz_scan(const char *base, const char *sub, char (*out)[TZ_NAME], int *n, int max, int depth)
{
	char p[512];
	snprintf(p, sizeof p, "%s%s%s", base, *sub ? "/" : "", sub);
	DIR *d = opendir(p);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && *n < max) {
		if (e->d_name[0] == '.') continue;
		size_t sl = strlen(sub), nl = strlen(e->d_name);
		if (sl + 1 + nl >= TZ_NAME) continue;          /* longer than any zone name */
		char rel[TZ_NAME], f[1024];
		memcpy(rel, sub, sl);
		if (sl) rel[sl++] = '/';
		memcpy(rel + sl, e->d_name, nl + 1);
		snprintf(f, sizeof f, "%s/%s", base, rel);
		DIR *s = opendir(f);
		if (s) {
			closedir(s);
			if (depth > 0) tz_scan(base, rel, out, n, max, depth - 1);
		} else if (tz_is_tzif(f)) {
			memcpy(out[(*n)++], rel, TZ_NAME);
		}
	}
	closedir(d);
}

/* Cities of a region ("Berlin", "Argentina/Buenos_Aires"), sorted; returns the count. */
static inline int tz_cities(const char *region, char (*out)[TZ_NAME], int max)
{
	char base[512];
	snprintf(base, sizeof base, "%s/%s", tz_dir(), region);
	int n = 0;
	tz_scan(base, "", out, &n, max, 1);
	qsort(out, (size_t)n, TZ_NAME, tz_cmp);
	return n;
}

/* Current zone ("Europe/Berlin", "Etc/UTC") from the /etc/localtime link; "" if not a link into the tree. */
static inline void tz_current(char *out, size_t n)
{
	char t[512];
	ssize_t k = readlink(tz_link(), t, sizeof t - 1);
	out[0] = 0;
	if (k <= 0) return;
	t[k] = 0;
	const char *z = strstr(t, "zoneinfo/");
	if (z) snprintf(out, n, "%s", z + 9);
}

/* Region and city of a zone for the lists: "Etc/UTC" and "UTC" -> region "UTC". */
static inline void tz_split(const char *zone, char *region, size_t rn, char *city, size_t cn)
{
	const char *s = strchr(zone, '/');
	if (!strcmp(zone, "UTC") || !strncmp(zone, "Etc/", 4) || !s) {
		snprintf(region, rn, "UTC");
		snprintf(city, cn, "%s", "");
		return;
	}
	snprintf(region, rn, "%.*s", (int)(s - zone), zone);
	snprintf(city, cn, "%s", s + 1);
}

/* "Argentina/Buenos_Aires" -> "Buenos Aires (Argentina)", "Port_of_Spain" -> "Port of Spain" */
static inline void tz_display(const char *city, char *out, size_t n)
{
	const char *s = strrchr(city, '/');
	if (s) snprintf(out, n, "%s (%.*s)", s + 1, (int)(s - city), city);
	else snprintf(out, n, "%s", city);
	for (char *c = out; *c; c++)
		if (*c == '_') *c = ' ';
}

/* Use zone in this process (musl reads /etc/localtime once). */
static inline void tz_apply(const char *zone)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", tz_dir(), zone);
	setenv("TZ", p, 1);
	tzset();
}

/* Make zone the system zone: the link replaced atomically, /etc/timezone written. 0 or -1. */
static inline int tz_set(const char *zone)
{
	char target[512], tmp[512];
	if (strstr(zone, "..")) return -1;
	snprintf(target, sizeof target, "%s/%s", tz_dir(), zone);
	if (!tz_is_tzif(target)) return -1;
	snprintf(tmp, sizeof tmp, "%s.new", tz_link());
	unlink(tmp);
	if (symlink(target, tmp) < 0) return -1;
	if (rename(tmp, tz_link()) < 0) { unlink(tmp); return -1; }
	const char *tf = getenv("B6_TIMEZONE_FILE");
	FILE *f = fopen(tf && *tf ? tf : "/etc/timezone", "w");
	if (f) { fprintf(f, "%s\n", zone); fclose(f); }
	tz_apply(zone);
	return 0;
}

#endif
