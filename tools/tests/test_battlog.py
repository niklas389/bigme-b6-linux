#!/usr/bin/env python3
"""Self-test for ui/battlog.h (battery history analysis of the Settings app): reading the b6-battlog
format (bad lines skipped, only the last N kept, oldest first), drain per hour awake and asleep (sleep
intervals, awake gaps left out, charger intervals left out, window), last charge, 24 h series."""
import os
import subprocess
import sys
import tempfile

UI = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ui")

MAIN = r'''
#include "battlog.h"
#include <stdlib.h>
int main(int argc, char **argv)
{
	static struct batt_rec r[16];
	(void)argc;
	int n = batt_read(argv[1], r, atoi(argv[2]));
	struct batt_usage u;
	long now = atol(argv[3]);
	batt_usage(r, n, now, 86400, &u);
	printf("n %d first %ld last %ld\n", n, n ? r[0].t : 0, n ? r[n - 1].t : 0);
	printf("awake %.2f %ld asleep %.2f %ld charge %ld now %d\n", u.awake_ph, u.awake_s, u.asleep_ph, u.asleep_s,
	       u.last_charge, u.charging_now);
	int32_t s[5];
	batt_series(r, n, now, 4 * 3600, 5, s, -1);
	printf("series %d %d %d %d %d\n", s[0], s[1], s[2], s[3], s[4]);
	char a[32];
	batt_ago(3600 * 5 + 1200, a, sizeof a);
	printf("%s|", a);
	batt_ago(86400 * 2 + 3 * 3600, a, sizeof a);
	printf("%s|", a);
	batt_ago(720, a, sizeof a);
	printf("%s\n", a);
	return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as t:
        src, exe, log = os.path.join(t, "m.c"), os.path.join(t, "m"), os.path.join(t, "battery.log")
        open(src, "w").write(MAIN)
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", UI, "-o", exe, src], check=True)
        T = 1_000_000
        lines = [
            "%d 90 Full awake" % (T - 1000),              # on the charger
            "%d 90 Discharging awake" % T,                 # unplugged
            "garbage line",
            "%d 89 Discharging awake" % (T + 900),         # awake, samples 15 min apart
            "%d 88 Discharging awake" % (T + 1800),
            "%d 87 Discharging asleep" % (T + 2700),       # awake 45 min: -3, then sleep starts
            "%d 84 Discharging awake" % (T + 13500),       # asleep 3 h: -3
            "%d 82 Discharging awake" % (T + 31500),       # 5 h gap (off): left out
            "%d 80 Not_charging awake" % (T + 32100),      # awake 10 min: -2
        ]
        open(log, "w").write("\n".join(lines) + "\n")
        now = T + 32100
        out = subprocess.run([exe, log, "8", str(now)], capture_output=True, text=True, check=True).stdout.split("\n")
        assert out[0] == "n 8 first %d last %d" % (T - 1000, now), out
        # awake: 45 + 10 min = 3300 s, drop 3 + 2 = 5 -> 5.45 %/h; asleep 3 h, 3 -> 1.00 %/h
        assert out[1] == "awake 5.45 3300 asleep 1.00 10800 charge %d now 0" % (T - 1000), out
        # series over the last 4 h, 5 points (every hour): 84 (the 82 sample comes after the 4th point),
        # 80 at the end
        assert out[2] == "series 84 84 84 84 80", out
        assert out[3] == "5 h 20 min|2 d 3 h|12 min", out
        # only the last 3 lines kept, oldest first; little data: no rates
        out = subprocess.run([exe, log, "3", str(now)], capture_output=True, text=True, check=True).stdout.split("\n")
        assert out[0] == "n 3 first %d last %d" % (T + 13500, now), out
        assert out[1].startswith("awake -1.00 600 asleep -1.00 0 charge 0 now 0"), out
        # window: everything older than 24 h is not counted
        out = subprocess.run([exe, log, "8", str(now + 3 * 86400)], capture_output=True, text=True,
                             check=True).stdout.split("\n")
        assert out[1].startswith("awake -1.00 0 asleep -1.00 0"), out
        # charging now; series before the first sample: none (-1)
        open(log, "a").write("%d 81 Charging awake\n" % (now + 60))
        out = subprocess.run([exe, log, "9", str(T + 3600)], capture_output=True, text=True, check=True).stdout.split("\n")
        assert out[1].endswith("charge %d now 1" % (now + 60)), out
        assert out[2].split()[1] == "-1", out
        # 2026-12-30: samples inside a sleep are "asleep" and the sleep counts in full; a short time without a
        # drop is no rate, a long one is
        def rate(span, step, drop):
            open(log, "w").write("".join("%d %d Discharging asleep\n" % (T + k, 70 - drop * k // span)
                                         for k in range(0, span, step)) + "%d %d Discharging awake\n" % (T + span, 70 - drop))
            return subprocess.run([exe, log, "16", str(T + span)], capture_output=True, text=True,
                                  check=True).stdout.split("\n")[1]
        assert "asleep 0.33 32400" in rate(32400, 5400, 3), rate(32400, 5400, 3)
        assert "asleep -1.00 2151" in rate(2151, 5400, 0)
        assert "asleep 0.00 16200" in rate(16200, 5400, 0)
        # missing file
        out = subprocess.run([exe, os.path.join(t, "none"), "8", str(now)], capture_output=True, text=True,
                             check=True).stdout.split("\n")
        assert out[0] == "n 0 first 0 last 0" and out[1].startswith("awake -1.00 0 asleep -1.00 0 charge 0 now 0")
    print("battlog self-test OK")


if __name__ == "__main__":
    sys.exit(main())
