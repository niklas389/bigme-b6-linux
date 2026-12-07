#!/usr/bin/env python3
"""Self-test for ui/tz.h (time zones of the Settings app) on a small fake zoneinfo tree: cities sorted,
one subdirectory deep, only TZif files; current zone from the link; tz_set replaces the link and writes
/etc/timezone, refuses unknown zones and "..", applies the zone to the process (TZ); display names."""
import os
import subprocess
import sys
import tempfile

UI = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "ui")

MAIN = r'''
#include "tz.h"
int main(int argc, char **argv)
{
	static char c[64][TZ_NAME];
	char z[TZ_NAME], r[32], ci[TZ_NAME], d[128];
	if (argc < 2) return 2;
	if (!strcmp(argv[1], "cities")) {
		int n = tz_cities(argv[2], c, 64);
		for (int i = 0; i < n; i++) printf("%s\n", c[i]);
	} else if (!strcmp(argv[1], "current")) {
		tz_current(z, sizeof z);
		tz_split(z, r, sizeof r, ci, sizeof ci);
		printf("%s|%s|%s\n", z, r, ci);
	} else if (!strcmp(argv[1], "set")) {
		int k = tz_set(argv[2]);
		printf("%d %s\n", k, getenv("TZ") ? getenv("TZ") : "-");
	} else if (!strcmp(argv[1], "display")) {
		tz_display(argv[2], d, sizeof d);
		printf("%s\n", d);
	}
	return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as t:
        src, exe = os.path.join(t, "m.c"), os.path.join(t, "m")
        open(src, "w").write(MAIN)
        subprocess.run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", UI, "-o", exe, src], check=True)
        zi = os.path.join(t, "zoneinfo")
        for z in ("Europe/Berlin", "Europe/Amsterdam", "Europe/Zurich", "America/New_York",
                  "America/Argentina/Buenos_Aires", "America/Argentina/Deep/Too_Deep", "Etc/UTC"):
            os.makedirs(os.path.dirname(os.path.join(zi, z)), exist_ok=True)
            open(os.path.join(zi, z), "wb").write(b"TZif2" + b"\0" * 40)
        open(os.path.join(zi, "Europe", "README"), "w").write("not a zone\n")
        link, tzfile = os.path.join(t, "localtime"), os.path.join(t, "timezone")
        os.symlink(os.path.join(zi, "Europe", "Berlin"), link)
        env = dict(os.environ, B6_ZONEINFO=zi, B6_LOCALTIME=link, B6_TIMEZONE_FILE=tzfile)

        def run(*a):
            return subprocess.run([exe, *a], env=env, capture_output=True, text=True, check=True).stdout

        assert run("cities", "Europe") == "Amsterdam\nBerlin\nZurich\n"
        assert run("cities", "America") == "Argentina/Buenos_Aires\nNew_York\n"
        assert run("cities", "Nowhere") == ""
        assert run("current") == "Europe/Berlin|Europe|Berlin\n"
        assert run("set", "America/Argentina/Buenos_Aires") == "0 %s/America/Argentina/Buenos_Aires\n" % zi
        assert os.readlink(link) == os.path.join(zi, "America", "Argentina", "Buenos_Aires")
        assert open(tzfile).read() == "America/Argentina/Buenos_Aires\n"
        assert run("current") == "America/Argentina/Buenos_Aires|America|Argentina/Buenos_Aires\n"
        for bad in ("Europe/Paris", "Europe/README", "../zoneinfo/Europe/Berlin", "Europe"):
            assert run("set", bad).startswith("-1 "), bad
        assert os.readlink(link).endswith("Buenos_Aires") and not os.path.exists(link + ".new")
        assert run("set", "Etc/UTC").startswith("0 ")
        assert run("current") == "Etc/UTC|UTC|\n"
        os.unlink(link)
        open(link, "w").write("copy")                   # a plain file, not a link: unknown
        assert run("current") == "|UTC|\n"
        assert run("display", "Argentina/Buenos_Aires") == "Buenos Aires (Argentina)\n"
        assert run("display", "Port_of_Spain") == "Port of Spain\n"
    print("tz self-test OK")


if __name__ == "__main__":
    sys.exit(main())
