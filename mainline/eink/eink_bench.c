// SPDX-License-Identifier: GPL-2.0-only
/*
 * Generation benchmark for the e-ink core (docs/eink-engine.md, E4 input): per-frame time of eink_frame (E0 path)
 * and of eink_frame_rows split over 1..4 threads, for a full-screen GC16 update white -> ramp16.
 * Runs on the device as a normal user-space program (V1 or mainline; same CPU cores); only reads the waveform.
 *
 *   eink_bench WAVEFORM [TEMP_INDEX]     prints us per frame (mean, max) per variant and a check FNV
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "eink_core.h"

#define PIXELS ((size_t)EINK_LW * EINK_LH)

struct job {
	u8 *out;
	const u8 *tab;
	const u16 *idx;
	int r0, r1;
	pthread_barrier_t *start, *done;
	int frames;
	const u8 *tabs;
};

static long long now_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void *worker(void *arg)
{
	struct job *j = arg;

	for (int f = 0; f < j->frames; f++) {
		pthread_barrier_wait(j->start);
		eink_frame_rows(j->out, j->tabs + (size_t)f * EINK_TAB, j->idx, NULL, j->r0, j->r1);
		pthread_barrier_wait(j->done);
	}
	return NULL;
}

int main(int argc, char **argv)
{
	struct eink_wf wf;
	const u8 *tabs;
	int n, ti = argc > 2 ? atoi(argv[2]) : 8;
	FILE *f;
	static u8 ctrl[EINK_FW * EINK_FH];

	if (argc < 2) {
		fprintf(stderr, "usage: eink_bench WAVEFORM [TEMP_INDEX]\n");
		return 2;
	}
	f = fopen(argv[1], "rb");
	u8 *data = malloc(16 << 20);
	size_t len = f && data ? fread(data, 1, 16 << 20, f) : 0;

	if (!len || eink_wf_parse(&wf, data, (u32)len) || eink_wf_table(&wf, EINK_GC16, ti, &tabs, &n)) {
		fprintf(stderr, "waveform/table error\n");
		return 1;
	}
	u8 *old = malloc(PIXELS), *img = malloc(PIXELS), *out = malloc(EINK_FRAME_SIZE);
	u8 *out2 = malloc(EINK_FRAME_SIZE);
	u16 *idx = malloc(PIXELS * 2);

	memset(old, 0xf0, PIXELS);
	for (int y = 0; y < EINK_LH; y++)
		memset(img + (size_t)y * EINK_LW, ((EINK_LH - 1 - y) * 16 / EINK_LH) * 17, EINK_LW);
	eink_index(idx, old, img, NULL);
	eink_template(&eink_b6_timing, ctrl);

	/* E0 path */
	long long sum = 0, max = 0;
	unsigned long long h1 = EINK_FNV_INIT, h2 = EINK_FNV_INIT;

	for (int i = 0; i < n; i++) {
		long long t0 = now_ns(), d;

		eink_frame(out, ctrl, tabs + (size_t)i * EINK_TAB, idx, NULL);
		d = now_ns() - t0;
		sum += d;
		max = d > max ? d : max;
		h1 = eink_fnv64_add(h1, out, EINK_FRAME_SIZE);
	}
	printf("eink_frame      1 thread : %6lld us mean, %6lld us max (%d frames)\n", sum / n / 1000, max / 1000, n);

	for (int th = 1; th <= 4; th++) {
		pthread_barrier_t start, done;
		pthread_t t[4];
		struct job j[4];

		eink_frame_init(out2, ctrl);
		pthread_barrier_init(&start, NULL, th + 1);
		pthread_barrier_init(&done, NULL, th + 1);
		for (int k = 0; k < th; k++) {
			j[k] = (struct job){ out2, NULL, idx, EINK_LH * k / th, EINK_LH * (k + 1) / th, &start, &done, n,
					     tabs };
			pthread_create(&t[k], NULL, worker, &j[k]);
		}
		sum = max = 0;
		h2 = EINK_FNV_INIT;
		for (int i = 0; i < n; i++) {
			long long t0 = now_ns(), d;

			pthread_barrier_wait(&start);
			pthread_barrier_wait(&done);
			d = now_ns() - t0;
			sum += d;
			max = d > max ? d : max;
			h2 = eink_fnv64_add(h2, out2, EINK_FRAME_SIZE);
		}
		for (int k = 0; k < th; k++)
			pthread_join(t[k], NULL);
		printf("eink_frame_rows %d thread%s: %6lld us mean, %6lld us max, output %s\n", th, th > 1 ? "s" : " ",
		       sum / n / 1000, max / 1000, h2 == h1 ? "identical" : "DIFFERS");
	}
	return 0;
}
