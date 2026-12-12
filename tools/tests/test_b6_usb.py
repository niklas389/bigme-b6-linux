#!/usr/bin/env python3
"""Static self-test for rootfs/overlay/etc/init.d/b6-usb (USB gadget: 2 x ACM + MTP):
shell syntax; on a gadget the mainline init already bound, MTP is added once by unbinding (not on every
start, not without umtprd); serial functions are only created when the configuration has none (the mainline
init uses acm.GS0/acm.GS1), so no duplicate ports."""
import os
import subprocess
import sys

P = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "rootfs", "overlay", "etc", "init.d", "b6-usb")


def main():
    s = open(P).read()
    assert subprocess.run(["sh", "-n", P]).returncode == 0
    start = s[s.index("\nstart() {"):]
    bound = start[start.index('if [ -n "$(cat "$G/UDC" 2>/dev/null)" ]; then'):]
    bound = bound[:bound.index("\n\tfi\n")]
    assert '[ -e "$G/configs/c.1/ffs.mtp" ] || ! command -v umtprd > /dev/null' in bound
    assert bound.index("return 0") < bound.index('echo "" > "$G/UDC"')     # early return before unbinding
    assert "if ! ls configs/c.1 | grep -q '^acm\\.'; then" in start
    assert start.index("log=/var/log/b6-usb.log") < start.index('echo "" > "$G/UDC" 2>> "$log"')
    assert start.index("mtp_setup") < start.index('> "$G/UDC" && [ -n')       # descriptors before binding
    print("b6-usb self-test OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
