#!/usr/bin/env bash
# Build the LVGL apps (b6-statusbar, b6-launcher) against einkd.
#
# Usage: ui/build.sh [aarch64|host]     (default aarch64: static binaries for the B6)
#   output: work/ui/<arch>/ (LVGL objects cached in work/ui/<arch>/lvgl)
#   host:   for the self-tests (tools/tests/test_ui.py), runs against a host einkd with a fake panel
# LVGL is pinned (version + sha256) and fetched into work/src/lvgl; lv_conf.h comes from ui/lv_conf.sh.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ARCH=${1:-aarch64}
LVGL_VERSION=9.6.0
LVGL_SHA256=b20ee3acc1bba13c62d854f9ebd62e4c51e0b443b1e0225892e86442defa84df
case $ARCH in
	aarch64) CC=${CC:-aarch64-linux-gnu-gcc} AR=${AR:-aarch64-linux-gnu-ar} STRIP=${STRIP:-aarch64-linux-gnu-strip}
		LDSTATIC=-static ;;
	host) CC=${HOSTCC:-cc} AR=ar STRIP=strip LDSTATIC= ;;
	*) echo "usage: $0 [aarch64|host]"; exit 2 ;;
esac
SRC=$REPO/work/src/lvgl
OUT=$REPO/work/ui/$ARCH
L=$SRC/lvgl-$LVGL_VERSION
mkdir -p "$SRC" "$OUT/lvgl"

# 1. LVGL source
TGZ=$SRC/lvgl-$LVGL_VERSION.tar.gz
[ -f "$TGZ" ] || curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors -o "$TGZ" "https://github.com/lvgl/lvgl/archive/refs/tags/v$LVGL_VERSION.tar.gz"
echo "$LVGL_SHA256  $TGZ" | sha256sum -c --quiet
if [ ! -f "$L/lvgl.h" ]; then
	rm -rf "$L.tmp" && mkdir -p "$L.tmp"
	tar -C "$L.tmp" --strip-components=1 -xzf "$TGZ"
	mv "$L.tmp" "$L"
fi
sh "$HERE/lv_conf.sh" "$L/lv_conf_template.h" > "$OUT/lv_conf.h.new"
cmp -s "$OUT/lv_conf.h.new" "$OUT/lv_conf.h" 2>/dev/null || { mv "$OUT/lv_conf.h.new" "$OUT/lv_conf.h"; rm -rf "$OUT/lvgl"; mkdir -p "$OUT/lvgl"; }
rm -f "$OUT/lv_conf.h.new"

CFLAGS="-O2 -g0 -ffunction-sections -fdata-sections -DLV_CONF_INCLUDE_SIMPLE -I$OUT -I$L"
# 2. LVGL objects (only missing ones), static library
export CC CFLAGS OUT L
(cd "$L" && find src -name '*.c' -print0) | xargs -0 -P "$(nproc)" -I{} sh -c '
	o="$OUT/lvgl/$(echo "{}" | tr / _).o"
	[ -f "$o" ] || $CC $CFLAGS -w -c "$L/{}" -o "$o.tmp" && mv "$o.tmp" "$o" 2>/dev/null || [ -f "$o" ]'
rm -f "$OUT/liblvgl.a"
"$AR" rcs "$OUT/liblvgl.a" "$OUT"/lvgl/*.o

# 3. Apps
for p in b6-statusbar b6-launcher b6-overlay b6-settings b6-screen; do
	src=$HERE/${p#b6-}.c
	[ -f "$src" ] || continue
	"$CC" $CFLAGS $LDSTATIC -Wall -Wextra -Werror -I"$REPO/einkd" -o "$OUT/$p" "$src" "$HERE/b6lv.c" \
		"$OUT/liblvgl.a" -Wl,--gc-sections -lm
	"$STRIP" "$OUT/$p"
done
ls -l "$OUT"/b6-* 2>/dev/null || true
