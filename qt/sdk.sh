#!/usr/bin/env bash
# Qt 6 SDK roots for the B6 Qt apps (docs/system-app.md, step Q0): Debian trixie with Qt's development packages,
# built by mmdebstrap inside the tool root (tools/debian_toolroot.py: no apt/dpkg on the host).
#   qt/sdk.sh arm64   -> work/qt/sdk-arm64  (device builds; runs under qemu-user binfmt)
#   qt/sdk.sh amd64   -> work/qt/sdk-amd64  (host tests, QT_QPA_PLATFORM=offscreen)
# Use: python3 tools/debian_toolroot.py run work/qt/sdk-ARCH CMD (repo read-only at /repo, work/ at /work).
# Runtime packages for the device root are listed in QT_RUNTIME (debian/build.sh takes them from here).
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
ARCH=${1:?usage: qt/sdk.sh arm64|amd64}
case $ARCH in arm64|amd64) ;; *) echo "arch: arm64 or amd64" >&2; exit 2 ;; esac
TR=$REPO/work/debian/toolroot
OUT=$REPO/work/qt/sdk-$ARCH
# Build: compiler, CMake/Ninja, QtCore/Gui/Quick incl. the private headers a QPA plugin needs, Linguist tools.
QT_DEV="build-essential cmake ninja-build pkg-config qt6-base-dev qt6-base-private-dev qt6-declarative-dev
qt6-tools-dev qt6-tools-dev-tools qt6-l10n-tools libfontconfig-dev"
# Runtime (also on the device): QML modules the apps import (QtQuick, QtQuick.Window; as inkpad-office), CA
# certificates (launcher weather over HTTPS), fonts. Not Qt Virtual Keyboard: it pulls ~130 MB of codecs through
# Qt Multimedia; the launcher has its own small keyboard (qt/launcher/qml/Keyboard.qml).
QT_RUNTIME="qml6-module-qtquick qml6-module-qtquick-window qml6-module-qtqml-workerscript ca-certificates
fonts-dejavu-core"
[ "${2:-}" = --print-runtime ] && { echo $QT_RUNTIME; exit 0; }
[ -x "$TR/usr/bin/mmdebstrap" ] || python3 "$REPO/tools/debian_toolroot.py" build "$TR"
[ -e "$OUT/usr/bin/cmake" ] && { echo "sdk: $OUT exists (remove it to rebuild)"; exit 0; }
mkdir -p "$REPO/work/qt"
rm -rf "$OUT"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" mmdebstrap --mode=root --variant=minbase --architectures="$ARCH" \
	--include="$(echo $QT_DEV $QT_RUNTIME | tr ' ' ',')" \
	--customize-hook="mkdir -p \"\$1/work\" \"\$1/repo\"" \
	--customize-hook="rm -rf \"\$1\"/var/cache/apt/archives/*.deb \"\$1\"/var/lib/apt/lists/*" \
	trixie "/work/qt/sdk-$ARCH"
du -sh "$OUT" 2>/dev/null || true
