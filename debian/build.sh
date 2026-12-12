#!/bin/sh
# debian/build.sh [OUT]: Debian trixie root (arm64, systemd) for the mainline kernel, step D1 (docs/debian.md).
# Built with mmdebstrap inside the tool root (tools/debian_toolroot.py: no apt/dpkg on the host); output a tarball
# (default work/debian/b6-debian.tar, owners kept) that debian/install.sh unpacks into /debian on p42.
# Contents: minbase + systemd, dropbear (key login only), WiFi (wpa_supplicant, networkd/resolved, regdb), the B6
# scripts shared with the Alpine root (rootfs/overlay: b6-pm, b6-wifi, b6-suspend, b6-battlog, b6-serial and
# their configs), static helpers (b6net, b6light, b6peek), debian/overlay (units, rc-service shim).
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
for f in b6-pm b6-wifi b6-suspend b6-battlog b6-serial; do
	install -m 0755 "$REPO/rootfs/overlay/usr/local/sbin/$f" "$STAGE/usr/local/sbin/$f"
done
for f in b6-pm.conf b6-wifi.conf b6-power.conf; do
	install -m 0644 "$REPO/rootfs/overlay/etc/$f" "$STAGE/etc/$f"
done
for p in b6net b6light b6peek; do
	"$CC" -static -Os -Wall -Wextra -Werror -o "$STAGE/usr/local/bin/$p" "$REPO/initramfs/$p.c"
	"$STRIP" "$STAGE/usr/local/bin/$p"
done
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
UNITS="b6-serial.service b6net.service b6-pm.service b6-wifi.service systemd-networkd.service systemd-resolved.service \
systemd-timesyncd.service"
MASK="systemd-networkd-wait-online.service apt-daily.timer apt-daily-upgrade.timer getty@tty1.service"
rm -f "$OUT"
python3 "$REPO/tools/debian_toolroot.py" run "$TR" mmdebstrap --mode=root --variant=minbase --architectures=arm64 \
	--include="$(echo $PKGS | tr ' ' ',')" \
	--customize-hook="cp -a $S/. \"\$1/\"" \
	--customize-hook="chown -R 0:0 \"\$1/root\" \"\$1/etc/systemd\" \"\$1/usr/local\"" \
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
