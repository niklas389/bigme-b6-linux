/*
 * App list for the launcher and the status bar (header-only).
 *
 * One file per app in /usr/share/b6/apps (env B6_APPS), *.app, sorted by file name, lines key=value:
 *   name=KOReader                    shown on the tile and in the status bar
 *   icon=ea39                        Tabler Icons code point (hex, ui/style.h), optional
 *   exec=rc-service koreader start   started with /bin/sh -c when the app is not running
 *   client=koreader                  einkd client name of the running app (focus instead of start)
 */
#ifndef B6_APPS_H
#define B6_APPS_H
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APPS_MAX 16

struct app {
	char name[48], exec[256], client[32];
	unsigned icon;
};

static inline int apps_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static inline const char *apps_dir(void)
{
	const char *d = getenv("B6_APPS");
	return d && *d ? d : "/usr/share/b6/apps";
}

/* Returns the number of apps read into a[]. */
static inline int apps_load(struct app *a, int max)
{
	DIR *d = opendir(apps_dir());
	if (!d) return 0;
	char *names[64];
	int n = 0;
	struct dirent *e;
	while ((e = readdir(d)) && n < 64) {
		size_t l = strlen(e->d_name);
		if (l > 4 && !strcmp(e->d_name + l - 4, ".app")) names[n++] = strdup(e->d_name);
	}
	closedir(d);
	qsort(names, (size_t)n, sizeof names[0], apps_cmp);
	int k = 0;
	for (int i = 0; i < n; i++) {
		char path[512], line[512];
		snprintf(path, sizeof path, "%s/%s", apps_dir(), names[i]);
		free(names[i]);
		FILE *f = k < max ? fopen(path, "r") : NULL;
		if (!f) continue;
		struct app *p = &a[k];
		memset(p, 0, sizeof *p);
		while (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\r\n")] = 0;
			char *v = strchr(line, '=');
			if (!v || line[0] == '#') continue;
			*v++ = 0;
			if (!strcmp(line, "name")) snprintf(p->name, sizeof p->name, "%s", v);
			else if (!strcmp(line, "exec")) snprintf(p->exec, sizeof p->exec, "%s", v);
			else if (!strcmp(line, "client")) snprintf(p->client, sizeof p->client, "%s", v);
			else if (!strcmp(line, "icon")) p->icon = (unsigned)strtoul(v, NULL, 16);
		}
		fclose(f);
		if (p->name[0]) k++;
	}
	return k;
}

/* Title for an einkd client: the app list's name for its client name, "Home" for the launcher. */
static inline void apps_title(const struct app *a, int n, const char *client, int role, char *out, size_t len)
{
	snprintf(out, len, "%s", role == 2 /* EINKD_ROLE_LAUNCHER */ ? "Home" : client);
	for (int i = 0; i < n; i++)
		if (a[i].client[0] && !strcmp(a[i].client, client)) snprintf(out, len, "%.47s", a[i].name);
}

#endif
