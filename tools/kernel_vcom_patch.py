#!/usr/bin/env python3
"""Patch the stock B6 kernel (4.19.191 #9) so it stops programming the TPS65185 VCOM EEPROM at the first update.

`tps65185_module_vcom_set` (called from `eink_set_vcom_voltage` at the first e-ink update of every boot) writes
VCOM1/VCOM2 (registers 3/4), then sets PROG (VCOM2 | 0x40, commits VCOM to the PMIC's non-volatile memory,
datasheet max. 100 writes) and polls INT_STATUS1 for PRGC. The patch replaces the first instruction of the PROG
block (Image offset 0x71c4f0, `ldrb w8, [x28, #28]`) with `b 0x71c574`, the path the poll loop takes on success.
The register writes stay. Same fix as tools/lk_vcom_patch.py for LK (docs/m4-display-safety.md F10).

Usage: kernel_vcom_patch.py check IN          report: original / patched / unknown
       kernel_vcom_patch.py patch IN OUT      write a patched kernel
       kernel_vcom_patch.py unpatch IN OUT    restore the original instruction
IN is a boot image (kernel taken from it), a gzip kernel or a raw Image; OUT is gzip unless IN is a raw Image.
Exit codes: 0 ok, 1 unknown kernel / refused, 2 usage.
"""
import gzip
import struct
import sys

SITE = 0x71C4F0                                   # ldrb w8, [x28, #28]  (start of the PROG block)
TARGET = 0x71C574                                 # add x20, x20, #1 (loop continue after PRGC)
BEFORE = bytes.fromhex("a8061037")                # tbnz w8, #2, 0x71c5c0
ORIG = bytes.fromhex("88734039")                  # ldrb w8, [x28, #28]
AFTER = bytes.fromhex("81008052e0031caa02011a32")  # mov w1,#4 ; mov x0,x28 ; orr w2,w8,#0x40
TARGET_INSN = bytes.fromhex("94060091")           # add x20, x20, #0x1


def branch(site, target):
    """AArch64 unconditional branch B site -> target."""
    off = (target - site) // 4
    assert (target - site) % 4 == 0 and -(1 << 25) <= off < (1 << 25)
    return (0x14000000 | (off & 0x3FFFFFF)).to_bytes(4, "little")


PATCH = branch(SITE, TARGET)                      # 21 00 00 14


def load(path):
    """Return (Image bytes, compressed?)."""
    blob = open(path, "rb").read()
    if blob[:8] == b"ANDROID!":
        ksize, page = struct.unpack("<I", blob[8:12])[0], struct.unpack("<I", blob[36:40])[0]
        blob = blob[page:page + ksize]
    if blob[:2] == b"\x1f\x8b":
        return bytearray(gzip.decompress(blob)), True
    return bytearray(blob), False


def state(img):
    if len(img) < TARGET + 4 or img[SITE - 4:SITE] != BEFORE or img[SITE + 4:SITE + 4 + len(AFTER)] != AFTER \
            or img[TARGET:TARGET + 4] != TARGET_INSN:
        return "unknown"
    return {ORIG: "original", PATCH: "patched"}.get(bytes(img[SITE:SITE + 4]), "unknown")


def main(argv):
    if len(argv) < 3 or argv[1] not in ("check", "patch", "unpatch") or \
            (argv[1] != "check" and len(argv) != 4) or (argv[1] == "check" and len(argv) != 3):
        print(__doc__.split("\n\n")[1], file=sys.stderr)
        return 2
    img, compressed = load(argv[2])
    st = state(img)
    if argv[1] == "check":
        print(f"{argv[2]}: {st}")
        return 0 if st != "unknown" else 1
    want, new = ("original", PATCH) if argv[1] == "patch" else ("patched", ORIG)
    if st != want:
        print(f"{argv[2]}: {st}, expected {want}: refusing", file=sys.stderr)
        return 1
    img[SITE:SITE + 4] = new
    data = gzip.compress(bytes(img), compresslevel=9, mtime=0) if compressed else bytes(img)
    open(argv[3], "wb").write(data)
    print(f"{argv[3]}: {state(img)}{' (gzip)' if compressed else ''}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
