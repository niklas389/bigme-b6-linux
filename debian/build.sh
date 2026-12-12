#!/bin/sh
# debian/build.sh [OUT]: Debian trixie root (arm64, systemd) for the mainline kernel, step D1 (docs/debian.md).
# Built with mmdebstrap inside the tool root (tools/debian_toolroot.py: no apt/dpkg on the host); output a tarball
# (default work/debian/b6-debian.tar, owners kept) that debian/install.sh unpacks into /debian on p42.
# Contents: minbase + systemd, dropbear (key login only), WiFi (wpa_supplicant, networkd/resolved, regdb), the B6
# scripts shared with the Alpine root (rootfs/overlay: b6-pm, b6-wifi, b6-suspend, b6-battlog, b6-serial and
# their configs), static helpers (b6net, b6light, b6peek, b6keys, reboot-bootloader, umtprd with our FunctionFS
# patch from the verified upstream source as rootfs/umtp/APKBUILD), debian/overlay (units, rc-service shim).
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
wpasupplicant wireless-regdb rfkill kmod procps psmisc util-linux less ca-certificates tzdata"

[ -x "$TR/usr/bin/mmdebstrap" ] || python3 "$REPO/tools/debian_toolroot.py" build "$TR"

# 1. stage: debian/overlay + shared scripts + static helpers + public SSH keys
rm -rf "$STAGE"
mkdir -p "$STAGE/usr/local/bin" "$STAGE/usr/local/sbin" "$STAGE/etc"
cp -a "$REPO/debian/overlay/." "$STAGE/"
find "$STAGE" -name .keep -delete
for f in b6-pm b6-wifi b6-suspend b6-battlog b6-serial b6-power-key; do
	install -m 0755 "$REPO/rootfs/overlay/usr/local/sbin/$f" "$STAGE/usr/local/sbin/$f"
done
for f in b6-pm.conf b6-wifi.conf b6-power.conf b6-keys.conf umtprd/umtprd.conf; do
	install -D -m 0644 "$REPO/rootfs/overlay/etc/$f" "$STAGE/etc/$f"
done
for p in b6net b6light b6peek b6keys; do
	"$CC" -static -Os -Wall -Wextra -Werror -o "$STAGE/usr/local/bin/$p" "$REPO/initramfs/$p.c"
	"$STRIP" "$STAGE/usr/local/bin/$p"
done
${AS:-aarch64-linux-gnu-as} -o "$REPO/work/debian/rb.o" "$REPO/initramfs/reboot-bootloader.S"
${LD:-aarch64-linux-gnu-ld} -static -o "$STAGE/usr/local/bin/reboot-bootloader" "$REPO/work/debian/rb.o"
# umtprd: the commit and SHA-512 of rootfs/umtp/APKBUILD, plus reopen-endpoints.patch, static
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
UNITS="b6-watchdog.service b6-serial.service b6net.service b6-pm.service b6-wifi.service b6-usb.service b6keys.service b6light.service \
b6-battlog.service systemd-networkd.service systemd-resolved.service systemd-timesyncd.service"
MASK="systemd-networkd-wait-online.service apt-daily.timer apt-daily-upgrade.timer getty@tty1.service"
rm -f "$OUT"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" mmdebstrap --mode=root --variant=minbase --architectures=arm64 \
	--include="$(echo $PKGS | tr ' ' ',')" \
	--customize-hook="cp -a $S/. \"\$1/\"" \
	--customize-hook="chown -R 0:0 \"\$1/root\" \"\$1/etc/systemd\" \"\$1/usr/local\"" \
	--customize-hook="for d in \"\$1\"/var/cache/b6/pkgs/*.deb; do [ -e \"\$d\" ] || continue; \
chroot \"\$1\" dpkg -i \"/var/cache/b6/pkgs/\${d##*/}\"; done" \
	--customize-hook="chroot \"\$1\" systemctl enable $UNITS" \
	--customize-hook="chroot \"\$1\" systemctl mask $MASK" \
	--customize-hook="ln -sf /usr/share/zoneinfo/$TIMEZONE \"\$1/etc/localtime\"; echo $TIMEZONE > \"\$1/etc/timezone\"" \
	--customize-hook="ln -sf ../run/systemd/resolve/stub-resolv.conf \"\$1/etc/resolv.conf\"" \
	--customize-hook="mkdir -p \"\$1/mnt/p42\" \"\$1/var/lib/b6-wifi\" \"\$1/etc/wpa_supplicant\"" \
	--customize-hook="chroot \"\$1\" passwd -l root" \
	--customize-hook="rm -f \"\$1\"/etc/dropbear/dropbear_*_host_key*" \
	trixie "$(in_tr "$OUT")"
ls -l "$OUT"
sha256sum "$OUT"
