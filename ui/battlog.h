/*
 * Battery history analysis for the Settings app's "Sleep and power" page (header-only;
 * docs/settings-app.md step 5). Reads the log of rootfs/overlay/usr/local/sbin/b6-battlog:
 * lines "EPOCH CAPACITY STATUS STATE" (STATUS from sysfs with spaces as _, STATE awake|asleep;
 * "asleep" is written when a sleep starts, "awake" when it ends and every 5 min while awake).
 * Self-test: tools/tests/test_battlog.py.
 */
#ifndef B6_BATTLOG_H
#define B6_BATTLOG_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BATT_AWAKE_GAP (20 * 60)     /* awake samples further apart: device off or logger stopped */
#define BATT_MIN_SPAN (30 * 60)      /* less time than this in a state: no rate shown */
#define BATT_ZERO_SPAN (4 * 3600)    /* no drop at all in less time than this: no rate either (1 % steps, asleep
				      * about 0.3 % per hour: "0.0 %" would be the step size, not the drain) */

struct batt_rec {
	long t;
	int cap;
	int charging;                /* on a charger: Charging or Full */
	int asleep;
};

struct batt_usage {
	double awake_ph, asleep_ph;  /* % per hour; < 0: not enough data */
	long awake_s, asleep_s;      /* time counted */
	long last_charge;            /* time of the last sample on a charger; 0 = none in the log */
	int charging_now;            /* the last sample is on a charger */
};

static inline void batt_rev(struct batt_rec *r, int i, int j)
{
	for (; i < j; i++, j--) { struct batt_rec x = r[i]; r[i] = r[j]; r[j] = x; }
}

/* The last max records of the log into r (oldest first); returns the count. */
static inline int batt_read(const char *path, struct batt_rec *r, int max)
{
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	char l[160], st[64], state[16];
	int n = 0, start = 0;                /* ring buffer: r[start] is the oldest once full */
	long t;
	int cap;
	while (fgets(l, sizeof l, f)) {
		if (sscanf(l, "%ld %d %63s %15s", &t, &cap, st, state) != 4 || cap < 0 || cap > 100) continue;
		struct batt_rec x = { t, cap, !strcmp(st, "Charging") || !strcmp(st, "Full"), !strcmp(state, "asleep") };
		if (n < max) r[n++] = x;
		else { r[start] = x; start = (start + 1) % max; }
	}
	fclose(f);
	if (start) {                          /* rotate to oldest first: three reversals */
		batt_rev(r, 0, start - 1);
		batt_rev(r, start, max - 1);
		batt_rev(r, 0, max - 1);
	}
	return n;
}

static inline double batt_rate(long drop, long s)
{
	if (s < BATT_MIN_SPAN || (!drop && s < BATT_ZERO_SPAN)) return -1;
	return drop * 3600.0 / (double)s;
}

/* Drain per hour awake and asleep over the intervals that start within [now - window, now]. An
 * interval from an "asleep" sample to the next sample is sleep; awake intervals longer than
 * BATT_AWAKE_GAP are left out (device off), as are intervals on a charger or with a rise. */
static inline void batt_usage(const struct batt_rec *r, int n, long now, long window, struct batt_usage *u)
{
	long drop_a = 0, drop_s = 0;
	memset(u, 0, sizeof *u);
	for (int i = 1; i < n; i++) {
		const struct batt_rec *a = &r[i - 1], *b = &r[i];
		if (a->t < now - window || a->charging || b->charging) continue;
		long dt = b->t - a->t;
		int drop = a->cap - b->cap;
		if (dt <= 0 || drop < 0) continue;
		if (a->asleep) { u->asleep_s += dt; drop_s += drop; }
		else if (dt <= BATT_AWAKE_GAP) { u->awake_s += dt; drop_a += drop; }
	}
	u->awake_ph = batt_rate(drop_a, u->awake_s);
	u->asleep_ph = batt_rate(drop_s, u->asleep_s);
	for (int i = n - 1; i >= 0; i--)
		if (r[i].charging) { u->last_charge = r[i].t; break; }
	u->charging_now = n > 0 && r[n - 1].charging;
}

/* Capacity at npts evenly spaced times from now - window to now (step: the last sample at or before
 * each time); `none` where there is no sample yet. */
static inline void batt_series(const struct batt_rec *r, int n, long now, long window, int npts, int32_t *out,
			       int32_t none)
{
	int i = 0;
	for (int k = 0; k < npts; k++) {
		long at = now - window + (npts > 1 ? window * k / (npts - 1) : window);
		while (i < n && r[i].t <= at) i++;
		out[k] = i > 0 ? r[i - 1].cap : none;
	}
}

/* "5 h 20 min", "2 d 3 h", "12 min" */
static inline void batt_ago(long s, char *out, size_t n)
{
	if (s < 0) s = 0;
	if (s >= 86400) snprintf(out, n, "%ld d %ld h", s / 86400, s % 86400 / 3600);
	else if (s >= 3600) snprintf(out, n, "%ld h %ld min", s / 3600, s % 3600 / 60);
	else snprintf(out, n, "%ld min", s / 60);
}

#endif
