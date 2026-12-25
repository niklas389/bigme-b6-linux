/*
 * b6vcomread: one-time read of the VCOM value stored in the TPS65185 EEPROM (mainline test init only).
 *
 * Approved exception to the EPD-PMIC rule (the owner 2026-12-08, docs/m4-display-safety.md F10): the stored value is
 * only visible after the chip reloads its registers, i.e. after SLEEP (datasheet SLVSAQ8G 8.3.1, 8.3.7.2).
 * The tool writes NOTHING to the chip; it only toggles WAKEUP (GPIO45) low -> high with PWRUP (GPIO19) low.
 *
 *   1. The adapter must be the EPD bus (controller 0x11008000); address 0x68 only.
 *   2. Pins (pinctrl debugfs): GPIO19 PWRUP = GPIO mode, output, low; GPIO45 WAKEUP = GPIO mode, output, high.
 *   3. Chip in STANDBY with all rails off: ENABLE bit 7 (ACTIVE) = 0 and PG (0x0f) = 0. Else abort.
 *   4. Register dump, WAKEUP low 300 ms (SLEEP: registers reset, NVM reloaded at wake), high, 50 ms.
 *   5. Register dump again; GPIO19 still low. Markers written by LK (ENABLE, UPSEQ0, UPSEQ1, DWNSEQ1) must now read
 *      their reset values 0x00/0xe4/0x55/0xe0: only then the VCOM read comes from the EEPROM. (VADJ reads 0x03
 *      before and after, not the documented 0x23: not used as a marker; run 2026-12-08.)
 * Run once on 2026-12-08 (work/device/vcom-read-1/); not built into the initramfs any more.
 * INT1/INT2 (0x07/0x08, clear on read) are not read.
 *
 * Usage: b6vcomread BUS      Exit: 0 read done, 1 I/O failure, 2 usage or refused (before any GPIO change).
 * B6VR_SYSDIR, B6VR_DEVDIR, B6VR_PINS override the sysfs/dev/debugfs paths (self-test).
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/gpio.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define ADDR 0x68
#define PIN_PWRUP 19
#define PIN_WAKEUP 45

static const unsigned char regs[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x09, 0x0a, 0x0b, 0x0c, 0x0d,
				      0x0e, 0x0f, 0x10 };
#define NREGS (sizeof(regs))

static const char *env(const char *k, const char *def)
{
	const char *v = getenv(k);
	return v ? v : def;
}

static void msleep(int ms)
{
	struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) && errno == EINTR)
		;
}

/* 1 when bus N sits under the 0x11008000 controller */
static int epd_bus(int bus)
{
	char p[PATH_MAX], real[PATH_MAX];
	snprintf(p, sizeof(p), "%s/i2c-%d", env("B6VR_SYSDIR", "/sys/bus/i2c/devices"), bus);
	if (!realpath(p, real))
		return 0;
	return strstr(real, "11008000") != NULL;
}

/* pin state from pinctrl debugfs: "%03d: mode dir out in ..." ; returns 0 and fills, or -1 */
static int pin_state(int pin, int *mode, int *dir, int *out)
{
	FILE *f = fopen(env("B6VR_PINS", "/sys/kernel/debug/pinctrl/10005000.pinctrl-pinctrl_paris/pins"), "r");
	char line[256], want[8];
	int rc = -1;
	if (!f)
		return -1;
	snprintf(want, sizeof(want), "%03d: ", pin);
	while (fgets(line, sizeof(line), f)) {
		char *s = strstr(line, want);
		if (s && (s == line || s[-1] == ' ')) {
			s += 5;
			if (s[0] >= '0' && s[0] <= '9' && (s[1] == '0' || s[1] == '1') && (s[2] == '0' || s[2] == '1')) {
				*mode = s[0] - '0';
				*dir = s[1] - '0';
				*out = s[2] - '0';
				rc = 0;
			}
			break;
		}
	}
	fclose(f);
	return rc;
}

static int pins_ok(int stage)
{
	int m, d, o;
	if (pin_state(PIN_PWRUP, &m, &d, &o) || m != 0 || d != 1 || o != 0) {
		fprintf(stderr, "b6vcomread: refused: GPIO19 PWRUP not GPIO output low (%s)\n", stage ? "after" : "before");
		return 0;
	}
	if (stage == 0 && (pin_state(PIN_WAKEUP, &m, &d, &o) || m != 0 || d != 1 || o != 1)) {
		fprintf(stderr, "b6vcomread: refused: GPIO45 WAKEUP not GPIO output high\n");
		return 0;
	}
	return 1;
}

static int rd(int fd, unsigned char reg, unsigned char *val)
{
	struct i2c_msg m[2] = { { ADDR, 0, 1, &reg }, { ADDR, I2C_M_RD, 1, val } };
	struct i2c_rdwr_ioctl_data x = { m, 2 };
	return ioctl(fd, I2C_RDWR, &x) == 2 ? 0 : -1;
}

static int dump(int fd, unsigned char *v, const char *tag)
{
	printf("%s:", tag);
	for (size_t i = 0; i < NREGS; i++) {
		if (rd(fd, regs[i], &v[i])) {
			printf("\nb6vcomread: read 0x%02x failed: %s\n", regs[i], strerror(errno));
			return -1;
		}
		printf(" %02x=%02x", regs[i], v[i]);
	}
	printf("\n");
	return 0;
}

static unsigned char get(const unsigned char *v, unsigned char reg)
{
	for (size_t i = 0; i < NREGS; i++)
		if (regs[i] == reg)
			return v[i];
	return 0;
}

static int wakeup_cycle(void)
{
	struct gpio_v2_line_request req;
	struct gpio_v2_line_values val = { 0, 1 };
	char p[PATH_MAX];
	int chip, rc = -1;

	snprintf(p, sizeof(p), "%s/gpiochip0", env("B6VR_DEVDIR", "/dev"));
	chip = open(p, O_RDWR | O_CLOEXEC);
	if (chip < 0) {
		fprintf(stderr, "b6vcomread: %s: %s\n", p, strerror(errno));
		return -1;
	}
	memset(&req, 0, sizeof(req));
	req.offsets[0] = PIN_WAKEUP;
	req.num_lines = 1;
	strcpy(req.consumer, "b6vcomread");
	req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
	req.config.num_attrs = 1;
	req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	req.config.attrs[0].attr.values = 1; /* request at the current level: high */
	req.config.attrs[0].mask = 1;
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) < 0) {
		fprintf(stderr, "b6vcomread: request GPIO45: %s\n", strerror(errno));
		close(chip);
		return -1;
	}
	val.bits = 0;
	if (ioctl(req.fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &val) == 0) {
		printf("WAKEUP low (SLEEP)\n");
		msleep(300);
		rc = 0;
	}
	val.bits = 1; /* always back to high, also after a failed low */
	if (ioctl(req.fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &val) < 0) {
		fprintf(stderr, "b6vcomread: WAKEUP high failed: %s\n", strerror(errno));
		rc = -1;
	} else {
		printf("WAKEUP high (STANDBY)\n");
	}
	msleep(50);
	close(req.fd);
	close(chip);
	return rc;
}

int main(int argc, char **argv)
{
	unsigned char before[NREGS], after[NREGS];
	char *end, p[PATH_MAX];
	long bus;
	int fd;

	if (argc != 2 || (bus = strtol(argv[1], &end, 0), *end) || bus < 0 || bus > 255) {
		fprintf(stderr, "usage: b6vcomread BUS\n");
		return 2;
	}
	if (!epd_bus((int)bus)) {
		fprintf(stderr, "b6vcomread: refused: i2c-%ld is not the EPD bus (0x11008000)\n", bus);
		return 2;
	}
	if (!pins_ok(0))
		return 2;
	snprintf(p, sizeof(p), "%s/i2c-%ld", env("B6VR_DEVDIR", "/dev"), bus);
	fd = open(p, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "b6vcomread: %s: %s\n", p, strerror(errno));
		return 1;
	}
	if (ioctl(fd, I2C_SLAVE, ADDR) < 0) { /* EBUSY: a kernel driver owns 0x68 */
		fprintf(stderr, "b6vcomread: 0x68: %s\n", strerror(errno));
		return 1;
	}
	if (dump(fd, before, "before"))
		return 1;
	if ((get(before, 0x01) & 0x80) || get(before, 0x0f) != 0) {
		fprintf(stderr, "b6vcomread: refused: not in STANDBY with rails off (ENABLE %02x PG %02x)\n",
			get(before, 0x01), get(before, 0x0f));
		return 2;
	}
	if (wakeup_cycle())
		return 1;
	if (dump(fd, after, "after"))
		return 1;
	if (!pins_ok(1))
		return 1;

	int reset = get(after, 0x01) == 0x00 && get(after, 0x09) == 0xe4 && get(after, 0x0a) == 0x55 &&
		    get(after, 0x0c) == 0xe0;
	int code = ((get(after, 0x04) & 1) << 8) | get(after, 0x03);
	printf("registers reset by SLEEP: %s\n", reset ? "yes" : "NO");
	printf("VCOM stored: 0x%03x = -%d mV (LK writes 0x11c = -2840 mV)%s\n", code, code * 10,
	       reset ? "" : " [not from EEPROM: no reset seen]");
	printf("PG after: %02x\n", get(after, 0x0f));
	close(fd);
	return 0;
}
