#!/usr/bin/env bash
# Cross-build einkd, einkctl, einkterm and einkkbd as static aarch64 binaries into work/einkd/.
# Push to the device: tools/b6sh.py /dev/ttyACMx --push work/einkd/einkd /tmp/einkd
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../work/einkd}
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
mkdir -p "$OUT"
for p in einkd einkctl einkterm einkkbd; do
  "$CC" -static -O2 -Wall -Wextra -Werror -o "$OUT/$p" "$HERE/$p.c"
  "$STRIP" "$OUT/$p"
done
ls -l "$OUT"/einkd "$OUT"/einkctl "$OUT"/einkterm "$OUT"/einkkbd
