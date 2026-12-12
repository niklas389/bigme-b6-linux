#!/bin/sh
# debian/install.sh [--once] [HOST]: install work/debian/b6-debian.tar into /debian on p42 (docs/debian.md D1).
# Runs from the host over SSH (work/ssh/b6; HOST default 192.168.1.26) against V1 (p42 mounted at /mnt/p42 for the
# install) or the Alpine mainline root (p42 = /). Unpacks into /debian.new (numeric owners), copies the
# device-local files from the Alpine root on the device itself (never through the host): SSH host keys, WiFi
# networks (wpa_supplicant.conf -> wpa_supplicant-wlan0.conf, 0600), WiFi MAC, per-chip CPU voltages, power/WiFi
# settings, CONNSYS firmware; then /debian -> /debian.old, /debian.new -> /debian.
# --once: write /b6root.once = debian (the next mainline boot starts Debian once; mainline/init-test.c).
# Does not switch slots or reboot.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
TAR=${TAR:-$REPO/work/debian/b6-debian.tar}
ONCE=no
[ "${1:-}" = --once ] && { ONCE=yes; shift; }
HOST=${1:-192.168.1.26}
SSH="$REPO/work/ssh/b6 $HOST"
[ -s "$TAR" ] || { echo "no $TAR (debian/build.sh)" >&2; exit 1; }

# P = p42's mount point on the device (empty: p42 is the root, Alpine mainline)
PREP='set -e
if [ -e /etc/b6-mainline ] && grep -q "^/dev/mmcblk0p42 / " /proc/mounts; then P=; else
	P=/mnt/p42; mkdir -p $P; grep -q " $P " /proc/mounts || mount -o rw,noatime /dev/mmcblk0p42 $P; fi'

echo "unpacking $(du -h "$TAR" | cut -f1) on $HOST ..."
# shellcheck disable=SC2086
$SSH "$PREP"'
rm -rf $P/debian.new; mkdir -p $P/debian.new
tar --numeric-owner -xpf - -C $P/debian.new
test -x $P/debian.new/sbin/init && test -e $P/debian.new/etc/b6-mainline' < "$TAR"

# shellcheck disable=SC2086
$SSH "$PREP"'
A=$P; D=$P/debian.new
for k in $A/etc/dropbear/dropbear_*_host_key*; do
	if [ -e "$k" ]; then cp -p "$k" $D/etc/dropbear/; fi
done
if [ -e $A/etc/wpa_supplicant/wpa_supplicant.conf ]; then
	# without the global dik/dik_cipher lines of wpa_supplicant 2.11 (Alpine): trixie'"'"'s 2.10 rejects the file
	(umask 077; sed "/^dik_cipher=/d; /^dik=/d" $A/etc/wpa_supplicant/wpa_supplicant.conf \
		> $D/etc/wpa_supplicant/wpa_supplicant-wlan0.conf)
	chmod 0600 $D/etc/wpa_supplicant/wpa_supplicant-wlan0.conf
else
	(umask 077; printf "ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n" > $D/etc/wpa_supplicant/wpa_supplicant-wlan0.conf)
fi
for f in var/lib/b6-wifi/mac etc/b6-cpufreq-volt etc/b6-power.conf etc/b6-wifi.conf etc/b6-pm.conf; do
	if [ -e $A/$f ]; then cp -p $A/$f $D/$f; fi
done
mkdir -p $D/usr/lib/firmware
for f in $A/lib/firmware/soc1_0_* $A/lib/firmware/WIFI_RAM_CODE_* $A/lib/firmware/WMT_SOC.cfg; do
	if [ -e "$f" ]; then cp -p "$f" $D/usr/lib/firmware/; fi
done
rm -rf $P/debian.old
if [ -d $P/debian ]; then mv $P/debian $P/debian.old; fi
mv $D $P/debian
'"if [ $ONCE = yes ]; then echo debian > \$P/b6root.once; fi"'
sync
echo "installed: $(cat $P/debian/etc/b6-release); host keys $(ls $P/debian/etc/dropbear | grep -c _host_key$), firmware $(ls $P/debian/usr/lib/firmware | grep -c soc1_0_), once: $(cat $P/b6root.once 2>/dev/null || echo -)"
if [ -n "$P" ]; then umount $P; fi'
