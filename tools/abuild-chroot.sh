#!/usr/bin/env bash
# Build an Alpine package (aarch64) from a recipe directory, on the host, without root:
# Alpine aarch64 chroot under qemu-user in a user namespace, abuild -F.
#
# Usage: tools/abuild-chroot.sh RECIPE_DIR WORK_DIR
#   RECIPE_DIR  APKBUILD + local sources (copied; sha512sums must match)
#   WORK_DIR    chroot in WORK_DIR/root (created once, kept), result: signed repository in
#               WORK_DIR/repo with the public key (install on the device with the tag @b6)
# Signing key: work/abuild-key (created on the first run, shared by all our packages).
# Env: JOBS (default nproc), MIRROR, BRANCH (edge). Needs: rootfs/build.sh run once (apk keys).
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
RECIPE=$(cd "$1" && pwd)
W=$(mkdir -p "$2" && cd "$2" && pwd)
R=$W/root
KEY=$REPO/work/abuild-key
KEYS=$REPO/work/rootfs/keys
MIRROR=${MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
BRANCH=${BRANCH:-edge}
JOBS=${JOBS:-$(nproc)}
PKG=$(sed -n 's/^pkgname=//p' "$RECIPE/APKBUILD")

ls "$KEYS"/*.rsa.pub > /dev/null 2>&1 || { echo "no apk keys in $KEYS: run rootfs/build.sh once"; exit 1; }
QEMU=$(command -v qemu-aarch64-static) || { echo "missing qemu-aarch64-static"; exit 1; }

# 1. Chroot (kept between runs)
if [ ! -x "$R/usr/bin/abuild" ]; then
	rm -rf "$R"
	unshare --map-root-user --map-auto --mount -- sh -euc '
		R=$1 KEYS=$2 MIRROR=$3 BRANCH=$4 QEMU=$5
		mkdir -p "$R/dev" "$R/proc" "$R/usr/bin"
		cp "$QEMU" "$R/usr/bin/qemu-aarch64-static"
		touch "$R/dev/null"
		mount --bind /dev/null "$R/dev/null"
		mount --rbind /proc "$R/proc"
		apk --root "$R" --arch aarch64 --initdb --keys-dir "$KEYS" --no-interactive \
			-X "$MIRROR/$BRANCH/main" -X "$MIRROR/$BRANCH/community" add alpine-base alpine-sdk
		printf "%s\n" "$MIRROR/$BRANCH/main" "$MIRROR/$BRANCH/community" > "$R/etc/apk/repositories"
	' sh "$R" "$KEYS" "$MIRROR" "$BRANCH" "$QEMU"
fi
cp /etc/resolv.conf "$R/etc/resolv.conf"
C=$R/root/.config/abuild
mkdir -p "$C"
if ls "$KEY"/*.rsa > /dev/null 2>&1; then
	cp "$KEY"/*.rsa "$KEY"/*.rsa.pub "$C/"
	printf 'PACKAGER_PRIVKEY="/root/.config/abuild/%s"\n' "$(basename "$(ls "$KEY"/*.rsa)")" > "$C/abuild.conf"
fi
printf 'JOBS=%s\nexport MAKEFLAGS=-j%s\n' "$JOBS" "$JOBS" >> "$C/abuild.conf"
rm -rf "$R/build/$PKG"
mkdir -p "$R/build/$PKG" "$R/build/repo"
rm -f "$R"/build/repo/*/aarch64/"$PKG"-[0-9]*.apk    # only the new build in the result
cp "$RECIPE"/* "$R/build/$PKG/"

# 2. Build (namespace root; key generated if none)
unshare --map-root-user --map-auto --mount -- sh -euc '
	R=$1 PKG=$2
	mount --rbind /dev "$R/dev" 2>/dev/null || mount --bind /dev/null "$R/dev/null"
	mount --rbind /proc "$R/proc"
	mount -t tmpfs tmpfs "$R/tmp"
	exec chroot "$R" /usr/bin/env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root PKG="$PKG" \
		PACKAGER="bigme-b6-linux build <b6@localhost>" sh -euc "
		C=/root/.config/abuild
		ls \$C/*.rsa > /dev/null 2>&1 || abuild-keygen -a -n -q
		cp \$C/*.rsa.pub /etc/apk/keys/
		cd /build/\$PKG
		abuild -F -r -P /build/repo
	"
' sh "$R" "$PKG" 2>&1 | tee "$W/build.log"

# 3. Key and repository out
mkdir -p "$KEY"
ls "$KEY"/*.rsa > /dev/null 2>&1 || cp "$C"/*.rsa "$C"/*.rsa.pub "$KEY/"
rm -rf "$W/repo"
cp -r "$R/build/repo" "$W/repo"
cp "$KEY"/*.rsa.pub "$W/repo/"
ls "$W"/repo/*/aarch64/"$PKG"-[0-9]*.apk
