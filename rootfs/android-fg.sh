#!/usr/bin/env bash
# Build a minimal chroot that runs MediaTek's battery gauge daemon (vendor/bin/fuelgauged, 32-bit
# bionic) under Alpine. The kernel computes no battery percentage itself: the GM3.0 algorithm
# (vendor/lib/libfgauge_gm30.so) talks to the kernel over netlink (docs/hardware.md).
#
# Usage: rootfs/android-fg.sh OUTDIR     (OUTDIR becomes /opt/android on the device)
# Input: work/super (tools/collect_vendor.sh with EXTRA_PARTS=system), host tools readelf
#        (aarch64-linux-gnu-binutils) and debugfs or fsck.erofs for the APEX payloads.
# The tree holds vendor binaries: never commit or share it (like the rootfs image).
#
# Layout: /system/bin/linker, /system/lib/* (bionic from com.android.runtime, VNDK libs from
# com.android.vndk.current, LL-NDK libs from system/lib), /vendor/bin/fuelgauged,
# /vendor/lib/libfgauge_gm30.so, /mnt/vendor/nvcfg/fg (gauge history; on the B6 this is the nvcfg
# partition under Android, which we never write: here it is a plain directory on the rootfs).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$HERE/..
OUT=${1:?usage: android-fg.sh OUTDIR}
S=${SUPER_DIR:-$REPO/work/super}
A=${APEX_DIR:-$REPO/work/android/apex}
READELF=${READELF:-aarch64-linux-gnu-readelf}
[ -f "$S/vendor/bin/fuelgauged" ] && [ -d "$S/system/system/apex" ] || {
	echo "android-fg: need $S with vendor and system (EXTRA_PARTS=system tools/collect_vendor.sh super.bin)" >&2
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
mkdir -p "$OUT/system/bin" "$OUT/system/lib" "$OUT/vendor/bin" "$OUT/vendor/lib" "$OUT/dev" "$OUT/proc" \
	"$OUT/sys" "$OUT/mnt/vendor/nvcfg/fg" "$OUT/data"
install -m 0755 "$A/com.android.runtime/bin/linker" "$OUT/system/bin/linker"
install -m 0755 "$S/vendor/bin/fuelgauged" "$OUT/vendor/bin/fuelgauged"
install -m 0644 "$S/vendor/lib/libfgauge_gm30.so" "$OUT/vendor/lib/libfgauge_gm30.so"

# Libraries: NEEDED entries, resolved recursively, first match wins
SEARCH=("$A/com.android.vndk.current/lib" "$A/com.android.runtime/lib/bionic" "$S/system/system/lib" "$S/vendor/lib")
needed() { "$READELF" -dW "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
declare -A seen=()
todo=("$OUT/vendor/bin/fuelgauged" "$OUT/vendor/lib/libfgauge_gm30.so")
while [ ${#todo[@]} -gt 0 ]; do
	f=${todo[-1]}; unset 'todo[-1]'
	for n in $(needed "$f"); do
		[ -n "${seen[$n]:-}" ] && continue
		seen[$n]=1
		[ -e "$OUT/vendor/lib/$n" ] && continue
		src=
		for d in "${SEARCH[@]}"; do
			if [ -f "$d/$n" ] && [ ! -L "$d/$n" ]; then src=$d/$n; break; fi
		done
		[ -n "$src" ] || { echo "android-fg: $n not found" >&2; exit 1; }
		install -m 0644 "$src" "$OUT/system/lib/$n"
		todo+=("$OUT/system/lib/$n")
	done
done
echo "android-fg: $OUT ($(ls "$OUT/system/lib" | wc -l) libraries, $(du -sh "$OUT" | cut -f1))"
