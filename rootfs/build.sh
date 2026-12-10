#!/usr/bin/env bash
# Build the Alpine root filesystem image for the eMMC partition "linux" (p50), on the host,
# without root (docs/rootfs.md).
#
# Usage: rootfs/build.sh [out.img]          (default work/alpine-rootfs.img, plus .img.gz)
#        PROFILE=mainline rootfs/build.sh   root for the mainline kernel on p42 "super" (E3b, docs/rootfs.md
#        "Mainline root"): default work/alpine-mainline.img, label b6main, marker /etc/b6-mainline, no vendor
#        data (no eink_key, no Android chroot), mainline service set
# Env:   BRANCH (default edge), MIRROR, SIZE_MIB (default 1024; grown on the device at first boot),
#        EXTRA_PKGS, TIMEZONE (default Europe/Berlin), FONT, EINK_KEY (as initramfs/build.sh),
#        AUTH_KEYS (default work/ssh/authorized_keys: SSH key login only)
# Needs: apk-tools, qemu-user-static + qemu-user-static-binfmt, util-linux unshare with
#        /etc/subuid + /etc/subgid ranges, e2fsprogs, gpg, curl, aarch64-linux-gnu-gcc/-as/-ld.
#
# Trust: the Alpine release key (fingerprint below) signs the latest-stable minirootfs; its
# /usr/share/apk/keys are the package signing keys apk then checks every index and package against.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
WORK=$REPO/work/rootfs
PROFILE=${PROFILE:-v1}
case $PROFILE in
	v1) OUT=${1:-$REPO/work/alpine-rootfs.img}; LABEL=b6root ;;
	mainline) OUT=${1:-$REPO/work/alpine-mainline.img}; LABEL=b6main ;;
	*) echo "PROFILE: v1 or mainline"; exit 1 ;;
esac
MIRROR=${MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
BRANCH=${BRANCH:-edge}
SIZE_MIB=${SIZE_MIB:-1024}
RELEASE_KEY_FPR=0482D84022F52DF1C4E7CD43293ACD0907D9495A   # Natanael Copa, Alpine releases
PKGS="alpine-base mdevd mdevd-openrc mdev-conf e2fsprogs e2fsprogs-extra dropbear dropbear-openrc tzdata iw wpa_supplicant wireless-regdb font-dejavu font-awesome-free font-awesome-brands ${EXTRA_PKGS:-}"
# Our own packages (tools/abuild-chroot.sh, signed with work/abuild-key), installed with the tag @b6
# from local repositories copied to /var/lib/b6-apk/<name>: "name:repo-dir:package"
B6_APKS=${B6_APKS:-"umtprd:$REPO/work/umtpbuild/repo/build:umtprd koreader:$REPO/work/kobuild/repo/build:koreader"}
TIMEZONE=${TIMEZONE:-Europe/Berlin}

missing=0
need() { command -v "$1" >/dev/null || { echo "missing: $1 (pacman -S $2)"; missing=1; }; }
need apk apk-tools
need qemu-aarch64-static qemu-user-static
need mke2fs e2fsprogs
need gpg gnupg
need unshare util-linux
[ -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ] || { echo "missing: binfmt for aarch64 (pacman -S qemu-user-static-binfmt)"; missing=1; }
[ $missing = 0 ] || exit 1

mkdir -p "$WORK/dl"
# 1. Trust anchor -> apk keys
DL=$WORK/dl
REL=$MIRROR/latest-stable/releases/aarch64
curl -fsSL -o "$DL/latest-releases.yaml" "$REL/latest-releases.yaml"
MINI=$(awk '/flavor: alpine-minirootfs/{f=1} f&&/file:/{print $2; exit}' "$DL/latest-releases.yaml")
SUM=$(awk '/flavor: alpine-minirootfs/{f=1} f&&/sha256:/{print $2; exit}' "$DL/latest-releases.yaml")
[ -n "$MINI" ] && [ -n "$SUM" ] || { echo "minirootfs not found in latest-releases.yaml"; exit 1; }
[ -s "$DL/$MINI" ] || curl -fsSL -o "$DL/$MINI" "$REL/$MINI"
curl -fsSL -o "$DL/$MINI.asc" "$REL/$MINI.asc"
curl -fsSL -o "$DL/release-key.asc" https://alpinelinux.org/keys/ncopa.asc
echo "$SUM  $DL/$MINI" | sha256sum -c --quiet
GH=$(mktemp -d)
trap 'rm -rf "$GH"' EXIT
gpg -q --homedir "$GH" --import "$DL/release-key.asc" 2>/dev/null
gpg -q --homedir "$GH" --status-fd 1 --verify "$DL/$MINI.asc" "$DL/$MINI" 2>/dev/null |
	grep -q "^\[GNUPG:\] VALIDSIG $RELEASE_KEY_FPR " || { echo "minirootfs signature check failed"; exit 1; }
rm -rf "$WORK/keys" && mkdir -p "$WORK/keys"
tar -xzf "$DL/$MINI" -C "$WORK/keys" --strip-components=5 --wildcards --no-wildcards-match-slash \
	'./usr/share/apk/keys/*.rsa.pub'
[ "$(ls "$WORK/keys"/*.rsa.pub | wc -l)" -ge 5 ] || { echo "apk keys not found in $MINI"; exit 1; }
echo "trust: $MINI signed by $RELEASE_KEY_FPR, $(ls "$WORK/keys" | wc -l) apk keys"

# 2. Our files
STAGE=$WORK/stage
rm -rf "$STAGE" && mkdir -p "$STAGE/usr/local/bin" "$STAGE/usr/share/einkd"
cp -a "$HERE/overlay/." "$STAGE/"
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
OUT=$STAGE/usr/local/bin CC=$CC STRIP=$STRIP bash "$REPO/einkd/build.sh" >/dev/null
# LVGL apps (status bar, launcher)
CC=$CC STRIP=$STRIP bash "$REPO/ui/build.sh" aarch64 >/dev/null
install -m 0755 "$REPO/work/ui/aarch64/b6-statusbar" "$REPO/work/ui/aarch64/b6-launcher" \
	"$REPO/work/ui/aarch64/b6-overlay" "$REPO/work/ui/aarch64/b6-settings" "$REPO/work/ui/aarch64/b6-screen" \
	"$STAGE/usr/local/bin/"
# build id for the Settings app's Info page
mkdir -p "$STAGE/etc"
# (a release tag such as v1 when the tree is at one, else tag-N-gHASH or the hash; -dirty: uncommitted)
echo "$(date -u +%Y-%m-%d) $(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo unknown)" \
	> "$STAGE/etc/b6-release"
for p in eink-test evdump b6keys b6slot b6net b6light; do
	"$CC" -static -Os -Wall -Wextra -Werror -o "$STAGE/usr/local/bin/$p" "$REPO/initramfs/$p.c"
	"$STRIP" "$STAGE/usr/local/bin/$p"
done
# POSIX message queue shim for umtprd (kernel without CONFIG_POSIX_MQUEUE)
mkdir -p "$STAGE/usr/local/lib"
"$CC" -O2 -Wall -Wextra -Werror -fPIC -shared -nostdlib -ffreestanding -fvisibility=hidden \
	-o "$STAGE/usr/local/lib/libb6mq.so" "$HERE/umtp/b6mq.c"
${AS:-aarch64-linux-gnu-as} -o "$WORK/rb.o" "$REPO/initramfs/reboot-bootloader.S"
${LD:-aarch64-linux-gnu-ld} -static -o "$STAGE/usr/local/bin/reboot-bootloader" "$WORK/rb.o"
FONT=${FONT:-/usr/share/kbd/consolefonts/Lat2-Terminus16.psfu.gz}
case $FONT in
	*.gz) gzip -dc "$FONT" > "$STAGE/usr/share/einkd/font.psf" ;;
	*) install -m 0644 "$FONT" "$STAGE/usr/share/einkd/font.psf" ;;
esac
# The kernel reads the Regal licence file from the current root (docs/eink-driver.md)
EINK_KEY=${EINK_KEY:-$REPO/work/super/vendor/system/eink_key}
if [ "$PROFILE" = v1 ] && [ -f "$EINK_KEY" ]; then
	mkdir -p "$STAGE/vendor/system"
	install -m 0644 "$EINK_KEY" "$STAGE/vendor/system/eink_key"
	echo "eink_key included: this image contains vendor data; do not share it."
fi
# Default image after Shutdown (b6-power; KOReader's plugin b6offscreen sets another): kept out of git,
# taken from OFF_SCREEN if that file exists, else Shutdown shows "Switched off" as text.
OFF_SCREEN=${OFF_SCREEN:-$REPO/work/off-screen.png}
if [ -f "$OFF_SCREEN" ]; then
	install -D -m 0644 "$OFF_SCREEN" "$STAGE/usr/local/share/b6/off-screen.png"
else
	echo "build.sh: no $OFF_SCREEN, Shutdown shows text" >&2
fi
# UI fonts (docs/ui-design.md): Tabler Icons (MIT, fetched by ui/fetch-fonts.sh) and Noto Sans from the
# koreader package (a link: no second copy)
TABLER=${TABLER:-$REPO/work/src/fonts/x/usr/share/fonts/tabler}
if [ -f "$TABLER/tabler-icons-200.ttf" ]; then
	for f in tabler-icons-200.ttf tabler-icons.ttf LICENSE; do
		install -D -m 0644 "$TABLER/$f" "$STAGE/usr/share/fonts/tabler/$f"
	done
else
	echo "build.sh: no Tabler Icons in $TABLER (run ui/fetch-fonts.sh), the UI shows no icons" >&2
fi
ln -sfn ../../lib/koreader/fonts/noto "$STAGE/usr/share/fonts/noto"
# KOReader port (Lua; KOReader itself comes from the koreader package): docs/user-environment.md
mkdir -p "$STAGE/usr/local/share/koreader-b6"
cp -r "$REPO/koreader/frontend" "$REPO/koreader/plugins" "$STAGE/usr/local/share/koreader-b6/"
# SSH keys (public only, gitignored): with work/ssh/authorized_keys the image allows key login only,
# on all interfaces; without it: USB tunnel only, password login (rootfs/overlay/etc/conf.d/dropbear).
AUTH_KEYS=${AUTH_KEYS:-$REPO/work/ssh/authorized_keys}
if [ -s "$AUTH_KEYS" ]; then
	install -d -m 0700 "$STAGE/root/.ssh"
	install -m 0600 "$AUTH_KEYS" "$STAGE/root/.ssh/authorized_keys"
	printf '%s\n' "# SSH: key login only (-s), all interfaces; keys in /root/.ssh/authorized_keys (rootfs/build.sh)" \
		'DROPBEAR_OPTS="-s"' > "$STAGE/etc/conf.d/dropbear"
	echo "ssh: $(grep -c . "$AUTH_KEYS") authorized key(s), key login only"
fi
# Android chroot (fuelgauged, connsys/WiFi daemons, modules, firmware) from the super dump (rootfs/android-chroot.sh)
if [ "$PROFILE" = mainline ]; then
	echo "mainline profile: no Android chroot (no fuelgauged; WiFi through b6-consys + mt76)"
	# CONNSYS firmware for b6-consys (W3, docs/wifi-mainline.md): from the device's own vendor partition
	FW="$REPO/work/super/vendor/firmware"
	if [ -f "$FW/soc1_0_ram_mcu_1_1_hdr.bin" ]; then
		mkdir -p "$STAGE/lib/firmware"
		for f in soc1_0_patch_mcu_1_1_hdr.bin soc1_0_ram_mcu_1_1_hdr.bin soc1_0_ram_bt_1_1_hdr.bin \
			soc1_0_ram_wifi_1_1_hdr.bin WIFI_RAM_CODE_soc1_0_1_1.bin WMT_SOC.cfg; do
			cp "$FW/$f" "$STAGE/lib/firmware/"
		done
	else
		echo "no work/super/vendor/firmware: image without CONNSYS firmware"
	fi
elif [ -f "$REPO/work/super/vendor/bin/fuelgauged" ] && [ -d "$REPO/work/super/system/system/apex" ]; then
	bash "$HERE/android-chroot.sh" "$STAGE/opt/android"
else
	echo "no work/super system+vendor: image without fuelgauged (battery capacity stays -1)"
fi

# Mainline root: marker for the mainline init's handover (mainline/init-test.c), own hostname
if [ "$PROFILE" = mainline ]; then
	echo "mainline root for slot A (docs/rootfs.md)" > "$STAGE/etc/b6-mainline"
	echo "b6-mainline" > "$STAGE/etc/hostname"
	# No working kernel suspend on mainline yet (2026-12-09: "mem" never resumed, ~80 mA all night):
	# no auto sleep, and b6-suspend refuses system sleep
	sed -i -e 's/^AUTO_SLEEP=.*/AUTO_SLEEP=0/' "$STAGE/etc/b6-power.conf"
	printf '%s\n' "" "# mainline root: kernel suspend does not resume yet (2026-12-09); b6-suspend only logs" \
		"SYSTEM_SLEEP=no" >> "$STAGE/etc/b6-power.conf"
	printf '%s\n' "# mainline root: p42 \"super\", mounted read-write by the mainline init (mainline/init-test.c)" \
		"/dev/mmcblk0p42	/	ext4	rw,noatime	0 1" > "$STAGE/etc/fstab"
fi

# Local repositories for @b6 packages
B6_PKGS=""
for e in $B6_APKS; do
	name=${e%%:*} rest=${e#*:}
	dir=${rest%:*} pkg=${rest##*:}
	if [ -f "$dir/aarch64/APKINDEX.tar.gz" ] && ls "$REPO"/work/abuild-key/*.rsa.pub > /dev/null 2>&1; then
		mkdir -p "$STAGE/var/lib/b6-apk/$name" "$STAGE/etc/apk/keys"
		cp -r "$dir/aarch64" "$STAGE/var/lib/b6-apk/$name/"
		cp "$REPO"/work/abuild-key/*.rsa.pub "$STAGE/etc/apk/keys/"
		B6_PKGS="$B6_PKGS $pkg@b6"
	else
		echo "no local repository $dir (tools/abuild-chroot.sh): image without $pkg"
	fi
done

# 3. Install packages, configure, make the ext4 image (inside a user namespace)
# binfmt may be registered without the F flag: then the interpreter must exist inside the chroot
QEMU=$(command -v qemu-aarch64-static) B6_PKGS="$B6_PKGS" PROFILE=$PROFILE LABEL=$LABEL unshare --map-root-user --map-auto --mount -- sh "$HERE/populate.sh" \
	"$WORK/root" "$WORK/keys" "$MIRROR" "$BRANCH" "$STAGE" "$OUT" "$SIZE_MIB" "$TIMEZONE" $PKGS
gzip -1 -c "$OUT" > "$OUT.gz"
ls -l "$OUT" "$OUT.gz"
sha256sum "$OUT"
