#!/bin/sh
# debian/koreader-deb.sh [OUTDIR]: KOReader for the B6's Debian root, from KOReader's own arm64 release package.
#
# KOReader publishes koreader_VERSION_arm64.deb (generic glibc build; bundles its libraries in /usr/lib/koreader).
# Its control file depends on X11/Wayland/GBM for the desktop (SDL) frontend, which the B6 port does not use (einkd
# framebuffer and input, koreader/frontend/device/b6): installed as is, apt would pull in Mesa and the graphics
# stack. This repacks the same files with Depends: libc6 only, version VERSION+b6.N (sorts after upstream's).
# The download is pinned by SHA-256 (GitHub's release digest); the binaries are checked for ARMv8.0
# (tools/armv80_check.py: Alpine's own build died with SIGILL on the Cortex-A53). Built with dpkg-deb in the
# Debian tool root. Output: OUTDIR (default work/debian/pkgs)/koreader_VERSION+b6.N_arm64.deb; prints its path.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
KO_VERSION=${KO_VERSION:-2026.07.1-1}
KO_SHA256=${KO_SHA256:-b30c0d726aae3239cedf5a453642996ea53c2b1ed1b70ab679b4f5d972bccaf4}
B6REV=1
OUT=${1:-$REPO/work/debian/pkgs}
TR=${TOOLROOT:-$REPO/work/debian/toolroot}
W=$REPO/work/debian/koreader
TAG=v${KO_VERSION%-*}
SRC=$W/koreader_${KO_VERSION}_arm64.deb
VER="$KO_VERSION+b6.$B6REV"
NAME="koreader_${VER}_arm64.deb"

case $OUT in "$REPO"/work/*) ;; *) echo "OUTDIR must be under work/ (tool root sees only work/)" >&2; exit 1 ;; esac
mkdir -p "$W" "$OUT"
if [ -s "$OUT/$NAME" ] && [ "$OUT/$NAME" -nt "$0" ]; then echo "$OUT/$NAME"; exit 0; fi
if ! echo "$KO_SHA256  $SRC" | sha256sum -c - > /dev/null 2>&1; then
	curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors -o "$SRC.part" "https://github.com/koreader/koreader/releases/download/$TAG/koreader_${KO_VERSION}_arm64.deb"
	echo "$KO_SHA256  $SRC.part" | sha256sum -c - > /dev/null || { echo "koreader: SHA-256 mismatch" >&2; exit 1; }
	mv "$SRC.part" "$SRC"
fi
in_tr() { echo "/work/${1#"$REPO"/work/}"; }
P=$W/pkg
rm -rf "$P"
mkdir -p "$P"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" dpkg-deb -R "$(in_tr "$SRC")" "$(in_tr "$P")"
[ -x "$P/usr/lib/koreader/luajit" ] || { echo "koreader: unexpected package layout" >&2; exit 1; }
python3 "$REPO/tools/armv80_check.py" "$P/usr/lib/koreader" > /dev/null || {
	echo "koreader: ARMv8.1+ instructions found (tools/armv80_check.py)" >&2; exit 1; }
C=$P/DEBIAN/control
# control: our version and dependencies; everything else as upstream
python3 - "$C" "$VER" <<'EOF'
import sys
path, ver = sys.argv[1], sys.argv[2]
out = []
for line in open(path).read().splitlines():
    k = line.split(":", 1)[0]
    if k == "Version":
        line = "Version: " + ver
    elif k in ("Depends", "Recommends", "Suggests"):
        continue
    out.append(line)
i = next(n for n, l in enumerate(out) if l.startswith("Version:"))
out.insert(i + 1, "Depends: libc6 (>= 2.34)")
open(path, "w").write("\n".join(out) + "\n")
EOF
python3 "$REPO/tools/debian_toolroot.py" run "$TR" dpkg-deb --root-owner-group -Zxz --build "$(in_tr "$P")" \
	"$(in_tr "$OUT")/$NAME" > /dev/null
rm -rf "$P"
echo "$OUT/$NAME"
