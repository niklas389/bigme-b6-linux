/*
 * einkd client interface: a shared portrait canvas (8-bit gray, 0 = black, 255 = white, row pitch
 * EINKD_W) plus a datagram socket for update requests. Draw into the canvas, then call
 * einkd_send(EINKD_OP_UPDATE, mode, x, y, w, h). Coordinates are canvas pixels, origin top-left
 * with the soft keys at the bottom; w = h = 0 means the whole screen.
 * Paths can be overridden with the environment variables EINKD_CANVAS and EINKD_SOCK.
 */
#ifndef EINKD_CLIENT_H
#define EINKD_CLIENT_H
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define EINKD_W 1072
#define EINKD_H 1448
#define EINKD_CANVAS_DEFAULT "/dev/shm/einkd.canvas"
#define EINKD_SOCK_DEFAULT   "/run/einkd.sock"
#define EINKD_MAGIC 0x314b4945u        /* "EIK1" */

enum { EINKD_OP_UPDATE = 1, EINKD_OP_PROFILE = 2, EINKD_OP_CLEAN = 3 };

/* Update modes. auto = the active profile's mode. Mapping to the driver: docs/eink-driver.md. */
enum { EINKD_AUTO = 0, EINKD_FAST, EINKD_EXTREME, EINKD_HD, EINKD_REGAL, EINKD_GC16, EINKD_NMODES };
static const char *const einkd_mode_names[EINKD_NMODES] = {
	"auto", "fast", "extreme", "hd", "regal", "gc16" };

/* Profiles after Bigme's presets: Default = fast, Magazine = hd, Comic = regal, Video = extreme. */
enum { EINKD_PROF_DEFAULT = 0, EINKD_PROF_MAGAZINE, EINKD_PROF_COMIC, EINKD_PROF_VIDEO, EINKD_NPROFILES };
static const char *const einkd_profile_names[EINKD_NPROFILES] = {
	"default", "magazine", "comic", "video" };

struct einkd_msg {
	uint32_t magic;
	uint16_t op, arg;              /* arg: mode (UPDATE) or profile (PROFILE) */
	uint16_t x, y, w, h;
};

static inline const char *einkd_path(const char *env, const char *def)
{
	const char *p = getenv(env);
	return p && *p ? p : def;
}

static inline int einkd_lookup(const char *const *names, int n, const char *s)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(names[i], s))
			return i;
	return -1;
}

/* Map the canvas; create = 1 creates or resizes the file (daemon). NULL on error. */
static inline uint8_t *einkd_canvas_map(int create)
{
	int fd = open(einkd_path("EINKD_CANVAS", EINKD_CANVAS_DEFAULT),
		      O_RDWR | O_CLOEXEC | (create ? O_CREAT : 0), 0666);
	if (fd < 0)
		return NULL;
	if (create && ftruncate(fd, (off_t)EINKD_W * EINKD_H) < 0) {
		close(fd);
		return NULL;
	}
	void *p = mmap(NULL, (size_t)EINKD_W * EINKD_H, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	return p == MAP_FAILED ? NULL : (uint8_t *)p;
}

/* Send one request; returns 0 on success. No reply: the daemon logs errors itself. */
static inline int einkd_send(int op, int arg, int x, int y, int w, int h)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strncpy(a.sun_path, einkd_path("EINKD_SOCK", EINKD_SOCK_DEFAULT), sizeof(a.sun_path) - 1);
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0)
		return -1;
	struct einkd_msg m = { EINKD_MAGIC, (uint16_t)op, (uint16_t)arg,
			       (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
	int r = sendto(s, &m, sizeof m, 0, (struct sockaddr *)&a, sizeof a) == (ssize_t)sizeof m ? 0 : -1;
	close(s);
	return r;
}

#endif
