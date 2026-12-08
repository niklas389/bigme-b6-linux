#!/usr/bin/env python3
"""Self-test for tools/hostbin/bc (timeconst.bc stand-in): for several HZ the NUM/DEN pairs are the reduced
ratios, and the 32-bit multiply/shift constants round up exactly like the kernel uses them
(msecs_to_jiffies / usecs_to_jiffies: ceil(x * HZ / 10^k); jiffies_to_*: exact multiples)."""
import os
import random
import re
import subprocess
import sys
from fractions import Fraction

BC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "hostbin", "bc")


def consts(hz):
    out = subprocess.run([BC, "-q", "timeconst.bc"], input="%d\n" % hz, capture_output=True, text=True,
                         check=True).stdout
    assert "#error" in out and "HZ != %d" % hz in out
    return {k: int(v, 0) for k, v in re.findall(r"#define (\w+)\s+(?:U64_C\()?(0x[0-9A-F]+|\d+)", out)}


def main():
    rnd = random.Random(1)
    for hz in (100, 250, 300, 1000):   # the HZ choices Kconfig offers
        c = consts(hz)
        for unit, scale in (("MSEC", 1000), ("USEC", 1000000), ("NSEC", 1000000000)):
            f = Fraction(scale, hz)
            assert (c["HZ_TO_%s_NUM" % unit], c["HZ_TO_%s_DEN" % unit]) == (f.numerator, f.denominator), (hz, unit)
            assert (c["%s_TO_HZ_NUM" % unit], c["%s_TO_HZ_DEN" % unit]) == (f.denominator, f.numerator), (hz, unit)
        for unit, scale in (("MSEC", 1000), ("USEC", 1000000)):
            mul, adj, shr = (c["%s_TO_HZ_%s32" % (unit, k)] for k in ("MUL", "ADJ", "SHR"))
            for x in [0, 1, 2, scale - 1, scale, 2**31 - 1] + [rnd.randrange(2**31) for _ in range(2000)]:
                want = -(-x * hz // scale)
                assert (x * mul + adj) >> shr == want, (hz, unit, x)
    for n in (0, 1, 4, 840, 10030, 2**40 + 3):
        out = subprocess.run([BC], input="ibase=10; obase=2; %d\n" % n, capture_output=True, text=True, check=True)
        assert out.stdout.strip() == bin(n)[2:], (n, out.stdout)
    assert subprocess.run([BC], input="2+2\n", capture_output=True, text=True).returncode != 0
    print("hostbin/bc self-test OK")


if __name__ == "__main__":
    sys.exit(main())
