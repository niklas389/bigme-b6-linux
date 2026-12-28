#!/bin/sh
# debian/build.sh [--rescue] [OUT]: Debian trixie root (arm64, systemd) for the mainline kernel, steps D1-D3 (docs/debian.md).
# Built with mmdebstrap inside the tool root (tools/debian_toolroot.py: no apt/dpkg on the host); output a tarball
# (default work/debian/b6-debian.tar, owners kept) that debian/install.sh unpacks into /debian on p42.
# Contents: minbase + systemd, dropbear (key login only), WiFi (wpa_supplicant, networkd/resolved, regdb), the B6
# scripts shared with the Alpine root (rootfs/overlay: b6-pm, b6-wifi, b6-suspend, b6-battlog, b6-serial and
# their configs), static helpers (b6net, b6light, b6peek, b6keys, reboot-bootloader, umtprd with our FunctionFS
# patch from the verified upstream source as rootfs/umtp/APKBUILD), debian/overlay (units, rc-service shim).
# D3: einkd/einkctl/einkterm, the interim LVGL UI (status bar, launcher, overlay with quick and power menu,
# Settings), KOReader (debian/koreader-deb.sh) with the B6 port (koreader/) as user b6 (uid 1000), fonts,
# locales en_US + de_DE (default en_US.UTF-8).
# --rescue: the minimal rescue system (docs/debian.md "Rescue system", default output work/debian/b6-rescue.tar): without
# KOReader and its port, the reading fonts and b6-kernel (its installation would write a kernel slot); its home
# screen is Settings in rescue mode. The same package versions as the main image. Noto Sans for the UI comes out of the
# KOReader package (on the main system the fonts are KOReader's).
# Not in the tarball (copied on the device by install.sh, never through git): SSH host keys, WiFi networks, the
# WiFi MAC, the per-chip CPU voltages, CONNSYS firmware.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
KIND=main
if [ "${1:-}" = --rescue ]; then KIND=rescue; shift; fi
if [ $KIND = rescue ]; then OUT=${1:-$REPO/work/debian/b6-rescue.tar}; else OUT=${1:-$REPO/work/debian/b6-debian.tar}; fi
TR=$REPO/work/debian/toolroot
STAGE=$REPO/work/debian/stage-$KIND
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
TIMEZONE=${TIMEZONE:-Europe/Berlin}
case $OUT in "$REPO"/work/*) ;; *) echo "OUT must be under $REPO/work (bound into the tool root)" >&2; exit 1 ;; esac

PKGS="systemd systemd-sysv udev dbus systemd-resolved systemd-timesyncd libpam-systemd dropbear iproute2 iw \
wpasupplicant wireless-regdb rfkill bluez kmod procps psmisc util-linux e2fsprogs less ca-certificates tzdata locales \
fonts-dejavu-core polkitd $("$REPO/qt/sdk.sh" arm64 --print-runtime)"
B6_UID=1000

[ -x "$TR/usr/bin/mmdebstrap" ] || python3 "$REPO/tools/debian_toolroot.py" build "$TR"

# 1. our own packages (debian/pkg.sh: the same ones CI publishes) and the stage: what belongs to the image and
#    not to a package (fstab, hostname, hosts), and local extras that may not be redistributed
#    B6_PKGDIR=DIR: finished packages (a published release) instead of building them; exactly one version of each
if [ -n "${B6_PKGDIR:-}" ]; then
	PKGDIR=$B6_PKGDIR
	for p in b6-release b6-base b6-einkd b6-ui b6-ui-fonts b6-koreader-port b6-kernel koreader; do
		n=$(find "$PKGDIR" -maxdepth 1 -name "${p}_*.deb" | wc -l)
		[ "$n" = 1 ] || { echo "$PKGDIR: $n packages ${p}_*.deb, expected 1" >&2; exit 1; }
	done
else
	PKGDIR=$REPO/work/debian/pkgs
	sh "$REPO/debian/pkg.sh" "$PKGDIR" > /dev/null
fi
rm -rf "$STAGE"
mkdir -p "$STAGE/etc" "$STAGE/var/log/journal" "$STAGE/var/cache/b6/pkgs"
for f in etc/fstab etc/hostname etc/hosts etc/b6-mainline etc/default/dropbear; do
	install -D -m 0644 "$REPO/debian/overlay/$f" "$STAGE/$f"
done
cp "$PKGDIR"/b6-release_*.deb "$PKGDIR"/b6-base_*.deb "$PKGDIR"/b6-einkd_*.deb "$PKGDIR"/b6-ui_*.deb \
	"$PKGDIR"/b6-ui-fonts_*.deb "$STAGE/var/cache/b6/pkgs/"
if [ $KIND = main ]; then
cp "$PKGDIR"/b6-koreader-port_*.deb "$STAGE/var/cache/b6/pkgs/"
# the kernel package too when it was built: apt then knows the installed version (its install step does nothing
# in an image build: no boot slots there)
for d in "$PKGDIR"/b6-kernel_*.deb; do if [ -e "$d" ]; then cp "$d" "$STAGE/var/cache/b6/pkgs/"; fi; done
fi
# Bigme's colour-enhance table for einkd (Bigme data, never in git: from the stock system image in work/super)
CTAB=$REPO/work/super/system/system/etc/g_c001
if [ -f "$CTAB" ]; then
	install -D -m 0644 "$CTAB" "$STAGE/usr/share/b6/g_c001"
else
	echo "no colour table (work/super/system missing): einkd runs without colour enhance" >&2
fi
# Amazon Ember (UI font, preferred by etc/fonts/conf.d/60-b6-ui.conf): only from a local copy, never in git
# (Dalton Maag EULA, no redistribution); without it the UI uses Noto Sans
EMBER=${EMBER:-$REPO/work/fonts/amazon-ember}
if [ -f "$EMBER/AmazonEmber_Rg.ttf" ]; then
	for f in "$EMBER"/*.ttf; do install -D -m 0644 "$f" "$STAGE/usr/local/share/fonts/amazon-ember/${f##*/}"; done
fi
# Bookerly (eInk cut) for KOReader (EXT_FONT_DIR in b6-koreader), same terms; with it, KOReader's
# default book font in a fresh image is Bookerly (settings seed, installed for user b6 below)
BOOKERLY=${BOOKERLY:-$REPO/work/fonts/bookerly}
if [ $KIND = main ] && [ -f "$BOOKERLY/Bookerly-Regular.ttf" ]; then
	for f in "$BOOKERLY"/*.ttf; do install -D -m 0644 "$f" "$STAGE/usr/local/share/fonts/bookerly/${f##*/}"; done
	mkdir -p "$STAGE/usr/local/share/b6"
	printf 'return {\n    ["cre_font"] = "Bookerly",\n}\n' > "$STAGE/usr/local/share/b6/koreader-settings.seed"
fi
OFF_SCREEN=${OFF_SCREEN:-$REPO/work/off-screen.png}
if [ -f "$OFF_SCREEN" ]; then install -D -m 0644 "$OFF_SCREEN" "$STAGE/usr/local/share/b6/off-screen.png"; fi
# CONNSYS firmware as a package (debian/firmware-deb.sh, from work/super/vendor; kept in the image under
# /var/cache/b6/pkgs and installed with dpkg); without the vendor data install.sh copies the device's files
if FWDEB=$(sh "$REPO/debian/firmware-deb.sh" 2> /dev/null); then
	cp "$FWDEB" "$STAGE/var/cache/b6/pkgs/"
else
	echo "no CONNSYS firmware package (work/super/vendor missing): install.sh copies the device's firmware" >&2
fi
if [ -n "${B6_PKGDIR:-}" ]; then KODEB=$(echo "$PKGDIR"/koreader_*.deb); else KODEB=$(sh "$REPO/debian/koreader-deb.sh"); fi
if [ $KIND = main ]; then
	cp "$KODEB" "$STAGE/var/cache/b6/pkgs/"
else
	# b6-ui links /usr/share/fonts/noto to KOReader's fonts
	N=usr/lib/koreader/fonts/noto
	ar p "$KODEB" data.tar.xz | tar -xJ -C "$STAGE" "./$N/NotoSans-Regular.ttf" "./$N/NotoSans-Bold.ttf"
	printf 'minimal\nrescue system (docs/debian.md "Rescue system")\n' > "$STAGE/etc/b6-rescue"
	echo b6-rescue > "$STAGE/etc/hostname"
	sed -i 's/b6-debian/b6-rescue/g' "$STAGE/etc/hosts"
	printf '# rescue system on "super" (p42), started by the init when the main system fails\nPARTLABEL=super\t/\text4\trw,noatime\t0 1\n' > "$STAGE/etc/fstab"
fi
AUTH_KEYS=${AUTH_KEYS:-$REPO/work/ssh/authorized_keys}
if [ -s "$AUTH_KEYS" ]; then
	install -d -m 0700 "$STAGE/root/.ssh"
	install -m 0600 "$AUTH_KEYS" "$STAGE/root/.ssh/authorized_keys"
else
	echo "no $AUTH_KEYS: no SSH login (serial shell only)" >&2
fi
echo "$(date -u +%Y-%m-%d) $(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo unknown) $([ $KIND = main ] && echo debian || echo rescue)" \
	> "$STAGE/etc/b6-release"

# 2. mmdebstrap in the tool root (paths as seen inside it: work/ is /work)
in_tr() { echo "/work/${1#"$REPO"/work/}"; }
S=$(in_tr "$STAGE")
rm -f "$OUT"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" mmdebstrap --mode=root --variant=minbase --architectures=arm64 \
	--include="$(echo $PKGS | tr ' ' ',')" \
	--customize-hook="cp -a $S/. \"\$1/\"" \
	--customize-hook="(cd $S && find . -mindepth 1) | while read -r f; do chown -h 0:0 \"\$1/\$f\"; done" \
	--customize-hook="chroot \"\$1\" useradd -m -u $B6_UID -U -s /bin/bash -c 'B6 user (KOReader, apps)' b6" \
	--customize-hook="chroot \"\$1\" install -d -o b6 -g b6 /home/b6/Books /home/b6/.config /home/b6/.config/koreader" \
	--customize-hook="if [ -f \"\$1/usr/local/share/b6/koreader-settings.seed\" ]; then install -o $B6_UID -g $B6_UID -m 0644 \
\"\$1/usr/local/share/b6/koreader-settings.seed\" \"\$1/home/b6/.config/koreader/settings.reader.lua\"; fi" \
	--customize-hook="sed -i 's/^# *\\(en_US.UTF-8 UTF-8\\)/\\1/; s/^# *\\(de_DE.UTF-8 UTF-8\\)/\\1/' \"\$1/etc/locale.gen\" && \
chroot \"\$1\" locale-gen && echo LANG=en_US.UTF-8 > \"\$1/etc/default/locale\"" \
	--customize-hook="chroot \"\$1\" sh -c 'dpkg -i /var/cache/b6/pkgs/*.deb'" \
	--customize-hook="ln -sf /usr/share/zoneinfo/$TIMEZONE \"\$1/etc/localtime\"; echo $TIMEZONE > \"\$1/etc/timezone\"" \
	--customize-hook="ln -sf ../run/systemd/resolve/stub-resolv.conf \"\$1/etc/resolv.conf\"" \
	--customize-hook="mkdir -p \"\$1/mnt/main\" \"\$1/var/lib/b6-wifi\" \"\$1/etc/wpa_supplicant\"" \
	--customize-hook="chroot \"\$1\" update-alternatives --set regulatory.db /lib/firmware/regulatory.db-upstream" \
	--customize-hook="chroot \"\$1\" passwd -l root" \
	--customize-hook="rm -f \"\$1\"/etc/dropbear/dropbear_*_host_key*" \
	trixie "$(in_tr "$OUT")"
ls -l "$OUT"
sha256sum "$OUT"
