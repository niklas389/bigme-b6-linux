#!/bin/sh
# debian/install.sh main|rescue --erase [HOST]: fresh Debian root from work/debian/b6-debian.tar (docs/debian.md
# "One root"). Runs from the host over SSH (work/ssh/b6 HOST, default 192.168.1.26) against a running Debian on
# the device: main = partition "linux" (p50), rescue = "super" (p42). The target must not be the running root.
# FORMATS the target (mkfs.ext4, label b6root / b6rescue; --erase is required), unpacks the image (numeric owners)
# and copies only the device-local files, on the device itself (never through the host): SSH host keys, WiFi
# networks (wpa_supplicant-wlan0.conf, 0600), WiFi MAC, per-chip CPU voltages, power/WiFi/pm settings, and the
# CONNSYS firmware unless the image has the package b6-connsys-firmware. No user data (fresh start).
# rescue: fstab on "super", hostname b6-rescue, marker /etc/b6-rescue. Does not switch slots or reboot.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
TAR=${TAR:-$REPO/work/debian/b6-debian.tar}
case ${1:-} in main) PART=linux; LABEL=b6root ;; rescue) PART=super; LABEL=b6rescue ;;
	*) echo "usage: debian/install.sh main|rescue --erase [HOST]" >&2; exit 1 ;; esac
KIND=$1
[ "${2:-}" = --erase ] || { echo "debian/install.sh: --erase required (formats partition $PART)" >&2; exit 1; }
HOST=${3:-192.168.1.26}
SSH="$REPO/work/ssh/b6 $HOST"
[ -s "$TAR" ] || { echo "no $TAR (debian/build.sh)" >&2; exit 1; }

echo "formatting $PART ($LABEL) on $HOST, unpacking $(du -h "$TAR" | cut -f1) ..."
# shellcheck disable=SC2086
$SSH 'set -e
D=/dev/disk/by-partlabel/'$PART'; T=/mnt/target
[ -e /etc/debian_version ] && [ -e /etc/b6-mainline ] || { echo "not on the mainline Debian" >&2; exit 1; }
dev=$(readlink -f $D); root=$(findmnt -n -o SOURCE /)
case "$root" in "$dev"|"$dev"\[*) echo "$dev is the running root" >&2; exit 1 ;; esac
if grep -q "^$dev " /proc/mounts; then echo "$dev is mounted" >&2; exit 1; fi
mkfs.ext4 -q -F -L '$LABEL' "$dev"
mkdir -p $T && mount -o noatime "$dev" $T
tar --numeric-owner -xpf - -C $T
test -x $T/sbin/init && test -e $T/etc/b6-mainline' < "$TAR"

# shellcheck disable=SC2086
$SSH 'set -e
T=/mnt/target
for k in /etc/dropbear/dropbear_*_host_key*; do if [ -e "$k" ]; then cp -p "$k" $T/etc/dropbear/; fi; done
W=$T/etc/wpa_supplicant/wpa_supplicant-wlan0.conf
if [ -e /etc/wpa_supplicant/wpa_supplicant-wlan0.conf ]; then
	(umask 077; cp /etc/wpa_supplicant/wpa_supplicant-wlan0.conf $W)
else
	(umask 077; printf "ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n" > $W)
fi
chmod 0600 $W
for f in var/lib/b6-wifi/mac etc/b6-cpufreq-volt etc/b6-power.conf etc/b6-wifi.conf etc/b6-pm.conf; do
	if [ -e /$f ]; then mkdir -p $T/${f%/*}; cp -p /$f $T/$f; fi
done
# panel data of the e-ink engine (device-local; the waveform also comes back from its partition at boot)
if [ -d /usr/lib/firmware/b6 ]; then mkdir -p $T/usr/lib/firmware/b6; cp -p /usr/lib/firmware/b6/*.bin $T/usr/lib/firmware/b6/ 2>/dev/null || true; fi
if [ ! -e $T/usr/share/doc/b6-connsys-firmware/copyright ]; then
	mkdir -p $T/usr/lib/firmware
	for f in /usr/lib/firmware/soc1_0_* /usr/lib/firmware/WIFI_RAM_CODE_* /usr/lib/firmware/WMT_SOC.cfg; do
		if [ -e "$f" ]; then cp -p "$f" $T/usr/lib/firmware/; fi
	done
fi
if [ '$KIND' = rescue ]; then
	printf "# rescue root on \"super\" (p42), started by the init when the main root fails (docs/debian.md)\nPARTLABEL=super\t/\text4\trw,noatime\t0 1\n" > $T/etc/fstab
	echo b6-rescue > $T/etc/hostname
	sed -i "s/b6-debian/b6-rescue/g" $T/etc/hosts
	echo "rescue root (docs/debian.md \"One root\")" > $T/etc/b6-rescue
fi
sync
echo "installed '$KIND': $(cat $T/etc/b6-release); host keys $(ls $T/etc/dropbear | grep -c _host_key$), WiFi networks $(grep -c "^network=" $W || true), firmware $(ls $T/usr/lib/firmware | grep -c soc1_0_)$(if [ -e $T/usr/share/doc/b6-connsys-firmware/copyright ]; then echo " (package)"; fi)"
umount $T'
