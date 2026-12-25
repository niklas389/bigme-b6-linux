#!/bin/sh
# debian/build.sh [OUT]: Debian trixie root (arm64, systemd) for the mainline kernel, steps D1-D3 (docs/debian.md).
# Built with mmdebstrap inside the tool root (tools/debian_toolroot.py: no apt/dpkg on the host); output a tarball
# (default work/debian/b6-debian.tar, owners kept) that debian/install.sh unpacks into /debian on p42.
# Contents: minbase + systemd, dropbear (key login only), WiFi (wpa_supplicant, networkd/resolved, regdb), the B6
# scripts shared with the Alpine root (rootfs/overlay: b6-pm, b6-wifi, b6-suspend, b6-battlog, b6-serial and
# their configs), static helpers (b6net, b6light, b6peek, b6keys, reboot-bootloader, umtprd with our FunctionFS
# patch from the verified upstream source as rootfs/umtp/APKBUILD), debian/overlay (units, rc-service shim).
# D3: einkd/einkctl/einkterm, the interim LVGL UI (status bar, launcher, overlay with quick and power menu,
# Settings), KOReader (debian/koreader-deb.sh) with the B6 port (koreader/) as user b6 (uid 1000), fonts,
# locales en_US + de_DE (default en_US.UTF-8).
# Not in the tarball (copied on the device by install.sh, never through git): SSH host keys, WiFi networks, the
# WiFi MAC, the per-chip CPU voltages, CONNSYS firmware.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$REPO/work/debian/b6-debian.tar}
TR=$REPO/work/debian/toolroot
STAGE=$REPO/work/debian/stage
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
TIMEZONE=${TIMEZONE:-Europe/Berlin}
case $OUT in "$REPO"/work/*) ;; *) echo "OUT must be under $REPO/work (bound into the tool root)" >&2; exit 1 ;; esac

PKGS="systemd systemd-sysv udev dbus systemd-resolved systemd-timesyncd libpam-systemd dropbear iproute2 iw \
wpasupplicant wireless-regdb rfkill kmod procps psmisc util-linux e2fsprogs less ca-certificates tzdata locales \
fonts-dejavu-core polkitd $("$REPO/qt/sdk.sh" arm64 --print-runtime)"
B6_UID=1000

[ -x "$TR/usr/bin/mmdebstrap" ] || python3 "$REPO/tools/debian_toolroot.py" build "$TR"

# 1. stage: debian/overlay + shared scripts + static helpers + public SSH keys
rm -rf "$STAGE"
mkdir -p "$STAGE/usr/local/bin" "$STAGE/usr/local/sbin" "$STAGE/etc"
cp -a "$REPO/debian/overlay/." "$STAGE/"
find "$STAGE" -name .keep -delete
for f in b6-pm b6-wifi b6-suspend b6-battlog b6-gauge b6-serial b6-power-key b6-power b6-koreader b6-panel-data; do
	install -m 0755 "$REPO/rootfs/overlay/usr/local/sbin/$f" "$STAGE/usr/local/sbin/$f"
done
# (umtprd.conf: Debian's own in debian/overlay, storages of user b6)
for f in b6-pm.conf b6-wifi.conf b6-power.conf b6-keys.conf; do
	install -D -m 0644 "$REPO/rootfs/overlay/etc/$f" "$STAGE/etc/$f"
done
for p in b6net b6light b6peek b6keys b6slot; do
	"$CC" -static -Os -Wall -Wextra -Werror -o "$STAGE/usr/local/bin/$p" "$REPO/initramfs/$p.c"
	"$STRIP" "$STAGE/usr/local/bin/$p"
done
# D3: einkd, einkctl, einkterm (static) and the interim LVGL UI (static, ui/build.sh)
OUT=$STAGE/usr/local/bin CC=$CC STRIP=$STRIP bash "$REPO/einkd/build.sh" > /dev/null
CC=$CC STRIP=$STRIP bash "$REPO/ui/build.sh" aarch64 > /dev/null
for u in b6-screen; do                     # launcher and Settings are the Qt ones (below)
	install -m 0755 "$REPO/work/ui/aarch64/$u" "$STAGE/usr/local/bin/$u"
done
# Qt apps (docs/system-app.md): the einkd platform plugin into Debian's Qt plugin directory, so
# QT_QPA_PLATFORM=einkd is enough; built in the arm64 Qt SDK (qt/sdk.sh, qt/build.sh). Test apps stay out.
"$REPO/qt/build.sh" arm64 > /dev/null
install -D -m 0644 "$REPO/work/qt/stage-arm64/usr/local/lib/qt6/plugins/platforms/libqeinkd.so" \
	"$STAGE/usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqeinkd.so"
for q in b6-system b6-launcher b6-settings b6-clockfont; do
	install -m 0755 "$REPO/work/qt/stage-arm64/usr/local/bin/$q" "$STAGE/usr/local/bin/$q"
done
install -D -m 0755 "$REPO/work/qt/stage-arm64/usr/local/libexec/b6-settings-helper" "$STAGE/usr/local/libexec/b6-settings-helper"
# icon font of the Qt apps: Material Symbols Rounded (Apache-2.0, qt/fetch-icons.sh), with its license
"$REPO/qt/fetch-icons.sh" > /dev/null
MAT=$REPO/work/src/fonts/material
install -D -m 0644 "$MAT/MaterialSymbolsRounded.ttf" "$STAGE/usr/share/fonts/material/MaterialSymbolsRounded.ttf"
install -D -m 0644 "$MAT/LICENSE" "$STAGE/usr/share/doc/b6-material-symbols/LICENSE"
FONT=${FONT:-/usr/share/kbd/consolefonts/Lat2-Terminus16.psfu.gz}
mkdir -p "$STAGE/usr/share/einkd"
case $FONT in
	*.gz) gzip -dc "$FONT" > "$STAGE/usr/share/einkd/font.psf" ;;
	*) install -m 0644 "$FONT" "$STAGE/usr/share/einkd/font.psf" ;;
esac
# Bigme's colour-enhance table for einkd (Bigme data, never in git: from the stock system image in work/super)
CTAB=$REPO/work/super/system/system/etc/g_c001
if [ -f "$CTAB" ]; then
	install -D -m 0644 "$CTAB" "$STAGE/usr/share/b6/g_c001"
else
	echo "no colour table (work/super/system missing): einkd runs without colour enhance" >&2
fi
# Picture of einkd's own sleep screen (own drawing, generated)
mkdir -p "$STAGE/usr/share/b6"
python3 "$REPO/tools/b6_sleep_image.py" -o "$STAGE/usr/share/b6/sleep.pam"
# UI fonts: Tabler Icons (ui/fetch-fonts.sh), Noto Sans from KOReader (link), DejaVu from the package
TABLER=${TABLER:-$REPO/work/src/fonts/x/usr/share/fonts/tabler}
if [ -f "$TABLER/tabler-icons-200.ttf" ]; then
	for f in tabler-icons-200.ttf tabler-icons.ttf LICENSE; do
		install -D -m 0644 "$TABLER/$f" "$STAGE/usr/share/fonts/tabler/$f"
	done
else
	echo "no Tabler Icons in $TABLER (ui/fetch-fonts.sh): the UI shows no icons" >&2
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
if [ -f "$BOOKERLY/Bookerly-Regular.ttf" ]; then
	for f in "$BOOKERLY"/*.ttf; do install -D -m 0644 "$f" "$STAGE/usr/local/share/fonts/bookerly/${f##*/}"; done
	mkdir -p "$STAGE/usr/local/share/b6"
	printf 'return {\n    ["cre_font"] = "Bookerly",\n}\n' > "$STAGE/usr/local/share/b6/koreader-settings.seed"
fi
ln -sfn ../../lib/koreader/fonts/noto "$STAGE/usr/share/fonts/noto"
ln -sfn truetype/dejavu "$STAGE/usr/share/fonts/dejavu"
# KOReader port (Lua) next to the koreader package
mkdir -p "$STAGE/usr/local/share/koreader-b6"
cp -r "$REPO/koreader/frontend" "$REPO/koreader/plugins" "$STAGE/usr/local/share/koreader-b6/"
OFF_SCREEN=${OFF_SCREEN:-$REPO/work/off-screen.png}
if [ -f "$OFF_SCREEN" ]; then install -D -m 0644 "$OFF_SCREEN" "$STAGE/usr/local/share/b6/off-screen.png"; fi
${AS:-aarch64-linux-gnu-as} -o "$REPO/work/debian/rb.o" "$REPO/initramfs/reboot-bootloader.S"
${LD:-aarch64-linux-gnu-ld} -static -o "$STAGE/usr/local/bin/reboot-bootloader" "$REPO/work/debian/rb.o"
# umtprd: the commit and SHA-512 of rootfs/umtp/APKBUILD, plus reopen-endpoints.patch and endpoint-shutdown.patch, static
UC=$(sed -n 's/^_commit=//p' "$REPO/rootfs/umtp/APKBUILD")
USUM=$(awk '/^sha512sums=/ { f = 1; next } f && /tar\.gz/ { print $1; exit }' "$REPO/rootfs/umtp/APKBUILD")
U=$REPO/work/src/umtp
[ -n "$UC" ] && [ -n "$USUM" ] || { echo "umtprd: no commit/sha512 in rootfs/umtp/APKBUILD" >&2; exit 1; }
if ! echo "$USUM  $U/src.tar.gz" | sha512sum -c - > /dev/null 2>&1; then
	mkdir -p "$U"
	curl -sfL "https://github.com/viveris/uMTP-Responder/archive/$UC.tar.gz" -o "$U/src.tar.gz"
	echo "$USUM  $U/src.tar.gz" | sha512sum -c - > /dev/null
fi
rm -rf "$U/uMTP-Responder-$UC"
tar -xzf "$U/src.tar.gz" -C "$U"
patch -d "$U/uMTP-Responder-$UC" -p1 -s < "$REPO/rootfs/umtp/reopen-endpoints.patch"
patch -d "$U/uMTP-Responder-$UC" -p1 -s < "$REPO/rootfs/umtp/endpoint-shutdown.patch"
make -s -C "$U/uMTP-Responder-$UC" CC="$CC" CFLAGS="-I./inc -Wall -Os" LDFLAGS="-static -lpthread -lrt" > /dev/null
install -m 0755 "$U/uMTP-Responder-$UC/umtprd" "$STAGE/usr/local/bin/umtprd"
"$STRIP" "$STAGE/usr/local/bin/umtprd"
# CONNSYS firmware as a package (debian/firmware-deb.sh, from work/super/vendor; kept in the image under
# /var/cache/b6/pkgs and installed with dpkg); without the vendor data install.sh copies the device's files
mkdir -p "$STAGE/var/cache/b6/pkgs"
if FWDEB=$(sh "$REPO/debian/firmware-deb.sh" 2> /dev/null); then
	cp "$FWDEB" "$STAGE/var/cache/b6/pkgs/"
else
	echo "no CONNSYS firmware package (work/super/vendor missing): install.sh copies the device's firmware" >&2
fi
KODEB=$(sh "$REPO/debian/koreader-deb.sh")
cp "$KODEB" "$STAGE/var/cache/b6/pkgs/"
AUTH_KEYS=${AUTH_KEYS:-$REPO/work/ssh/authorized_keys}
if [ -s "$AUTH_KEYS" ]; then
	install -d -m 0700 "$STAGE/root/.ssh"
	install -m 0600 "$AUTH_KEYS" "$STAGE/root/.ssh/authorized_keys"
else
	echo "no $AUTH_KEYS: no SSH login (serial shell only)" >&2
fi
echo "$(date -u +%Y-%m-%d) $(git -C "$REPO" describe --tags --always --dirty 2>/dev/null || echo unknown) debian" \
	> "$STAGE/etc/b6-release"

# 2. mmdebstrap in the tool root (paths as seen inside it: work/ is /work)
in_tr() { echo "/work/${1#"$REPO"/work/}"; }
S=$(in_tr "$STAGE")
UNITS="b6-panel-data.service einkd.service einkterm.service b6-system.service b6-launcher.service b6-watchdog.service b6-serial.service b6net.service b6-pm.service b6-wifi.service b6-usb.service b6keys.service b6light.service \
b6-battlog.service b6-clockfont.service b6-gauge.service b6-gauge.timer b6-boot-ok.service b6-settings-helper.socket systemd-networkd.service systemd-resolved.service systemd-timesyncd.service"
MASK="systemd-networkd-wait-online.service apt-daily.timer apt-daily-upgrade.timer getty@tty1.service"
rm -f "$OUT"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" mmdebstrap --mode=root --variant=minbase --architectures=arm64 \
	--include="$(echo $PKGS | tr ' ' ',')" \
	--customize-hook="cp -a $S/. \"\$1/\"" \
	--customize-hook="chown -R 0:0 \"\$1/root\" \"\$1/etc/systemd\" \"\$1/usr/local\" \"\$1/usr/share/b6\" \"\$1/etc/tmpfiles.d\" \"\$1/etc/udev\" \"\$1/etc/polkit-1/rules.d/50-b6.rules\" \"\$1/usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqeinkd.so\"" \
	--customize-hook="chroot \"\$1\" useradd -m -u $B6_UID -U -s /bin/bash -c 'B6 user (KOReader, apps)' b6" \
	--customize-hook="chroot \"\$1\" install -d -o b6 -g b6 /home/b6/Books /home/b6/.config /home/b6/.config/koreader" \
	--customize-hook="if [ -f \"\$1/usr/local/share/b6/koreader-settings.seed\" ]; then install -o $B6_UID -g $B6_UID -m 0644 \
\"\$1/usr/local/share/b6/koreader-settings.seed\" \"\$1/home/b6/.config/koreader/settings.reader.lua\"; fi" \
	--customize-hook="sed -i 's/^# *\\(en_US.UTF-8 UTF-8\\)/\\1/; s/^# *\\(de_DE.UTF-8 UTF-8\\)/\\1/' \"\$1/etc/locale.gen\" && \
chroot \"\$1\" locale-gen && echo LANG=en_US.UTF-8 > \"\$1/etc/default/locale\"" \
	--customize-hook="for d in \"\$1\"/var/cache/b6/pkgs/*.deb; do [ -e \"\$d\" ] || continue; \
chroot \"\$1\" dpkg -i \"/var/cache/b6/pkgs/\${d##*/}\"; done" \
	--customize-hook="chroot \"\$1\" systemctl enable $UNITS" \
	--customize-hook="chroot \"\$1\" systemctl mask $MASK" \
	--customize-hook="ln -sf /usr/share/zoneinfo/$TIMEZONE \"\$1/etc/localtime\"; echo $TIMEZONE > \"\$1/etc/timezone\"" \
	--customize-hook="ln -sf ../run/systemd/resolve/stub-resolv.conf \"\$1/etc/resolv.conf\"" \
	--customize-hook="mkdir -p \"\$1/mnt/main\" \"\$1/var/lib/b6-wifi\" \"\$1/etc/wpa_supplicant\"" \
	--customize-hook="chroot \"\$1\" update-alternatives --set regulatory.db /lib/firmware/regulatory.db-upstream" \
	--customize-hook="chroot \"\$1\" passwd -l root" \
	--customize-hook="rm -f \"\$1\"/etc/dropbear/dropbear_*_host_key*" \
	trixie "$(in_tr "$OUT")"
ls -l "$OUT"
sha256sum "$OUT"
