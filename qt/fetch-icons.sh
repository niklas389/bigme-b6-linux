#!/usr/bin/env bash
# Material Symbols Rounded (Google, Apache-2.0): the icon font of the B6 Qt apps (docs/system-app.md), variable
# axes FILL (0 outline, 1 filled), wght, GRAD, opsz. Pinned commit + SHA-256; into work/src/fonts/material/
# (not in git). debian/build.sh installs it to /usr/share/fonts/material/ with the license.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=$REPO/work/src/fonts/material
COMMIT=10ecc14790612ca8fd164e3f4ffe9c16fc50d5b7      # google/material-design-icons, 2026-10-23
BASE=https://raw.githubusercontent.com/google/material-design-icons/$COMMIT
NAME='MaterialSymbolsRounded[FILL,GRAD,opsz,wght]'
declare -A SUM=(
	[MaterialSymbolsRounded.ttf]=7e74e36533ccee12c2b81e75bfcf3ccf123d3bb7e7e46d65d94445f23db0c97c
	[MaterialSymbolsRounded.codepoints]=a7404d9e5a1b63f496cf05ace45d386075886b5a7f123fba9f29527cb6006fde
	[LICENSE]=58d1e17ffe5109a7ae296caafcadfdbe6a7d176f0bc4ab01e12a689b0499d8bd
)
declare -A SRC=(
	[MaterialSymbolsRounded.ttf]="variablefont/$NAME.ttf"
	[MaterialSymbolsRounded.codepoints]="variablefont/$NAME.codepoints"
	[LICENSE]=LICENSE
)
mkdir -p "$OUT"
for f in "${!SUM[@]}"; do
	if ! echo "${SUM[$f]}  $OUT/$f" | sha256sum -c --status 2>/dev/null; then
		url=$BASE/$(echo "${SRC[$f]}" | sed 's/\[/%5B/; s/\]/%5D/')
		curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors -o "$OUT/$f.part" "$url"
		echo "${SUM[$f]}  $OUT/$f.part" | sha256sum -c --status || { echo "fetch-icons: $f: SHA-256 mismatch" >&2; rm -f "$OUT/$f.part"; exit 1; }
		mv "$OUT/$f.part" "$OUT/$f"
	fi
done
echo "material symbols: $OUT"
