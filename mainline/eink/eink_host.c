// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host harness for the portable e-ink core (eink_core.c), used by tools/tests/test_eink_core.py to compare
 * it with the Python reference (tools/awf_dump.py, tools/eink_frames.py, tools/b6trace_check.py).
 *
 *   eink_host info WAVEFORM              version, temperatures, "SLOT TI FRAMES" per table
 *   eink_host range WAVEFORM TEMP        temperature range index
 *   eink_host mode CODE                  slot for a mode code (negative = error)
 *   eink_host template OUT               control template (432 x 1089 bytes)
 *   eink_host rotate SCREEN OUT          portrait screen image -> layer image
 *   eink_host frames WAVEFORM SLOT TI OLD NEW OUT [L T R B]
 *                                        OLD/NEW = layer images (1448 x 1072 bytes); OUT = all frames of the
 *                                        update; prints "frames N last FNV" (FNV of the new last image);
 *                                        EINK_FAST=1 uses eink_frame_init + eink_frame_rows instead of eink_frame
 * Output may contain waveform-derived data: write it only to temporary or work/ paths.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "eink_core.h"

static u8 *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	u8 *p;
	long n;

	if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
		perror(path);
		exit(2);
	}
	p = malloc(n ? n : 1);
	if (!p || fread(p, 1, n, f) != (size_t)n) {
		perror(path);
		exit(2);
	}
	fclose(f);
	*len = n;
	return p;
}

static void spit(const char *path, const u8 *p, size_t n)
{
	FILE *f = fopen(path, "wb");

	if (!f || fwrite(p, 1, n, f) != n || fclose(f)) {
		perror(path);
		exit(2);
	}
}

static void load_wf(struct eink_wf *wf, const char *path)
{
	size_t n;
	u8 *p = slurp(path, &n);
	int r = eink_wf_parse(wf, p, (u32)n);

	if (r) {
		fprintf(stderr, "%s: parse error %d\n", path, r);
		exit(1);
	}
}

static u8 *image(const char *path)
{
	size_t n;
	u8 *p = slurp(path, &n);

	if (n != (size_t)EINK_LW * EINK_LH) {
		fprintf(stderr, "%s: %zu bytes, need %d\n", path, n, EINK_LW * EINK_LH);
		exit(1);
	}
	return p;
}

int main(int argc, char **argv)
{
	struct eink_wf wf;

	if (argc == 3 && !strcmp(argv[1], "info")) {
		load_wf(&wf, argv[2]);
		printf("version %d\ncheck %d\ntemps", wf.version, eink_wf_check(&wf));
		for (int i = 0; i < wf.ntemps; i++)
			printf(" %d", wf.temps[i]);
		printf("\n");
		for (int s = 0; s < EINK_NSLOTS; s++)
			for (int ti = 0; ti < 32 && wf.block[s]; ti++) {
				const u8 *f;
				int n, r = eink_wf_table(&wf, s, ti, &f, &n);

				if (r == 0)
					printf("%d %d %d\n", s, ti, n);
				else if (r != EINK_ENOENT)
					printf("%d %d error %d\n", s, ti, r);
			}
		return 0;
	}
	if (argc == 4 && !strcmp(argv[1], "panel")) {
		load_wf(&wf, argv[2]);
		printf("%d\n", eink_wf_panel(&wf, argv[3]));
		return 0;
	}
	if (argc == 4 && !strcmp(argv[1], "range")) {
		load_wf(&wf, argv[2]);
		printf("%d\n", eink_temp_range(&wf, atoi(argv[3])));
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "mode")) {
		printf("%d\n", eink_mode_slot((u32)strtoul(argv[2], NULL, 0)));
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "template")) {
		static u8 ctrl[EINK_FW * EINK_FH];

		eink_template(&eink_b6_timing, ctrl);
		spit(argv[2], ctrl, sizeof(ctrl));
		return 0;
	}
	if (argc == 4 && !strcmp(argv[1], "rotate")) {
		u8 *s = image(argv[2]), *l = malloc((size_t)EINK_LW * EINK_LH);

		eink_screen_to_layer(l, s);
		spit(argv[3], l, (size_t)EINK_LW * EINK_LH);
		return 0;
	}
	if ((argc == 8 || argc == 12) && !strcmp(argv[1], "frames")) {
		static u8 ctrl[EINK_FW * EINK_FH];
		struct eink_rect area, *ap = NULL;
		const u8 *tab;
		int n, r;
		u8 *old = image(argv[5]), *img = image(argv[6]), *out;
		u16 *idx = calloc((size_t)EINK_LW * EINK_LH, sizeof(*idx));
		FILE *f;

		load_wf(&wf, argv[2]);
		r = eink_wf_table(&wf, atoi(argv[3]), atoi(argv[4]), &tab, &n);
		if (r) {
			fprintf(stderr, "table error %d\n", r);
			return 1;
		}
		if (argc == 12) {
			area = (struct eink_rect){ atoi(argv[8]), atoi(argv[9]), atoi(argv[10]), atoi(argv[11]) };
			if (!eink_rect_valid(&area)) {
				fprintf(stderr, "invalid area\n");
				return 1;
			}
			ap = &area;
		}
		for (size_t i = 0; i < (size_t)EINK_LW * EINK_LH; i++)
			old[i] &= 0xf0;			/* "last" keeps 16 levels */
		eink_template(&eink_b6_timing, ctrl);
		eink_index(idx, old, img, ap);
		out = malloc(EINK_FRAME_SIZE);
		f = fopen(argv[7], "wb");
		if (!f || !out || !idx) {
			perror(argv[7]);
			return 2;
		}
		int fast = getenv("EINK_FAST") != NULL;

		if (fast && out) {
			/* dirty every drive byte with a full-screen frame first: stale data must be overwritten */
			eink_frame_init(out, ctrl);
			eink_frame_rows(out, tab + (size_t)(n - 1) * EINK_TAB, idx, NULL, 0, EINK_LH);
		}
		for (int i = 0; i < n; i++) {
			if (fast)
				eink_frame_rows(out, tab + (size_t)i * EINK_TAB, idx, ap, 0, EINK_LH);
			else
				eink_frame(out, ctrl, tab + (size_t)i * EINK_TAB, idx, ap);
			if (fwrite(out, 1, EINK_FRAME_SIZE, f) != EINK_FRAME_SIZE) {
				perror(argv[7]);
				return 2;
			}
		}
		if (fclose(f)) {
			perror(argv[7]);
			return 2;
		}
		printf("frames %d last %016llx\n", n, eink_fnv64(old, (unsigned long)EINK_LW * EINK_LH));
		return 0;
	}
	fprintf(stderr, "usage: see the header of eink_host.c\n");
	return 2;
}
