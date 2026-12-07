#!/usr/bin/env bash
# Build Alpine's koreader package for the B6's Cortex-A53 (ARMv8.0), on the host, without root.
#
# Alpine's package is built with koreader-base's emulator default -march=native and dies with SIGILL
# on ARMv8.0 (docs/user-environment.md "KOReader port"). This builds the same aports recipe with
# KOReader's own Cortex-A53 flags in an Alpine aarch64 chroot (qemu-user, user namespace) and checks
# the result with tools/armv80_check.py. Output: a signed apk repository in work/kobuild/repo
# (install with the tag @b6 so Alpine's package never replaces it; docs/user-environment.md).
#
# Usage: koreader/build-apk.sh              (long: hours under qemu; log in work/kobuild/build.log)
# Env:   APORTS_COMMIT (aports commit of the recipe), JOBS (default nproc), MIRROR, BRANCH (edge)
# Needs: what rootfs/build.sh needs (run it once first: it provides the verified apk keys).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
W=$REPO/work/kobuild
R=$W/root
KEYS=$REPO/work/rootfs/keys
MIRROR=${MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
BRANCH=${BRANCH:-edge}
JOBS=${JOBS:-$(nproc)}
# Recipe pinned: aports commit of koreader 2026.07.2-r0 and the sha256 of its files
APORTS_COMMIT=${APORTS_COMMIT:-fe9c232562b86a8a25daa41023d9438becb1716b}
APKBUILD_SHA256=${APKBUILD_SHA256:-9f2de3efe94c0850c5d6fc11d6cf1ce14a89938c97069780790437378aebcd01}
# KOReader's own Cortex-A53 flags (koreader-base Makefile.defs ARM64_A53_ARCH)
ARCH_FLAGS="-march=armv8-a+crc+crypto -mtune=cortex-a53"
PKGREL=100

[ -d "$KEYS" ] && ls "$KEYS"/*.rsa.pub > /dev/null 2>&1 || { echo "no apk keys in $KEYS: run rootfs/build.sh once"; exit 1; }
QEMU=$(command -v qemu-aarch64-static) || { echo "missing qemu-aarch64-static"; exit 1; }
mkdir -p "$W/recipe"

# 1. Recipe from aports, with our three changes
A=https://gitlab.alpinelinux.org/alpine/aports/-/raw/$APORTS_COMMIT/community/koreader
for f in APKBUILD koreader-sh-enable-ko-multiuser.patch; do
	curl -fsSL -o "$W/recipe/$f" "$A/$f"
done
# the recipe's sha512sums then pin the KOReader source tarball
echo "$APKBUILD_SHA256  $W/recipe/APKBUILD" | sha256sum -c --quiet
grep -q '^pkgrel=0$' "$W/recipe/APKBUILD" && grep -q '	make TARGET= KODEBUG= VERBOSE=$' "$W/recipe/APKBUILD" ||
	{ echo "APKBUILD changed upstream: check the edits below"; exit 1; }
sed -i \
	-e "s/^pkgrel=0$/pkgrel=$PKGREL/" \
	-e "s|^	make TARGET= KODEBUG= VERBOSE=$|	make TARGET= KODEBUG= VERBOSE= TARGET_CFLAGS=\"$ARCH_FLAGS\"|" \
	-e 's/^arch="x86_64 aarch64"$/arch="aarch64"\noptions="!check" # bigme-b6-linux: tests take hours under qemu/' \
	"$W/recipe/APKBUILD"
sed -i "1a # bigme-b6-linux: rebuilt for ARMv8.0 ($ARCH_FLAGS), pkgrel $PKGREL; koreader/build-apk.sh" "$W/recipe/APKBUILD"
grep -n 'TARGET_CFLAGS\|pkgrel=\|options=' "$W/recipe/APKBUILD"

# 2. Build chroot (kept between runs)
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
rm -rf "$R/build/koreader"
mkdir -p "$R/build/koreader" "$R/build/repo"
cp "$W/recipe/"* "$R/build/koreader/"

# 3. Build (inside the chroot as namespace root: abuild -F; key generated once, kept in the chroot)
unshare --map-root-user --map-auto --mount -- sh -euc '
	R=$1 JOBS=$2
	mount --rbind /dev "$R/dev" 2>/dev/null || mount --bind /dev/null "$R/dev/null"
	mount --rbind /proc "$R/proc"
	mount -t tmpfs tmpfs "$R/tmp"
	exec chroot "$R" /usr/bin/env -i PATH=/usr/sbin:/usr/bin:/sbin:/bin HOME=/root JOBS="$JOBS" \
		PACKAGER="bigme-b6-linux build <b6@localhost>" sh -euc "
		C=/root/.config/abuild
		ls \$C/b6@localhost-*.rsa > /dev/null 2>&1 || abuild-keygen -a -n -q
		cp \$C/b6@localhost-*.rsa.pub /etc/apk/keys/
		grep -q ^JOBS= \$C/abuild.conf || printf \"JOBS=%s\\nexport MAKEFLAGS=-j%s\\n\" \$JOBS \$JOBS >> \$C/abuild.conf
		cd /build/koreader
		abuild -F -r -P /build/repo
	"
' sh "$R" "$JOBS" 2>&1 | tee "$W/build.log"

# 4. Result: repository + public key, ISA check
rm -rf "$W/repo"
cp -r "$R/build/repo" "$W/repo"
cp "$R"/root/.config/abuild/b6@localhost-*.rsa.pub "$W/repo/"
APK=$(ls "$W"/repo/*/aarch64/koreader-[0-9]*-r$PKGREL.apk | head -1)
rm -rf "$W/check" && mkdir -p "$W/check"
tar -C "$W/check" -xzf "$APK" 2>/dev/null
python3 "$REPO/tools/armv80_check.py" "$W/check/usr/lib/koreader"
echo "built: $APK"
