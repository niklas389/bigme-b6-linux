#!/usr/bin/env python3
"""Static self-test for mainline/init-test.c (the test init runs only on the device; the build compiles it):
watchdog pinger (R10, docs/m4-display-safety.md): started first in main(), opens /dev/watchdog, pings with
WDIOC_KEEPALIVE every 10 s (< half the 31 s timeout), never writes the magic close 'V' (which would stop the
watchdog) and never disables it (WDIOC_SETOPTIONS); frames bind for M4-2."""
import os
import re
import sys

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "mainline", "init-test.c")


def main():
    s = open(SRC).read()
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", s, flags=re.S)
    fails = 0

    def check(name, cond):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + name)
        fails += not cond

    m = re.search(r"static void wdt_pinger\(void\)\n\{(.*?)\n\}\n", code, re.S)
    body = m.group(1) if m else ""
    check("pinger exists", bool(m))
    check("opens /dev/watchdog", '"/dev/watchdog"' in body)
    check("pings with WDIOC_KEEPALIVE every 10 s", "WDIOC_KEEPALIVE" in body and re.search(r"sleep\(10\)", body))
    check("never magic close / never disables", not re.search(r"""['"]V['"]|WDIOC_SETOPTIONS|WDIOS_DISABLECARD""",
                                                               code))
    check("named b6wdping (test stops it with kill -STOP)", '"b6wdping"' in body)
    mn = code[code.find("int main(void)"):]
    check("started before the first report", 0 <= mn.find("wdt_pinger();") < mn.find('report("at init")'))
    check("frames bound into the chroot", '"/alpine/run/b6frames"' in code)
    print("FAILED" if fails else "all passed")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
