/*
 * evdump: print input events from all /dev/input/event* for a fixed time.
 * Output per event: seconds, device name, type, code, value (EV_SYN omitted unless -s).
 * Usage: evdump [-t seconds] [-s]      (default 20 s)
 * Build: aarch64-linux-gnu-gcc -static -Os -o evdump evdump.c
 */
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MAXDEV 16

static const char *tname(int t)
{
	switch (t) {
	case EV_SYN: return "SYN";
	case EV_KEY: return "KEY";
	case EV_REL: return "REL";
	case EV_ABS: return "ABS";
	case EV_MSC: return "MSC";
	case EV_SW: return "SW";
	default: return "?";
	}
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	double secs = 20;
	int syn = 0, c, n = 0;
	char names[MAXDEV][64];
	struct pollfd pfd[MAXDEV];
	glob_t g;

	while ((c = getopt(argc, argv, "t:s")) != -1) {
		if (c == 't') secs = atof(optarg);
		else if (c == 's') syn = 1;
		else return 2;
	}
	if (glob("/dev/input/event*", 0, NULL, &g) != 0) { fprintf(stderr, "no input devices\n"); return 1; }
	for (size_t i = 0; i < g.gl_pathc && n < MAXDEV; i++) {
		int fd = open(g.gl_pathv[i], O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) { perror(g.gl_pathv[i]); continue; }
		if (ioctl(fd, EVIOCGNAME(sizeof(names[n])), names[n]) < 0)
			snprintf(names[n], sizeof(names[n]), "%s", g.gl_pathv[i]);
		printf("listening: %s = %s\n", g.gl_pathv[i], names[n]);
		pfd[n].fd = fd;
		pfd[n].events = POLLIN;
		n++;
	}
	fflush(stdout);
	double t0 = now(), end = t0 + secs;
	while (now() < end) {
		int r = poll(pfd, n, 200);
		if (r <= 0) continue;
		for (int i = 0; i < n; i++) {
			if (!(pfd[i].revents & POLLIN)) continue;
			struct input_event ev[64];
			ssize_t len = read(pfd[i].fd, ev, sizeof(ev));
			for (ssize_t k = 0; k < len / (ssize_t)sizeof(ev[0]); k++) {
				if (ev[k].type == EV_SYN && !syn) continue;
				printf("%7.3f %-14s %-3s code=%-4u value=%d\n", now() - t0, names[i],
				       tname(ev[k].type), ev[k].code, ev[k].value);
			}
		}
		fflush(stdout);
	}
	printf("done (%.0f s)\n", secs);
	return 0;
}
