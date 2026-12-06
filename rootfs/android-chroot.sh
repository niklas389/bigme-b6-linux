#!/usr/bin/env bash
# Build a minimal chroot that runs MediaTek's Android daemons under Alpine (bionic, no Android
# init, no property service, no linkerconfig):
#   32-bit  vendor/bin/fuelgauged        battery gauge: the GM3.0 algorithm (vendor/lib/libfgauge_gm30.so)
#                                        talks to the kernel over netlink; the kernel computes no %
#   64-bit  vendor/bin/wmt_loader        connsys (WiFi/BT) chip detect + init via /dev/wmtdetect
#           vendor/bin/wmt_launcher      connsys firmware patch download, chip reset handling
#           vendor/bin/wlan_assistant    WiFi helper started by Android after the driver (optional)
# (docs/hardware.md). Firmware for connsys: /vendor/firmware (also linked to /lib/firmware on the host
# side by the services).
#
# Usage: rootfs/android-chroot.sh OUTDIR     (OUTDIR becomes /opt/android on the device)
# Input: work/super (tools/collect_vendor.sh with EXTRA_PARTS=system), host tools readelf
#        (aarch64-linux-gnu-binutils) and debugfs or fsck.erofs for the APEX payloads.
# The tree holds vendor binaries and firmware: never commit or share it (like the rootfs image).
#
# Layout: /system/bin/linker{,64}, /system/lib64/libb6prop.so (property shim, LD_PRELOAD), /system/lib{,64}/* (bionic from com.android.runtime, VNDK libs from
# com.android.vndk.current, LL-NDK libs from system/lib{,64}), /vendor/bin/*, /vendor/lib/libfgauge_gm30.so,
# /vendor/lib/modules/*.ko (connsys drivers), /vendor/firmware, /mnt/vendor/nvcfg/fg (gauge history;
# on the B6 this is the nvcfg partition under Android, which we never write: here it is a plain
# directory on the rootfs).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$HERE/..
OUT=${1:?usage: android-chroot.sh OUTDIR}
S=${SUPER_DIR:-$REPO/work/super}
A=${APEX_DIR:-$REPO/work/android/apex}
READELF=${READELF:-aarch64-linux-gnu-readelf}
[ -f "$S/vendor/bin/fuelgauged" ] && [ -d "$S/system/system/apex" ] || {
	echo "android-chroot: need $S with vendor and system (EXTRA_PARTS=system tools/collect_vendor.sh super.bin)" >&2
	exit 1
}

# APEX payloads (zip member apex_payload.img, ext4 or EROFS)
for apex in com.android.runtime com.android.vndk.current; do
	[ -d "$A/$apex/lib" ] && continue
	mkdir -p "$A"
	python3 -c 'import sys, zipfile; open(sys.argv[2], "wb").write(zipfile.ZipFile(sys.argv[1]).read("apex_payload.img"))' \
		"$S/system/system/apex/$apex.apex" "$A/$apex.img"
	rm -rf "${A:?}/$apex" && mkdir -p "$A/$apex"
	if file "$A/$apex.img" | grep -q EROFS; then
		fsck.erofs --extract="$A/$apex" "$A/$apex.img" >/dev/null
	else
		debugfs -R "rdump / $A/$apex" "$A/$apex.img" >/dev/null 2>&1
	fi
	rm -f "$A/$apex.img"
done

rm -rf "$OUT"
mkdir -p "$OUT/system/bin" "$OUT/system/lib" "$OUT/system/lib64" "$OUT/vendor/bin" "$OUT/vendor/lib" \
	"$OUT/vendor/lib/modules" "$OUT/dev" "$OUT/proc" "$OUT/sys" "$OUT/mnt/vendor/nvcfg/fg" "$OUT/data/vendor"
install -m 0755 "$A/com.android.runtime/bin/linker" "$OUT/system/bin/linker"
install -m 0755 "$A/com.android.runtime/bin/linker64" "$OUT/system/bin/linker64"
BINS32="fuelgauged"
BINS64="wmt_loader wmt_launcher wlan_assistant"
for b in $BINS32 $BINS64; do install -m 0755 "$S/vendor/bin/$b" "$OUT/vendor/bin/$b"; done
install -m 0644 "$S/vendor/lib/libfgauge_gm30.so" "$OUT/vendor/lib/libfgauge_gm30.so"
for m in wmt_drv wmt_chrdev_wifi wlan_drv_gen4m; do
	install -m 0644 "$S/vendor/lib/modules/$m.ko" "$OUT/vendor/lib/modules/$m.ko"
done
cp -a "$S/vendor/firmware" "$OUT/vendor/firmware"

# Libraries: NEEDED entries, resolved recursively, first match wins
needed() { "$READELF" -dW "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
resolve() {   # lib-dir-name (lib|lib64), ELF files...
	local L=$1; shift
	local SEARCH=("$A/com.android.vndk.current/$L" "$A/com.android.runtime/$L/bionic" "$S/system/system/$L" "$S/vendor/$L")
	local -A seen=()
	local todo=("$@") f n d src
	while [ ${#todo[@]} -gt 0 ]; do
		f=${todo[-1]}; unset 'todo[-1]'
		for n in $(needed "$f"); do
			[ -n "${seen[$n]:-}" ] && continue
			seen[$n]=1
			[ -e "$OUT/vendor/$L/$n" ] && continue
			src=
			for d in "${SEARCH[@]}"; do
				if [ -f "$d/$n" ] && [ ! -L "$d/$n" ]; then src=$d/$n; break; fi
			done
			[ -n "$src" ] || { echo "android-chroot: $L/$n not found" >&2; exit 1; }
			install -m 0644 "$src" "$OUT/system/$L/$n"
			todo+=("$OUT/system/$L/$n")
		done
	done
}
# Property shim for the 64-bit daemons (no Android property service): rootfs/android/b6prop.c
${CC:-aarch64-linux-gnu-gcc} -std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -shared -nostdlib -ffreestanding \
	-fno-tree-loop-distribute-patterns -fvisibility=hidden -o "$OUT/system/lib64/libb6prop.so" "$HERE/android/b6prop.c"
resolve lib "$OUT/vendor/bin/fuelgauged" "$OUT/vendor/lib/libfgauge_gm30.so"
resolve lib64 $(for b in $BINS64; do echo "$OUT/vendor/bin/$b"; done)
echo "android-chroot: $OUT ($(ls "$OUT/system/lib" | wc -l) + $(ls "$OUT/system/lib64" | wc -l) libraries, $(du -sh "$OUT" | cut -f1))"
