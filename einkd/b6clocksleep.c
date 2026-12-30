/*
 * b6-clocksleep: the system sleeps of the clock on the sleep screen, one a minute, without a shell in between.
 *
 * Called by b6-suspend (rootfs/overlay/usr/local/sbin/b6-suspend, sleep_loop) in place of its own "suspend once" while
 * einkd shows the clock and no USB power is connected. Repeats: RTC alarm at the next full minute, suspend, new time
 * to einkd (EINKD_CTL_SLEEP_CLOCK), as long as every wake is the clock's alarm and nothing else. b6-suspend did the same
 * with about 25 processes a minute (0.35 s; docs/power-mainline.md "Clock wake"). Anything else is left to b6-suspend,
 * which then finds the files of its own suspend: $RUN/b6-suspend.irqs (interrupt counts before the last sleep),
 * .usb (0), .asleep, .clock (the minute shown).
 *
 * Exit status: 0 the system slept and woke, not (only) for the clock, or something needs b6-suspend's attention;
 * 1 the last suspend attempt was refused or aborted; 3 cancelled ($RUN/b6-suspend.cancel) before a suspend;
 * 2 not possible here (nothing done). Standard output: the number of sleeps.
 *
 * The rules are b6-suspend's: the wakeup_count handshake; .asleep exists from the last check until the suspend call
 * has returned; the kernel's file system sync only before every SYNC_EVERY-th sleep.
 *
 * Environment: WAKE_ON (names of interrupts of a wanted wake), B6_SYS, B6_RUN, B6_INTERRUPTS as b6-suspend, EINKD_SOCK.
 * Tests: B6_CLOCK_NOW = file with the seconds since the epoch; tools/b6_clockcost.sh: B6_CLOCK_PERIOD = seconds of a
 * "minute", B6_CLOCK_FAKE = file einkd reads its time from (EINKD_CLOCK_FILE), B6_CLOCK_MAX = sleeps, then cancel,
 * B6_CLOCK_TICKS = file that gets a line "uptime charge_counter" at every new minute.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "einkd.h"
#include "einkd_client.h"

#define SYNC_EVERY 360           /* 6 h: nothing is written in between, and the sync alone wakes the eMMC (0.16 s) */
#define BATTERY_EVERY 10
#define ABORT_TRIES 3             /* attempts aborted by a kernel wakeup event that is none of b6-suspend's wake sources */
#define EARLY_S 3                /* less than this to the minute: waited for awake */
#define MAXIRQ 512

struct irq { int nr; unsigned long long n; char name[40]; };
struct irqs { int n; struct irq v[MAXIRQ]; };

static char sysd[128] = "/sys", rund[128] = "/run", irqf[160] = "/proc/interrupts";
static int period = 60;

static const char *env(const char *k, const char *d) { const char *v = getenv(k); return v && *v ? v : d; }

static int rd(const char *path, char *buf, size_t n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t r = fd < 0 ? -1 : read(fd, buf, n - 1);
	int e = errno;
	if (fd >= 0) close(fd);
	errno = e;
	buf[r > 0 ? r : 0] = 0;
	if (r > 0 && buf[r - 1] == '\n') buf[r - 1] = 0;
	return r < 0 ? -1 : 0;
}

static int wr(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	ssize_t r = write(fd, text, strlen(text));
	int e = errno;
	close(fd);
	errno = e;
	return r < 0 ? -1 : 0;
}

static char *in(char *b, size_t n, const char *dir, const char *f) { snprintf(b, n, "%s/%s", dir, f); return b; }
static int sys_rd(const char *f, char *buf, size_t n) { char p[256]; return rd(in(p, sizeof p, sysd, f), buf, n); }
static int sys_wr(const char *f, const char *t) { char p[256]; return wr(in(p, sizeof p, sysd, f), t); }
static int run_has(const char *f) { char p[256]; return !access(in(p, sizeof p, rund, f), F_OK); }
static void run_rm(const char *f) { char p[256]; unlink(in(p, sizeof p, rund, f)); }
static int run_wr(const char *f, const char *t)
{
	char p[256];
	int fd = open(in(p, sizeof p, rund, f), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return -1;
	int r = write(fd, t, strlen(t)) < 0 ? -1 : 0;
	close(fd);
	return r;
}

/* Numbered lines of /proc/interrupts: number, count over all CPUs, last word (as b6-suspend's irq_counts) */
static void irq_read(struct irqs *q)
{
	char line[1024];
	FILE *f = fopen(irqf, "re");
	q->n = 0;
	while (f && fgets(line, sizeof line, f) && q->n < MAXIRQ) {
		char *p = line, *e;
		long nr = strtol(p, &e, 10);
		if (e == p || *e != ':') continue;
		struct irq *i = &q->v[q->n++];
		i->nr = (int)nr;
		i->n = 0;
		for (p = e + 1;; p = e) {
			while (*p == ' ' || *p == '\t') p++;
			unsigned long long v = strtoull(p, &e, 10);
			if (e == p || (*e && !isspace((unsigned char)*e))) break;
			i->n += v;
		}
		char *w = line + strlen(line);
		while (w > line && isspace((unsigned char)w[-1])) *--w = 0;
		while (w > line && !isspace((unsigned char)w[-1])) w--;
		snprintf(i->name, sizeof i->name, "%.*s", (int)sizeof i->name - 1, w);
	}
	if (f) fclose(f);
}

static void irq_save(const struct irqs *q)
{
	char p[256];
	FILE *f = fopen(in(p, sizeof p, rund, "b6-suspend.irqs"), "we");
	for (int i = 0; f && i < q->n; i++) fprintf(f, "%d %llu %s\n", q->v[i].nr, q->v[i].n, q->v[i].name);
	if (f) fclose(f);
}

/* Did one of the interrupts whose name contains a word of `words` fire between a and b? */
static int fired(const struct irqs *a, const struct irqs *b, const char *words)
{
	char w[256];
	for (int i = 0; i < b->n; i++) {
		int k = 0;
		while (k < a->n && a->v[k].nr != b->v[i].nr) k++;
		if (k == a->n || b->v[i].n <= a->v[k].n) continue;
		snprintf(w, sizeof w, "%s", words);
		for (char *s = NULL, *t = strtok_r(w, " \t", &s); t; t = strtok_r(NULL, " \t", &s))
			if (strstr(b->v[i].name, t)) return 1;
	}
	return 0;
}

static char usb_path[256];             /* online file of the USB supply (one on this reader) */

static int usb_online(void)
{
	char b[16];
	return usb_path[0] && !rd(usb_path, b, sizeof b) && b[0] == '1';
}

/* b6-suspend's battery_empty, a little wider (3 %): the decision stays there */
static int battery_low(void)
{
	char b[32];
	if (sys_rd("class/power_supply/battery/capacity", b, sizeof b) || !b[0]) return 0;
	if (atoi(b) <= 3) return 1;
	if (sys_rd("class/power_supply/battery/voltage_now", b, sizeof b)) return 0;
	return atol(b) > 0 && atol(b) < 3460000;
}

static time_t now_s(void)
{
	static const char *file;
	char b[32];
	if (!file) file = env("B6_CLOCK_NOW", "");
	if (*file && !rd(file, b, sizeof b)) return (time_t)atoll(b);
	return time(NULL);
}

static void nap_ms(int ms) { struct timespec t = { ms / 1000, ms % 1000 * 1000000L }; nanosleep(&t, NULL); }

static void on_alarm(int s) { (void)s; }

/* wakeup_count: reading blocks while a wakeup event is in progress; at most 3 s */
static int count_read(char *b, size_t n)
{
	alarm(3);
	int r = sys_rd("power/wakeup_count", b, n);
	alarm(0);
	return r || !b[0] ? -1 : 0;
}

static struct einkd_conn conn = { .fd = -1 };

/* The time to einkd: the reply comes when the panel is done and its output off. 0 = shown */
static int tick(void)
{
	struct einkd_ctl_reply r;
	for (int k = 0; k < 2; k++) {
		if (conn.fd < 0 && einkd_connect(&conn, EINKD_ROLE_CONTROL, 0, "b6-clocksleep") < 0) return -1;
		int st = einkd_ctl(&conn, EINKD_CTL_SLEEP_CLOCK, 1, &r, 6000);
		if (st >= 0) return st;
		einkd_close(&conn);         /* einkd was restarted: once more */
	}
	return -1;
}

static void hhmm(time_t t, char b[8])
{
	struct tm tm;
	localtime_r(&t, &tm);
	strftime(b, 8, "%H%M", &tm);
}

static void note(void)                    /* measurements: a line per minute */
{
	const char *f = env("B6_CLOCK_TICKS", "");
	char up[64], cc[32];
	FILE *o = *f && !rd("/proc/uptime", up, sizeof up) &&
		  !sys_rd("class/power_supply/battery/charge_counter", cc, sizeof cc) ? fopen(f, "ae") : NULL;
	if (!o) return;
	fprintf(o, "%.*s %s\n", (int)strcspn(up, " "), up, cc);
	fclose(o);
}

int main(void)
{
	static struct irqs a, b;
	char buf[64], cnt[32];
	const char *fake = env("B6_CLOCK_FAKE", "");
	int n = 0, rc = 0, max = atoi(env("B6_CLOCK_MAX", "0")), sync_on = -1;

	snprintf(sysd, sizeof sysd, "%s", env("B6_SYS", "/sys"));
	snprintf(rund, sizeof rund, "%s", env("B6_RUN", "/run"));
	snprintf(irqf, sizeof irqf, "%s", env("B6_INTERRUPTS", "/proc/interrupts"));
	if (atoi(env("B6_CLOCK_PERIOD", "0")) >= 5) period = atoi(env("B6_CLOCK_PERIOD", "0"));
	char wake[256];
	snprintf(wake, sizeof wake, "%s cover hall mt6370 charger type_c", env("WAKE_ON", "mtk-pmic-keys"));
	struct sigaction sa = { .sa_handler = on_alarm };   /* no SA_RESTART: the read is interrupted */
	sigaction(SIGALRM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	char p[256];
	snprintf(p, sizeof p, "%s/class/rtc/rtc0/wakealarm", sysd);
	if (access(p, W_OK)) return 2;
	const char *sup[] = { "mt6370-charger", "chg", "usb" };
	for (size_t i = 0; i < sizeof sup / sizeof *sup && !usb_path[0]; i++) {
		snprintf(usb_path, sizeof usb_path, "%s/class/power_supply/%s/online", sysd, sup[i]);
		if (access(usb_path, R_OK)) usb_path[0] = 0;
	}
	if (!usb_path[0] || usb_online()) return 2;

	/* cur = the minute on the panel (b6-suspend has just brought it up to date and noted it); -1 = not this one */
	time_t cur = now_s();
	hhmm(cur, buf);
	snprintf(p, sizeof p, "%s/b6-suspend.clock", rund);
	cur = !rd(p, cnt, sizeof cnt) && !strcmp(cnt, buf) ? cur / period : -1;
	int tries = 0;
	for (;;) {
		time_t t = now_s();
		int left = period - (int)(t % period);
		if (t / period == cur && left < EARLY_S) {
			while (now_s() / period == cur && !run_has("b6-suspend.cancel")) nap_ms(50);
			t = now_s();
			left = period - (int)(t % period);
		}
		if (t / period != cur) {
			if (*fake) { snprintf(buf, sizeof buf, "%lld\n", (long long)(t / period * 60)); wr(fake, buf); }
			if (tick()) break;             /* rc 0: b6-suspend looks at it */
			cur = t / period;
			note();
			left = period - (int)(now_s() % period);
			if (left < EARLY_S || now_s() / period != cur) continue;
		}
		if (n) {                               /* the first round's checks were b6-suspend's */
			if (usb_online() || (n % BATTERY_EVERY == 0 && battery_low())) break;
			if (!run_has("b6-consys-fault") && !sys_rd("kernel/debug/b6consys/fault", buf, sizeof buf) &&
			    strncmp(buf, "none", 4)) break;
		}
		if (max && n >= max) run_wr("b6-suspend.cancel", "");
		sys_wr("class/rtc/rtc0/wakealarm", "0");
		snprintf(buf, sizeof buf, "+%d", left);
		if (sys_wr("class/rtc/rtc0/wakealarm", buf)) { rc = 1; break; }
		int sy = n % SYNC_EVERY == 0;
		if (sy != sync_on) { sys_wr("power/sync_on_suspend", sy ? "1" : "0"); sync_on = sy; }
		irq_read(&a);
		rc = 1;
		if (count_read(cnt, sizeof cnt)) break;
		if (run_has("b6-suspend.cancel")) { rc = 3; break; }
		run_rm("b6-suspend.pressed");
		run_wr("b6-suspend.asleep", "");
		if (sys_wr("power/wakeup_count", cnt) || sys_wr("power/state", "mem")) {
			/* Aborted. The battery gauge reports a new level as a wakeup event (power_supply_changed;
			 * night of 2026-12-27: once an hour, and the reader then stayed awake for 10 minutes):
			 * again, unless a wake source fired or the key was pressed. */
			irq_read(&b);
			if (fired(&a, &b, wake) || run_has("b6-suspend.pressed") || run_has("b6-suspend.cancel") ||
			    ++tries >= ABORT_TRIES) break;
			run_rm("b6-suspend.asleep");
			nap_ms(200);
			continue;
		}
		tries = 0;
		rc = 0;
		n++;
		irq_read(&b);
		if (fired(&a, &b, wake) || run_has("b6-suspend.pressed")) break;       /* .asleep: removed by b6-suspend */
		run_rm("b6-suspend.asleep");
		if (run_has("b6-suspend.pressed")) break;                              /* came in between */
		t = now_s();
		if (t / period == cur && period - t % period > EARLY_S) break;         /* some other timed wake */
	}
	if (rc != 3) irq_save(&a);
	run_wr("b6-suspend.usb", "0\n");
	if (cur >= 0) {                        /* for b6-suspend: the minute the panel shows */
		hhmm(cur * period, buf);
		run_wr("b6-suspend.clock", buf);
	}
	sys_wr("power/sync_on_suspend", "1");
	if (conn.fd >= 0) einkd_close(&conn);
	printf("%d\n", n);
	return rc;
}
