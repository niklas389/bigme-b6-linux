#!/usr/bin/env python3
"""Patch the Bigme B6 LK so it stops programming the TPS65185 VCOM EEPROM on every boot.

The stock LK (lk_a/lk_b, docs/m4-display-safety.md F10) writes VCOM1/VCOM2 (registers 3/4), then sets PROG
(VCOM2 | 0x40) which commits the value to the PMIC's non-volatile memory (datasheet: max. 100 writes), and polls
INT_STATUS1 for PRGC. The patch replaces the first instruction of the PROG block (LK address 0x4802b534,
`ldrb.w r2, [r9, #8]`) with `b.n 0x4802b598`, the code after the poll loop. The register writes stay: VCOM is
still set on every boot, only the EEPROM programming and its 1-second poll are skipped.

Usage: lk_vcom_patch.py check IMAGE          report: original / patched / unknown
       lk_vcom_patch.py patch IMAGE OUT      write a patched copy (refuses anything but the known original)
       lk_vcom_patch.py unpatch IMAGE OUT    restore the original instruction
Exit codes: 0 ok, 1 unknown image, 2 usage.
"""
import sys

LK_BASE = 0x48000000
HDR = 0x200                      # MediaTek partition header before the lk code
SITE = 0x4802b534                # ldrb.w r2, [r9, #8]  (start of the PROG block)
TARGET = 0x4802b598              # after the PRGC poll loop
OFF = HDR + SITE - LK_BASE       # file offset 0x2b734

# Instruction bytes around the site, as in lk_a and lk_b of 2026-12-06 (identical function in both builds):
# 0x4802b530 bl printf ; 0x4802b534 ldrb.w r2,[r9,#8] ; movs r1,#4 ; ldr.w r0,[r9] ; orr.w r2,r2,#0x40 ;
# strb.w r2,[r9,#8] ; bl write_reg
BEFORE = bytes.fromhex("01f004fd")                      # bl 0x4802cf3c at 0x4802b530
ORIG = bytes.fromhex("99f80820")                        # ldrb.w r2, [r9, #8]
AFTER = bytes.fromhex("0421d9f8000042f04002")           # movs r1,#4 ; ldr.w r0,[r9] ; orr.w r2,r2,#0x40


def branch(site, target):
    """Thumb T2 unconditional branch b.n site -> target."""
    off = target - (site + 4)
    assert off % 2 == 0 and -2048 <= off < 2048
    return ((0xE000 | ((off >> 1) & 0x7FF)).to_bytes(2, "little"))


PATCH = branch(SITE, TARGET) + ORIG[2:]                 # 30 e0 08 20


def state(img):
    if len(img) < OFF + len(ORIG) + len(AFTER) or img[0:4] != (0x58881688).to_bytes(4, "little") \
            or img[8:10] != b"lk":
        return "unknown"
    ctx_ok = img[OFF - 4:OFF] == BEFORE and img[OFF + 4:OFF + 4 + len(AFTER)] == AFTER
    if not ctx_ok:
        return "unknown"
    cur = img[OFF:OFF + 4]
    if cur == ORIG:
        return "original"
    if cur == PATCH:
        return "patched"
    return "unknown"


def main(argv):
    if len(argv) < 3 or argv[1] not in ("check", "patch", "unpatch") or \
            (argv[1] != "check" and len(argv) != 4):
        print(__doc__.split("\n\n")[2], file=sys.stderr)
        return 2
    img = bytearray(open(argv[2], "rb").read())
    st = state(img)
    if argv[1] == "check":
        print(f"{argv[2]}: {st}")
        return 0 if st != "unknown" else 1
    want, new = ("original", PATCH) if argv[1] == "patch" else ("patched", ORIG)
    if st != want:
        print(f"{argv[2]}: {st}, expected {want}: refusing", file=sys.stderr)
        return 1
    img[OFF:OFF + 4] = new
    open(argv[3], "wb").write(img)
    print(f"{argv[3]}: {state(img)}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
