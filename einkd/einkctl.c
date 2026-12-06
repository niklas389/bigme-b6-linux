/*
 * einkctl: command-line client for einkd.
 *
 *   einkctl update [x y w h] [mode]          request an update of a canvas region (default: all)
 *   einkctl fill VALUE [x y w h] [mode]      fill a region with a gray value (0 black .. 255 white)
 *   einkctl pgm FILE [x y] [mode]            draw a binary PGM (P5, maxval 255) at x,y
 *   einkctl profile default|magazine|comic|video
 *   einkctl clean                            full GC16 update now
 * mode: auto (profile, default), fast, extreme, hd, regal, gc16.
 * Coordinates: portrait canvas 1072x1448, origin top-left, soft keys at the bottom.
 */
#include <stdio.h>

#include "einkd.h"

static int parse_mode(int *argc, char **argv)
{
	if (*argc > 0) {
		int m = einkd_lookup(einkd_mode_names, EINKD_NMODES, argv[*argc - 1]);
		if (m >= 0) { (*argc)--; return m; }
	}
	return EINKD_AUTO;
}

static int parse_ints(int argc, char **argv, int *v, int n)
{
	if (argc != n) return -1;
	for (int i = 0; i < n; i++) {
		char *e;
		long x = strtol(argv[i], &e, 0);
		if (*e || x < 0 || x > 65535) return -1;
		v[i] = (int)x;
	}
	return 0;
}

static int send_or_fail(int op, int arg, int x, int y, int w, int h)
{
	if (einkd_send(op, arg, x, y, w, h) < 0) {
		perror("einkctl: send to einkd (is it running?)");
		return 1;
	}
	return 0;
}

static void fill(uint8_t *c, int v, int x, int y, int w, int h)
{
	if (w == 0 && h == 0) { x = 0; y = 0; w = EINKD_W; h = EINKD_H; }
	for (int yy = y; yy < y + h && yy < EINKD_H; yy++)
		for (int xx = x; xx < x + w && xx < EINKD_W; xx++)
			c[(size_t)yy * EINKD_W + xx] = (uint8_t)v;
}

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

static int pgm(uint8_t *c, const char *path, int x, int y, int *w, int *h)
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
		if (y + r >= EINKD_H) continue;
		long n = pw;
		if (x + n > EINKD_W) n = EINKD_W - x;
		if (n > 0) memcpy(c + (size_t)(y + r) * EINKD_W + x, row, (size_t)n);
	}
	free(row);
	fclose(f);
	*w = x + pw > EINKD_W ? EINKD_W - x : (int)pw;
	*h = y + ph > EINKD_H ? EINKD_H - y : (int)ph;
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2) goto usage;
	const char *cmd = argv[1];
	int n = argc - 2;
	char **a = argv + 2;
	int v[5] = { 0 };

	if (!strcmp(cmd, "profile") && n == 1) {
		int p = einkd_lookup(einkd_profile_names, EINKD_NPROFILES, a[0]);
		if (p < 0) goto usage;
		return send_or_fail(EINKD_OP_PROFILE, p, 0, 0, 0, 0);
	}
	if (!strcmp(cmd, "clean") && n == 0)
		return send_or_fail(EINKD_OP_CLEAN, 0, 0, 0, 0, 0);

	int mode = parse_mode(&n, a);
	if (!strcmp(cmd, "update")) {
		if (n != 0 && parse_ints(n, a, v, 4) < 0) goto usage;
		return send_or_fail(EINKD_OP_UPDATE, mode, v[0], v[1], v[2], v[3]);
	}
	uint8_t *c = einkd_canvas_map(0);
	if (!c) { perror("einkctl: canvas (is einkd running?)"); return 1; }
	if (!strcmp(cmd, "fill")) {
		if (parse_ints(n, a, v, n == 1 ? 1 : 5) < 0 || v[0] > 255) goto usage;
		fill(c, v[0], v[1], v[2], v[3], v[4]);
		return send_or_fail(EINKD_OP_UPDATE, mode, v[1], v[2], v[3], v[4]);
	}
	if (!strcmp(cmd, "pgm") && (n == 1 || n == 3)) {
		int w, h;
		if (n == 3 && parse_ints(2, a + 1, v, 2) < 0) goto usage;
		if (v[0] >= EINKD_W || v[1] >= EINKD_H) goto usage;
		if (pgm(c, a[0], v[0], v[1], &w, &h) < 0) return 1;
		return send_or_fail(EINKD_OP_UPDATE, mode, v[0], v[1], w, h);
	}
usage:
	fprintf(stderr,
		"usage: einkctl update [x y w h] [mode]\n"
		"       einkctl fill VALUE [x y w h] [mode]\n"
		"       einkctl pgm FILE [x y] [mode]\n"
		"       einkctl profile default|magazine|comic|video\n"
		"       einkctl clean\n"
		"mode: auto fast extreme hd regal gc16\n");
	return 2;
}
