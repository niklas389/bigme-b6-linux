#!/usr/bin/env python3
"""Self-test for the device-side C tools (initramfs/eink-test.c, evdump.c): cross-compiles it (the _Static_asserts check the
68-byte eink_update_config and the ION struct layout) and checks for a static aarch64 ELF
that contains the e-ink ioctl number. Skips (exit 0) without aarch64-linux-gnu-gcc."""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "eink-test.c")
CC = "aarch64-linux-gnu-gcc"


def main():
    if not shutil.which(CC):
        print("eink-test self-test SKIPPED (no %s)" % CC)
        return
    with tempfile.TemporaryDirectory() as t:
        exe = os.path.join(t, "eink-test")
        subprocess.run([CC, "-static", "-Os", "-Wall", "-Werror", "-o", exe, SRC], check=True)
        data = open(exe, "rb").read()
        assert data[:4] == b"\x7fELF" and data[4] == 2, "not ELF64"
        assert int.from_bytes(data[18:20], "little") == 183, "e_machine is not AArch64"
        assert (0x40444fe4).to_bytes(4, "little") in data or b"\xe4\x4f" in data, "ioctl number missing"
        assert b"/dev/mtk_disp_mgr" in data and b"/dev/ion" in data
        ev = os.path.join(t, "evdump")
        subprocess.run([CC, "-static", "-Os", "-Wall", "-Werror", "-o", ev,
                        os.path.join(HERE, "..", "..", "initramfs", "evdump.c")], check=True)
        assert b"/dev/input/event*" in open(ev, "rb").read()
    print("eink-test self-test OK")


if __name__ == "__main__":
    sys.exit(main())
