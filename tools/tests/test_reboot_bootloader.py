#!/usr/bin/env python3
"""Self-test for initramfs/reboot-bootloader.S.

Assembles and links it with the aarch64 binutils, then checks: static aarch64 ELF,
the "bootloader" argument is present, and the code loads the reboot magics,
LINUX_REBOOT_CMD_RESTART2 and syscall number 142 (reboot) before `svc`.
Skips (exit 0) when aarch64-linux-gnu-as/-ld are not installed."""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "initramfs", "reboot-bootloader.S")
AS, LD, OBJDUMP = "aarch64-linux-gnu-as", "aarch64-linux-gnu-ld", "aarch64-linux-gnu-objdump"


def main():
    if not (shutil.which(AS) and shutil.which(LD)):
        print("reboot-bootloader self-test SKIPPED (no aarch64 binutils)")
        return
    with tempfile.TemporaryDirectory() as t:
        obj, exe = os.path.join(t, "r.o"), os.path.join(t, "r")
        subprocess.run([AS, "-o", obj, SRC], check=True)
        subprocess.run([LD, "-static", "-o", exe, obj], check=True)
        data = open(exe, "rb").read()
        assert data[:4] == b"\x7fELF", "not an ELF file"
        assert data[4] == 2 and data[5] == 1, "not ELF64 little-endian"
        assert int.from_bytes(data[18:20], "little") == 183, "e_machine is not AArch64"
        assert b"bootloader\0" in data, "reboot argument missing"
        if shutil.which(OBJDUMP):
            dis = subprocess.run([OBJDUMP, "-d", exe], check=True, capture_output=True, text=True).stdout
            for needle in ("#0xdead", "#0xfee1, lsl #16", "#0x1969", "#0x2812, lsl #16",
                           "#0xc3d4", "#0xa1b2, lsl #16", "#0x8e", "svc"):
                assert needle in dis, f"missing in disassembly: {needle}"
    print("reboot-bootloader self-test OK")


if __name__ == "__main__":
    sys.exit(main())
