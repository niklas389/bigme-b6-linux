#!/usr/bin/env bash
# Build out-of-tree modules for the B6 stock kernel (Android common 4.19.191 + MediaTek, clang-built; we build
# with gcc against the Android tree: same C ABI).
#
# Usage: kmod/build.sh [MODULE_DIR]          (default kmod/b6trace) -> MODULE_DIR/*.ko
# Needs (all in work/, not committed):
#   work/src/android-4.19     android.googlesource.com kernel/common tag ASB-2021-06-05_4.19-stable (4.19.193;
#                             Makefile SUBLEVEL set to 191), patched with kmod/android-4.19-b6-module-layout.patch
#                             (struct module of the vendor kernel: MediaTek fields), prepared with the stock config:
#                             cp work/boot/kernel.config .config; make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
#                             olddefconfig modules_prepare -k   (extract-cert/sign-file fail with OpenSSL 3: not
#                             needed; bc missing on the host: work/kmod/bin/bc generates timeconst.h).
#                             Vanilla 4.19.191 does NOT match: its struct module is 0x340 bytes (stock 0x3c0).
#   work/kmod/Module.symvers  CRCs of the stock kernel's exports: tools/ksymvers.py work/boot/Image
#                             work/super/vendor/lib/modules -o work/kmod/Module.symvers
# The module must match vermagic "4.19.191 SMP preempt mod_unload modversions aarch64" (checked below).
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
KSRC=${KSRC:-$REPO/work/src/android-4.19}
SYMVERS=${SYMVERS:-$REPO/work/kmod/Module.symvers}
MOD=$(cd "${1:-$REPO/kmod/b6trace}" && pwd)
[ -f "$KSRC/include/generated/autoconf.h" ] || { echo "kernel tree not prepared: $KSRC" >&2; exit 1; }
[ -f "$SYMVERS" ] || { echo "missing $SYMVERS (tools/ksymvers.py)" >&2; exit 1; }
cp "$SYMVERS" "$KSRC/Module.symvers"
PATH=$REPO/work/kmod/bin:$PATH make -s -C "$KSRC" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- M="$MOD" modules
for ko in "$MOD"/*.ko; do
	vm=$(strings "$ko" | grep '^vermagic=' || true)
	[ "$vm" = "vermagic=4.19.191 SMP preempt mod_unload modversions aarch64" ] || { echo "$ko: wrong $vm" >&2; exit 1; }
	# struct module layout of the stock kernel (all vendor modules): section 0x3c0, name 0x18, init 0x170, exit 0x368
	lay=$(python3 "$REPO/tools/ko_layout.py" "$ko")
	[ "$lay" = "this_module 0x3c0 name 0x18 relocs 0x170 0x368" ] || { echo "$ko: struct module mismatch: $lay" >&2; exit 1; }
	echo "$ko OK ($vm; $lay)"
done
