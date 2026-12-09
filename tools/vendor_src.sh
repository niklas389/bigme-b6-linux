#!/bin/sh
# Fetch MediaTek's connectivity driver sources (GPL, published by Motorola) and check out the versions that match
# the B6's stock modules (docs/vendor-sources.md). Read-only for the device; writes only below work/src/moto
# (gitignored). Re-running updates the clones and resets the worktrees to the pinned commits.
# Usage: tools/vendor_src.sh [--self-test]
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
DEST=$REPO/work/src/moto
URL=https://github.com/MotorolaMobilityLLC/vendor-mediatek-kernel_modules-connectivity

# name  repository suffix  pinned commit (Motorola g23, UHAS34.29-3, "add for CR136")  stock module
PINS="gen4m wlan-core-gen4m f72d1f101aae82da581add5e4cf87d52f5174c0f wlan_drv_gen4m.ko
common common 8c858eae50cbbb9b86008038f7b124761506baaf wmt_drv.ko,wmt_chrdev_wifi.ko
bt-mt66xx bt-mt66xx 2a851b310d43afd104a0379e552c23a58eef69ab bt_drv_connac1x.ko"

if [ "${1:-}" = "--self-test" ]; then
    # format check of the pin table only (no network)
    echo "$PINS" | while read -r n r c m; do
        case $c in *[!0-9a-f]*) echo "bad commit $c"; exit 1;; esac
        [ ${#c} -eq 40 ] || { echo "short commit $c"; exit 1; }
        [ -n "$n" ] && [ -n "$r" ] && [ -n "$m" ] || exit 1
    done
    echo "vendor_src self-test OK"
    exit 0
fi

mkdir -p "$DEST"
echo "$PINS" | while read -r n r c m; do
    if [ -d "$DEST/$n.git" ]; then
        git -C "$DEST/$n.git" fetch -q origin '+refs/heads/*:refs/heads/*'
    else
        git clone -q --bare "$URL-$r.git" "$DEST/$n.git"
    fi
    wt=$DEST/$n-b6
    if [ -d "$wt" ]; then
        git -C "$wt" checkout -q --detach "$c"
    else
        git -C "$DEST/$n.git" worktree add -q --detach "$wt" "$c"
    fi
    echo "$n: $wt at $(git -C "$wt" log -1 --format='%h %cs %s' | cut -c1-60) (stock $m)"
done
