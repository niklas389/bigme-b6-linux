#!/usr/bin/env bash
# Add an AVB hash footer to a boot image, like the stock images carry (docs/first-boot.md): without one LK never
# loads the header (ASSERT g_boot_info.hdr_loaded). boot is a chained partition in vbmeta_x; we cannot sign with
# Bigme's key, so we sign with a local test key: on the unlocked (orange) device libavb reports the key mismatch
# as an allowed verification error and boots. Partition size and the com.android.build.boot.* properties are
# copied from the stock template.
# Usage: tools/avb_footer.sh TEMPLATE.img IMAGE.img
set -euo pipefail
TEMPLATE=${1:?usage: $0 template.img image.img}
OUT=${2:?usage: $0 template.img image.img}
REPO=$(cd "$(dirname "$0")/.." && pwd)
AVBTOOL=${AVBTOOL:-avbtool}
command -v "$AVBTOOL" >/dev/null || { echo "avbtool not found; LK refuses images without an AVB footer" >&2; exit 1; }
INFO=$("$AVBTOOL" info_image --image "$TEMPLATE")
PART_SIZE=$(echo "$INFO" | awk '/^Image size:/{print $3; exit}')
KEY=$REPO/work/avb/test-rsa2048.pem
[ -f "$KEY" ] || { mkdir -p "$(dirname "$KEY")"; openssl genrsa -out "$KEY" 2048 2>/dev/null; }
PROPS=()
while IFS= read -r p; do PROPS+=(--prop "$p"); done < <(echo "$INFO" |
	sed -nE "s/^ +Prop: (com\.android\.build\.boot\.[a-z_]+) -> '(.*)'$/\1:\2/p")
"$AVBTOOL" add_hash_footer --image "$OUT" --partition_name boot --partition_size "$PART_SIZE" \
	--algorithm SHA256_RSA2048 --key "$KEY" "${PROPS[@]}"
echo "AVB footer added (partition size $PART_SIZE, test key $KEY)"
