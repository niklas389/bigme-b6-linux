#!/bin/sh
# mainline/fetch.sh: the downloads mainline/build.sh needs, pinned by SHA-256 (local builds and CI):
#   kernel.org source  -> work/src/mainline/linux-$KVER (tarball kept in work/src/mainline/dl/)
#   static busybox     -> work/busybox-static (Debian's busybox-static for arm64, from snapshot.debian.org; shell of
#                         the test init in the initramfs)
#   avbtool            -> work/hostbin/avbtool, only when the host has none (AOSP's avbtool.py at a tag; Arch has
#                         it in android-tools, Ubuntu has no package); tools/avb_footer.sh finds it there
# Present and matching files are left alone. A new kernel version needs its SHA-256 here (from kernel.org's
# sha256sums.asc, docs/mainline.md "Kernel version update").
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
KVER=${KVER:-7.4}
case $KVER in
	7.4) KSUM=59e4a4492710120c2bbbb4308a230137d40e5c3addfda656ef443153f02c5db6 ;;
	*) echo "fetch: no SHA-256 pinned for linux-$KVER" >&2; exit 1 ;;
esac
BB_DEB=busybox-static_1.37.0-6+b9_arm64.deb
BB_DEB_SUM=c833be48abfa16bc19c4966ec93e289ff1ce5d2f1476cad3a57bd105378cd15c
BB_SUM=7d93682be37cf6ed46699f6fff546b80bf133cf8ec342c2d04bc23387f78bc34
BB_URL=https://snapshot.debian.org/archive/debian/20261220T000000Z/pool/main/b/busybox/$BB_DEB
M=$REPO/work/src/mainline
mkdir -p "$M/dl"

if [ ! -f "$M/linux-$KVER/Makefile" ]; then
	T=$M/dl/linux-$KVER.tar.xz
	if ! echo "$KSUM  $T" | sha256sum -c --status 2>/dev/null; then
		curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors -o "$T.part" "https://cdn.kernel.org/pub/linux/kernel/v${KVER%%.*}.x/linux-$KVER.tar.xz"
		echo "$KSUM  $T.part" | sha256sum -c --status || { echo "fetch: linux-$KVER: SHA-256 mismatch" >&2; rm -f "$T.part"; exit 1; }
		mv "$T.part" "$T"
	fi
	rm -rf "$M/linux-$KVER.tmp"
	mkdir "$M/linux-$KVER.tmp"
	tar -xJf "$T" -C "$M/linux-$KVER.tmp" --strip-components=1
	mv "$M/linux-$KVER.tmp" "$M/linux-$KVER"
	echo "fetch: linux-$KVER unpacked"
fi

B=$REPO/work/busybox-static
if ! echo "$BB_SUM  $B" | sha256sum -c --status 2>/dev/null; then
	D=$M/dl/bb
	rm -rf "$D" && mkdir -p "$D"
	curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors -o "$D/$BB_DEB" "$BB_URL"
	echo "$BB_DEB_SUM  $D/$BB_DEB" | sha256sum -c --status || { echo "fetch: busybox: SHA-256 mismatch" >&2; exit 1; }
	(cd "$D" && ar x "$BB_DEB" && tar -xJf data.tar.xz ./usr/bin/busybox)
	echo "$BB_SUM  $D/usr/bin/busybox" | sha256sum -c --status || { echo "fetch: busybox binary: SHA-256 mismatch" >&2; exit 1; }
	install -m 0755 "$D/usr/bin/busybox" "$B"
	rm -rf "$D"
	echo "fetch: busybox-static installed"
fi

if ! command -v avbtool > /dev/null 2>&1; then
	A=$REPO/work/hostbin/avbtool
	AVB_TAG=android-16.0.0_r1
	AVB_SUM=e5a664a38db623da00f080219bc0ee60a640a9dc4a872803616fae4938ac749b
	if ! echo "$AVB_SUM  $A" | sha256sum -c --status 2>/dev/null; then
		mkdir -p "$REPO/work/hostbin"
		curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors "https://android.googlesource.com/platform/external/avb/+/refs/tags/$AVB_TAG/avbtool.py?format=TEXT" |
			base64 -d > "$A.part"
		echo "$AVB_SUM  $A.part" | sha256sum -c --status || { echo "fetch: avbtool: SHA-256 mismatch" >&2; rm -f "$A.part"; exit 1; }
		chmod 0755 "$A.part"
		mv "$A.part" "$A"
		echo "fetch: avbtool installed"
	fi
fi
