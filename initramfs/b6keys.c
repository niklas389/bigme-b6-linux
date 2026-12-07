/*
 * b6keys: rescue key for our Linux on the B6. Holding the power button for -t ms (default 3000,
 * well below the ~10 s PMIC hard reset) runs a command, by default /bin/reboot-bootloader
 * (LK fastboot). Works without a USB host.
 *
 * Optionally a short press (released within -S ms, default 1000) runs another command in the
 * background (-s; Alpine: b6-power-key, sleep), and holding for -m ms runs -M in the background while
 * the key is still down (Alpine: the power menu at 1.5 s); a release after that runs nothing, holding
 * on still reaches -t.
 *
 * Usage: b6keys [-t ms] [-d /dev/input/eventN] [-n name] [-x command] [-s command [-S ms]]
 *               [-M command -m ms]
 *        b6keys -q CODE [-t ms] [-d dev] [-n name]
 *   -d  input device (default: the one whose name is -n, default "mtk-pmic-keys")
 *   -x  command run via /bin/sh -c (default /bin/reboot-bootloader)
 *   -s  command run via /bin/sh -c, detached, on a short press; b6keys keeps running
 *   -q  query: exit 0 if key CODE is held now or pressed within -t ms, else 1 (init uses it to
 *       stay in the RAM system when a soft key is held at boot)
 * Build: aarch64-linux-gnu-gcc -static -Os -o b6keys b6keys.c
 */
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define NBITS(x) (((x) + 8 * sizeof(long) - 1) / (8 * sizeof(long)))

static long long now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* run cmd via /bin/sh -c, detached (no zombies: SIGCHLD is ignored with SA_NOCLDWAIT) */
static void spawn(const char *cmd, int fd)
{
	pid_t pid = fork();
	if (pid == 0) {
		close(fd);
		signal(SIGCHLD, SIG_DFL);   /* SIG_IGN survives exec: sh would lose exit codes */
		setsid();
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	if (pid < 0) perror("b6keys: fork");
}

static int find_device(const char *name)
{
	glob_t g;
	if (glob("/dev/input/event*", 0, NULL, &g) != 0) return -1;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		char n[64] = "";
		int fd = open(g.gl_pathv[i], O_RDONLY | O_CLOEXEC);
		if (fd < 0) continue;
		if (ioctl(fd, EVIOCGNAME(sizeof n - 1), n) >= 0 && !strcmp(n, name)) {
			globfree(&g);
			return fd;
		}
		close(fd);
	}
	globfree(&g);
	return -1;
}

int main(int argc, char **argv)
{
	int hold_ms = 3000, short_ms = 1000, menu_ms = 1500, c, fd = -1, query = -1;
	const char *dev = NULL, *name = "mtk-pmic-keys", *cmd = "/bin/reboot-bootloader", *short_cmd = NULL,
		   *menu_cmd = NULL;
	while ((c = getopt(argc, argv, "t:d:n:x:q:s:S:m:M:")) != -1) {
		switch (c) {
		case 't': hold_ms = atoi(optarg); break;
		case 'd': dev = optarg; break;
		case 'n': name = optarg; break;
		case 'x': cmd = optarg; break;
		case 'q': query = atoi(optarg); break;
		case 's': short_cmd = optarg; break;
		case 'S': short_ms = atoi(optarg); break;
		case 'm': menu_ms = atoi(optarg); break;
		case 'M': menu_cmd = optarg; break;
		default:
			fprintf(stderr, "usage: b6keys [-t ms] [-d dev] [-n name] [-x command] [-s command [-S ms]] "
				"[-M command -m ms] | -q code\n");
			return 2;
		}
	}
	fd = dev ? open(dev, O_RDONLY | O_CLOEXEC) : find_device(name);
	if (fd < 0) { fprintf(stderr, "b6keys: no input device %s\n", dev ? dev : name); return 1; }
	if (query >= 0) {
		unsigned long bits[NBITS(KEY_MAX + 1)] = { 0 };
		if (query <= KEY_MAX && ioctl(fd, EVIOCGKEY(sizeof bits), bits) >= 0 &&
		    (bits[query / (8 * sizeof(long))] >> (query % (8 * sizeof(long)))) & 1)
			return 0;
		long long end = now_ms() + hold_ms;
		for (long long left; (left = end - now_ms()) > 0;) {
			struct pollfd p = { fd, POLLIN, 0 };
			if (poll(&p, 1, (int)left) <= 0) continue;
			struct input_event ev;
			if (read(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) return 1;
			if (ev.type == EV_KEY && ev.code == query && ev.value == 1) return 0;
		}
		return 1;
	}
	fprintf(stderr, "b6keys: hold power for %d ms to run: %s\n", hold_ms, cmd);
	if (short_cmd) fprintf(stderr, "b6keys: short press (< %d ms) runs: %s\n", short_ms, short_cmd);
	if (menu_cmd) fprintf(stderr, "b6keys: held %d ms runs: %s\n", menu_ms, menu_cmd);
	if (short_cmd || menu_cmd) {
		struct sigaction sa = { .sa_handler = SIG_IGN, .sa_flags = SA_NOCLDWAIT };
		sigaction(SIGCHLD, &sa, NULL);                     /* no zombies from the commands */
	}
	long long down = -1;
	int menu_done = 0;
	for (;;) {
		int timeout = down < 0 ? -1 : (int)(down + hold_ms - now_ms());
		if (down >= 0 && menu_cmd && !menu_done) {
			int tm = (int)(down + menu_ms - now_ms());
			if (tm <= 0) {
				fprintf(stderr, "b6keys: power held %d ms, running %s\n", menu_ms, menu_cmd);
				spawn(menu_cmd, fd);
				menu_done = 1;
			} else if (tm < timeout) {
				timeout = tm;
			}
		}
		if (down >= 0 && timeout <= 0) {
			fprintf(stderr, "b6keys: power held %d ms, running %s\n", hold_ms, cmd);
			fflush(stderr);
			sync();
			execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
			perror("b6keys: exec");
			return 1;
		}
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, timeout) < 0) continue;
		if (!(p.revents & POLLIN)) {
			if (p.revents & (POLLHUP | POLLERR)) return 1;
			continue;
		}
		struct input_event ev;
		ssize_t n = read(fd, &ev, sizeof ev);
		if (n == 0) return 0;
		if (n != (ssize_t)sizeof ev) continue;
		if (ev.type == EV_KEY && ev.code == KEY_POWER) {
			if (ev.value == 1) {
				down = now_ms();
				menu_done = 0;
			} else if (ev.value == 0) {
				if (short_cmd && down >= 0 && !menu_done && now_ms() - down < short_ms)
					spawn(short_cmd, fd);
				down = -1;
			}
		}
	}
}
