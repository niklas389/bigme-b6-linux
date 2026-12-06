#!/usr/bin/env bash
# Pull the e-ink / display relevant parts of vendor, odm and system_ext out of
# a raw super.bin dump, without a running or rooted device.
#
# Needs: python3, and erofs-utils (fsck.erofs) or e2fsprogs (debugfs) depending
# on the filesystem. Arch: pacman -S erofs-utils e2fsprogs
#
# Usage: tools/collect_vendor.sh /path/to/super.bin [slot]   (slot defaults to a)
#        EXTRA_PARTS="system product" tools/collect_vendor.sh super.bin   (also scan system/product)
# Output: work/super/ (extracted images + trees, gitignored)
#         work/b6_vendor_eink.tgz (small archive to share for analysis)
set -euo pipefail

SUPER=${1:?usage: $0 super.bin [slot]}
SLOT=${2:-a}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=${WORK:-$HERE/../work/super}
mkdir -p "$WORK"

python3 "$HERE/lpextract.py" "$SUPER" --list | tee "$WORK/partitions.txt"

PARTS=()
for p in vendor odm system_ext vendor_dlkm odm_dlkm ${EXTRA_PARTS:-}; do
  grep -qE "^\s+${p}_${SLOT}\s" "$WORK/partitions.txt" && PARTS+=("${p}_${SLOT}")
done
python3 "$HERE/lpextract.py" "$SUPER" -o "$WORK" "${PARTS[@]}"

unpack() {  # image -> directory
  local img=$1 dir=$2
  rm -rf "$dir"; mkdir -p "$dir"
  if [ "$(od -An -tx4 -j1024 -N4 "$img" | tr -d ' ')" = "e0f5e1e2" ]; then
    fsck.erofs --extract="$dir" "$img" >/dev/null
  else
    debugfs -R "rdump / $dir" "$img" >/dev/null 2>&1
  fi
}

for p in "${PARTS[@]}"; do
  echo "unpack $p"
  unpack "$WORK/$p.img" "$WORK/${p%_"$SLOT"}"
done

cd "$WORK"
TREES=$(for p in "${PARTS[@]}"; do echo "${p%_"$SLOT"}"; done)

# Every file mentioning the e-ink driver, its key, the waveform or the EPD PMIC
grep -rlaiE "eink|waveform|epdc|tps65185|SYV7[67]6|regal" $TREES 2>/dev/null | sort > eink_files.txt || true
echo "$(wc -l < eink_files.txt) files mention eink-related strings (eink_files.txt)"

# Small archive: init scripts, HAL manifests, display/graphics HALs, the eink hits.
# Excludes eink_key and waveform data on purpose (proprietary / licence material).
{
  for t in $TREES; do
    for d in etc/init etc/vintf etc/permissions build.prop etc/build.prop lib64/hw lib/hw bin/hw; do
      [ -e "$t/$d" ] && find "$t/$d" -type f
    done
  done
  cat eink_files.txt
} | grep -viE "eink_key|waveform\.bin|\.awf$" | sort -u > archive_list.txt

tar -czf ../b6_vendor_eink.tgz -T archive_list.txt
ls -lh ../b6_vendor_eink.tgz
echo "Share work/b6_vendor_eink.tgz for analysis. Do not commit anything under work/."
