#!/usr/bin/env python3
"""Boot image template of the Bigme B6 without the stock image (CI builds have no dumps).

  boot_template.py image OUT   header-only Android boot image (v2) with the B6's layout: tools/repack_boot.py
                               takes page size, load addresses and versions from it
  boot_template.py avb         partition size and the com.android.build.boot.* properties for the AVB footer
                               (tools/avb_footer.sh), one per line: "size N", "prop KEY:VALUE"

The values are those of the stock boot_a image (2026-12-06 dump): layout constants and the public build
description, no device data. tools/tests/test_boot_template.py compares them with the dump when it is present.
"""
import struct
import sys

PAGE = 0x800
KERNEL_ADDR = 0x40080000
RAMDISK_ADDR = 0x51b00000
SECOND_ADDR = 0
TAGS_ADDR = 0x47880000
HEADER_VERSION = 2
OS_VERSION = 0x1800017c         # Android 12, patch level 2019-06 (as the stock header says)
HEADER_SIZE = 1660
DTB_ADDR = 0x47880000
STOCK_CMDLINE = "bootopt=64S3,32N2,64N2 buildvariant=user"
PART_SIZE = 33554432
AVB_PROPS = [
    ("com.android.build.boot.fingerprint", "Bigme/HiBreak/Smartphone:12/SP1A.210812.016/1739952402:user/release-keys"),
    ("com.android.build.boot.os_version", "12"),
    ("com.android.build.boot.security_patch", "2019-06-06"),
]


def header():
    h = bytearray(PAGE)
    h[:8] = b"ANDROID!"
    struct.pack_into("<10I", h, 8, 0, KERNEL_ADDR, 0, RAMDISK_ADDR, 0, SECOND_ADDR, TAGS_ADDR, PAGE,
                     HEADER_VERSION, OS_VERSION)
    c = STOCK_CMDLINE.encode()
    h[64:64 + len(c)] = c
    struct.pack_into("<IQI", h, 1632, 0, 0, HEADER_SIZE)
    struct.pack_into("<IQ", h, 1648, 0, DTB_ADDR)
    return bytes(h)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "image":
        with open(sys.argv[2], "wb") as f:
            f.write(header())
    elif len(sys.argv) == 2 and sys.argv[1] == "avb":
        print("size %d" % PART_SIZE)
        for k, v in AVB_PROPS:
            print("prop %s:%s" % (k, v))
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
