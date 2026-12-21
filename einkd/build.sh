#!/usr/bin/env bash
# Cross-build einkd, einkctl and einkterm as static aarch64 binaries into work/einkd/.
# Push to the device: ssh root@172.16.42.1 'cat > /usr/local/bin/einkd' < work/einkd/einkd
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$HERE/../work/einkd}
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
mkdir -p "$OUT"
for p in einkd einkctl einkterm; do
  "$CC" -static -O2 -Wall -Wextra -Werror -o "$OUT/$p" "$HERE/$p.c" -lm -pthread
  "$STRIP" "$OUT/$p"
done
ls -l "$OUT"/einkd "$OUT"/einkctl "$OUT"/einkterm
