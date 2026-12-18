#!/usr/bin/env python3
"""Self-test (static) for mainline/drivers/b6-bootreason.c + patch 0030: the kernel part of LK's RAM console is
cleared as the stock kernel's mboot_params_init() does (header layout and checks from the stock disassembly), only
inside the SRAM window LK names, only on the B6; the stock reboot-mode node stays in the DT (bootloader = 3).
Plus a model of the header rules on synthetic buffers."""
import os
import re
import struct
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def rd(*p):
    return open(os.path.join(REPO, *p)).read()


def align64(n):
    return (n + 63) & ~63


def model(buf, size):
    """The driver's decision on a RAM console image: offset of the kernel part, or None (left alone)."""
    sig, off_pl, off_lpl, sz_pl, off_lk, off_llk, sz_lk = struct.unpack_from("<7I", buf, 0)
    if sig != 0x43474244 or off_pl > size or off_lk > size or sz_pl > size or sz_lk > size:
        return None
    if off_pl + align64(sz_pl) != off_lpl or off_lk + align64(sz_lk) != off_llk:
        return None
    off = off_llk + align64(sz_lk) if sz_lk else 512
    if off < 0x30 or off & 3 or off > size - 8:
        return None
    return off


def main():
    c = rd("mainline", "drivers", "b6-bootreason.c")
    # stock layout: sig "DBGC", off_pl 4, off_lpl 8, sz_pl 12, off_lk 16, off_llk 20, sz_lk 24, sz_buffer 40, off_linux 44
    for name, val in (("MBOOT_SIG", "0x43474244"), ("H_OFF_PL", "0x04"), ("H_OFF_LPL", "0x08"), ("H_SZ_PL", "0x0c"),
                      ("H_OFF_LK", "0x10"), ("H_OFF_LLK", "0x14"), ("H_SZ_LK", "0x18"), ("H_SZ_BUFFER", "0x28"),
                      ("H_OFF_LINUX", "0x2c"), ("OFF_LINUX_DEFAULT", "512"), ("MBOOT_DEF_SRAM", "1")):
        assert re.search(r"#define %s\s+%s\b" % (name, val), c), name
    assert struct.pack("<I", 0x43474244) == b"DBGC"
    # only on the B6, only an SRAM console inside LK's non-secure SRAM window, word aligned, bounded size
    assert 'of_machine_is_compatible("bigme,b6")' in c
    assert 'chosen_words(np, "ram_console", rc, 4) || chosen_words(np, "non_secure_sram", sram, 2)' in c
    assert "le32_to_cpup(p + i)" in c                    # LK writes little-endian words, not DT cells
    assert ("rc[2] != MBOOT_DEF_SRAM || size < MBOOT_MIN || size > MBOOT_MAX || (rc[0] & 3) || (size & 3) ||\n"
            "\t    rc[0] < sram[0] || rc[0] - sram[0] > sram[1] || size > sram[1] - (rc[0] - sram[0])") in c
    # header check as stock; a foreign header is left alone (no memset of the whole buffer, no new signature)
    assert "off_pl + ALIGN(sz_pl, 64) != off_lpl || off_lk + ALIGN(sz_lk, 64) != off_llk" in c
    assert "off = sz_lk ? off_llk + ALIGN(sz_lk, 64) : OFF_LINUX_DEFAULT;" in c
    assert "writel(MBOOT_SIG" not in c and c.count("memset_io(") == 1
    body = c[c.index("static int __init b6_bootreason_init"):]
    assert body.index("goto out;") < body.index("writel(size, b + H_SZ_BUFFER);") < \
        body.index("writel(off, b + H_OFF_LINUX);") < body.index("memset_io(b + off, 0, size - off);")
    assert "device_initcall(b6_bootreason_init);" in c
    # the only writes: the two header words and the kernel part
    assert len(re.findall(r"\bwritel\(", c)) == 2 and "writeb(" not in c and "writew(" not in c

    # model on synthetic buffers: LK layout, OTA fallback, broken headers
    size = 0x540
    def img(off_pl=0x40, sz_pl=0x40, off_lk=0xc0, sz_lk=0x30, sig=b"DBGC", lpl=None, llk=None):
        b = bytearray(size)
        b[0:4] = sig
        struct.pack_into("<6I", b, 4, off_pl, off_pl + align64(sz_pl) if lpl is None else lpl, sz_pl, off_lk,
                         off_lk + align64(sz_lk) if llk is None else llk, sz_lk)
        return b
    assert model(img(), size) == 0xc0 + 0x40 + 0x40      # behind LK's two parts
    assert model(img(sz_lk=0, llk=0xc0), size) == 512    # stock "OTA" fallback
    assert model(img(sig=b"XXXX"), size) is None
    assert model(img(lpl=0x100), size) is None           # last-preloader part not behind the preloader part
    assert model(img(llk=0x200), size) is None
    assert model(img(off_lk=0x500, sz_lk=0x40), size) is None   # kernel part would start beyond the buffer
    assert model(img(off_pl=0x600), size) is None

    p = rd("mainline", "patches", "0030-power-reset-b6-bootreason-kconfig.patch")
    assert "+config B6_BOOTREASON" in p and "+obj-$(CONFIG_B6_BOOTREASON) += b6-bootreason.o" in p
    assert 'cp "$REPO/mainline/drivers/b6-bootreason.c" "$KSRC/drivers/power/reset/"' in rd("mainline", "build.sh")
    assert "CONFIG_B6_BOOTREASON=y" in rd("mainline", "b6.config")
    # the reboot command LK reads (stock node): WDT_NONRST_REG2 bits 3:0, bootloader = 3
    dt = rd("mainline", "dts", "mt6765.dtsi")
    rm = dt[dt.index("reboot-mode {"):]
    rm = rm[:rm.index("};")]
    assert 'compatible = "syscon-reboot-mode";' in rm and "offset = <0x24>;" in rm and "mask = <0xf>;" in rm
    assert "mode-bootloader = <0x3>;" in rm and "mode-recovery = <0x2>;" in rm
    print("b6-bootreason self-test OK")


if __name__ == "__main__":
    sys.exit(main())
