#!/bin/sh
# debian/install.sh [--once] [HOST]: install work/debian/b6-debian.tar into /debian on p42 (docs/debian.md D1).
# Runs from the host over SSH (work/ssh/b6; HOST default 192.168.1.26) against V1 (p42 mounted at /mnt/p42 for the
# install), the Alpine mainline root (p42 = /) or the running Debian (p42 at /mnt/p42). Unpacks into /debian.new
# (numeric owners) and copies the device-local files on the device itself (never through the host): SSH host keys,
# WiFi networks (wpa_supplicant-wlan0.conf, 0600), WiFi MAC, per-chip CPU voltages, power/WiFi settings, and the
# CONNSYS firmware unless the build has the package b6-connsys-firmware (debian/firmware-deb.sh): from the old
# /debian when there is one, else from the Alpine root (its wpa_supplicant.conf without the 2.11-only dik lines). User data is copied from the old /debian, on the first install from the Alpine root (not
# moved: a running Debian keeps it until the reboot): /home/b6 (books, KOReader settings; before D3 and on Alpine
# /root/Books and /root/.config/koreader), /var/lib/b6 (battery history, last book), /var/lib/b6light (frontlight).
# Then /debian -> /debian.old, /debian.new -> /debian (a running Debian goes on from debian.old until the reboot).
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

# P = p42's mount point on the device; V1 = p42 mounted for the install (unmounted at the end)
PREP='set -e
if [ -e /etc/debian_version ] && [ -e /etc/b6-mainline ]; then P=/mnt/p42; V1=no
elif [ -e /etc/b6-mainline ]; then P=; V1=no
else P=/mnt/p42; V1=yes; fi
mkdir -p /mnt/p42
if [ -n "$P" ] && ! grep -q " $P " /proc/mounts; then mount -o rw,noatime /dev/mmcblk0p42 $P; fi'

echo "unpacking $(du -h "$TAR" | cut -f1) on $HOST ..."
# shellcheck disable=SC2086
$SSH "$PREP"'
rm -rf $P/debian.new; mkdir -p $P/debian.new
tar --numeric-owner -xpf - -C $P/debian.new
test -x $P/debian.new/sbin/init && test -e $P/debian.new/etc/b6-mainline' < "$TAR"

# shellcheck disable=SC2086
$SSH "$PREP"'
A=$P; O=$P/debian; D=$P/debian.new
[ -e $O/etc/b6-mainline ] || O=
# source of a device-local file: the old Debian, else the Alpine root (same path)
src() { if [ -n "$O" ] && [ -e "$O/$1" ]; then echo "$O/$1"; elif [ -e "$A/$1" ]; then echo "$A/$1"; fi; }
K=$A/etc/dropbear; if [ -n "$O" ]; then K=$O/etc/dropbear; fi
for k in $K/dropbear_*_host_key*; do
	if [ -e "$k" ]; then cp -p "$k" $D/etc/dropbear/; fi
done
W=$D/etc/wpa_supplicant/wpa_supplicant-wlan0.conf
if [ -n "$O" ] && [ -e $O/etc/wpa_supplicant/wpa_supplicant-wlan0.conf ]; then
	(umask 077; cp $O/etc/wpa_supplicant/wpa_supplicant-wlan0.conf $W)
elif [ -e $A/etc/wpa_supplicant/wpa_supplicant.conf ]; then
	# without the global dik/dik_cipher lines of wpa_supplicant 2.11 (Alpine): trixie'"'"'s 2.10 rejects the file
	(umask 077; sed "/^dik_cipher=/d; /^dik=/d" $A/etc/wpa_supplicant/wpa_supplicant.conf > $W)
else
	(umask 077; printf "ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n" > $W)
fi
chmod 0600 $W
for f in var/lib/b6-wifi/mac etc/b6-cpufreq-volt etc/b6-power.conf etc/b6-wifi.conf etc/b6-pm.conf; do
	s=$(src $f); if [ -n "$s" ]; then cp -p "$s" $D/$f; fi
done
# firmware: from the package b6-connsys-firmware when the build had the vendor data, else the device'"'"'s copy
if [ ! -e $D/usr/share/doc/b6-connsys-firmware/copyright ]; then
	mkdir -p $D/usr/lib/firmware
	F=$A/lib/firmware; if [ -n "$O" ]; then F=$O/usr/lib/firmware; fi
	for f in $F/soc1_0_* $F/WIFI_RAM_CODE_* $F/WMT_SOC.cfg; do
		if [ -e "$f" ]; then cp -p "$f" $D/usr/lib/firmware/; fi
	done
fi
U=$O; if [ -z "$U" ]; then U=$A; fi     # user data: the old Debian, on the first install the Alpine root
for d in var/lib/b6 var/lib/b6light; do
	if [ -d $U/$d ]; then mkdir -p $D/$d; cp -a $U/$d/. $D/$d/; fi
done
# books and KOReader settings belong to user b6 (D3): from /home/b6 of the old Debian, else from /root (Debian
# before D3, Alpine)
if [ -d $U/home/b6 ]; then
	cp -a $U/home/b6/. $D/home/b6/
else
	if [ -d $U/root/Books ]; then cp -a $U/root/Books/. $D/home/b6/Books/; fi
	if [ -d $U/root/.config/koreader ]; then cp -a $U/root/.config/koreader/. $D/home/b6/.config/koreader/; fi
fi
chown -R 1000:1000 $D/home/b6
rm -rf $P/debian.old
if [ -d $P/debian ]; then mv $P/debian $P/debian.old; fi
mv $D $P/debian
'"if [ $ONCE = yes ]; then echo debian > \$P/b6root.once; fi"'
sync
echo "installed: $(cat $P/debian/etc/b6-release); host keys $(ls $P/debian/etc/dropbear | grep -c _host_key$), firmware $(ls $P/debian/usr/lib/firmware | grep -c soc1_0_)$(if [ -e $P/debian/usr/share/doc/b6-connsys-firmware/copyright ]; then echo " (package)"; fi), from old Debian: ${O:+yes}, once: $(cat $P/b6root.once 2>/dev/null || echo -)"
if [ $V1 = yes ]; then umount $P; fi'
