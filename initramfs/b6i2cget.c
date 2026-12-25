/*
 * b6i2cget: read-only I2C register dump for the B6 (SMBus "read byte data" only, no write path).
 *
 * Usage: b6i2cget BUS ADDR FIRST [COUNT]      numbers decimal or 0x-hex; COUNT default 1, max 256
 * Prints "0xRR: 0xVV" per register ("0xRR: error <errno text>" when a read fails).
 * Uses I2C_SLAVE_FORCE, so it also reads devices a kernel driver has bound (reads only).
 *
 * Refuses the display/EPD bus: the adapter whose controller is at 0x11008000 (stock i2c1: ICN6211, TPS65185,
 * SYV776A), found via /sys/bus/i2c/devices/i2c-N/.. (bus numbers differ between kernels), and when that cannot
 * be checked; and the EPD PMIC addresses 0x68 (TPS65185) and 0x62 (SYV776A) on every bus (docs/safety.md:
 * never drive the EPD PMIC from userspace). B6I2C_DEVDIR / B6I2C_SYSDIR override /dev and
 * /sys/bus/i2c/devices (self-test). Exit: 0 ok, 1 open/ioctl failure, 2 usage or refused.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int num(const char *s, long max, long *out)
{
	char *end;
	long v;
	errno = 0;
	v = strtol(s, &end, 0);
	if (errno || end == s || *end || v < 0 || v > max)
		return -1;
	*out = v;
	return 0;
}

/* 1 when bus N is the display/EPD controller (0x11008000) or its controller cannot be determined */
static int display_bus(long bus)
{
	const char *sys = getenv("B6I2C_SYSDIR");
	char path[256], real[PATH_MAX];		/* realpath writes up to PATH_MAX */
	snprintf(path, sizeof(path), "%s/i2c-%ld/..", sys ? sys : "/sys/bus/i2c/devices", bus);
	if (!realpath(path, real))
		return 1;
	return strstr(real, "11008000") != NULL;
}

static int read_byte(int fd, unsigned char reg, unsigned char *val)
{
	union i2c_smbus_data data;
	struct i2c_smbus_ioctl_data args = {
		.read_write = I2C_SMBUS_READ,
		.command = reg,
		.size = I2C_SMBUS_BYTE_DATA,
		.data = &data,
	};
	if (ioctl(fd, I2C_SMBUS, &args) < 0)
		return -1;
	*val = data.byte;
	return 0;
}

int main(int argc, char **argv)
{
	long bus, addr, first, count = 1, i;
	const char *dir = getenv("B6I2C_DEVDIR");
	char path[256];
	int fd;

	if (argc < 4 || argc > 5 || num(argv[1], 255, &bus) || num(argv[2], 0x7f, &addr) ||
	    num(argv[3], 0xff, &first) || (argc == 5 && num(argv[4], 256, &count)) || count < 1 ||
	    first + count > 256) {
		fprintf(stderr, "usage: b6i2cget BUS ADDR FIRST [COUNT]\n");
		return 2;
	}
	if (addr == 0x68 || addr == 0x62 || display_bus(bus)) {
		fprintf(stderr, "b6i2cget: refused (display/EPD bus, EPD PMIC address, or bus unknown)\n");
		return 2;
	}
	snprintf(path, sizeof(path), "%s/i2c-%ld", dir ? dir : "/dev", bus);
	fd = open(path, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "b6i2cget: %s: %s\n", path, strerror(errno));
		return 1;
	}
	if (ioctl(fd, I2C_SLAVE_FORCE, addr) < 0) {
		fprintf(stderr, "b6i2cget: I2C_SLAVE_FORCE 0x%02lx: %s\n", addr, strerror(errno));
		close(fd);
		return 1;
	}
	for (i = first; i < first + count; i++) {
		unsigned char v;
		if (read_byte(fd, (unsigned char)i, &v))
			printf("0x%02lx: error %s\n", i, strerror(errno));
		else
			printf("0x%02lx: 0x%02x\n", i, v);
	}
	close(fd);
	return 0;
}
