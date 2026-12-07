#!/bin/sh
# Fonts of the system apps' design (docs/ui-design.md) for host tests and the rootfs build:
#   tabler/tabler-icons-200.ttf  Tabler Icons webfont, thin weight (MIT), pinned version + sha256;
#   tabler/tabler-icons.ttf      its regular weight (small icons: status bar)
#   noto/NotoSans-{Regular,Bold}.ttf  from KOReader's package (on the device /usr/share/fonts/noto is a
#                                link to /usr/lib/koreader/fonts/noto, rootfs/build.sh)
# into work/src/fonts/x/usr/share/fonts (B6_FONT_DIR of the tests). Usage: sh ui/fetch-fonts.sh
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
TABLER_VERSION=3.56.0
TABLER_SHA256=b93ca82b944c4d32b4b12bf5b0d0bbcd0c69a19e23b992bc6a7896e91918d5a0
D=$REPO/work/src/fonts/x/usr/share/fonts
T=$REPO/work/src/tabler
mkdir -p "$D/tabler" "$T"
TGZ=$T/icons-webfont-$TABLER_VERSION.tgz
[ -f "$TGZ" ] || curl -fsSL -o "$TGZ" "https://registry.npmjs.org/@tabler/icons-webfont/-/icons-webfont-$TABLER_VERSION.tgz"
echo "$TABLER_SHA256  $TGZ" | sha256sum -c --quiet
tar -C "$T" -xzf "$TGZ" package/dist/fonts/tabler-icons-200.ttf package/dist/fonts/tabler-icons.ttf package/LICENSE
cp "$T/package/dist/fonts/tabler-icons-200.ttf" "$T/package/dist/fonts/tabler-icons.ttf" "$T/package/LICENSE" "$D/tabler/"
KO=${KO_PKG:-$REPO/work/src/apk-koreader/x/usr/lib/koreader}
if [ -f "$KO/fonts/noto/NotoSans-Regular.ttf" ]; then
	mkdir -p "$D/noto"
	cp "$KO/fonts/noto/NotoSans-Regular.ttf" "$KO/fonts/noto/NotoSans-Bold.ttf" "$D/noto/"
else
	echo "fetch-fonts: no KOReader package in $KO: the apps fall back to DejaVu" >&2
fi
