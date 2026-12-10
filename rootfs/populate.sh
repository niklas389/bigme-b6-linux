#!/bin/sh
# Second stage of rootfs/build.sh. Runs inside `unshare --map-root-user --map-auto --mount`:
# files get proper root/system owners and apk can chroot to run the aarch64 package scripts
# (through qemu-user binfmt). Do not run directly.
set -eu
R=$1 KEYS=$2 MIRROR=$3 BRANCH=$4 STAGE=$5 OUT=$6 SIZE_MIB=$7 TIMEZONE=$8
shift 8
PKGS=$*

rm -rf "$R"
mkdir -p "$R/dev" "$R/proc" "$R/usr/bin"
cp "$QEMU" "$R/usr/bin/qemu-aarch64-static"     # removed below
touch "$R/dev/null"
mount --bind /dev/null "$R/dev/null"
mount --rbind /proc "$R/proc"
cleanup() {
	umount -l "$R/proc" 2>/dev/null || true
	umount "$R/dev/null" 2>/dev/null || true
}
trap cleanup EXIT

apk --root "$R" --arch aarch64 --initdb --keys-dir "$KEYS" --no-interactive \
	-X "$MIRROR/$BRANCH/main" -X "$MIRROR/$BRANCH/community" add $PKGS
printf '%s\n' "$MIRROR/$BRANCH/main" "$MIRROR/$BRANCH/community" > "$R/etc/apk/repositories"
# Our packages (rootfs/build.sh B6_APKS): local repositories, tag @b6, our key
if [ -n "${B6_PKGS:-}" ]; then
	cp -a "$STAGE/var/lib/b6-apk" "$R/var/lib/"
	cp "$STAGE"/etc/apk/keys/*.rsa.pub "$R/etc/apk/keys/"
	for d in "$R"/var/lib/b6-apk/*; do
		echo "@b6 /var/lib/b6-apk/${d##*/}" >> "$R/etc/apk/repositories"
	done
	# tagged repositories only through a repositories file (apk 3 takes no tag with -X)
	RF=$(mktemp)
	{ printf '%s\n' "$MIRROR/$BRANCH/main" "$MIRROR/$BRANCH/community"
	  for d in "$R"/var/lib/b6-apk/*; do echo "@b6 $d"; done; } > "$RF"
	apk --root "$R" --arch aarch64 --no-interactive --repositories-file "$RF" add $B6_PKGS
	rm -f "$RF"
fi
cleanup
trap - EXIT
rm -f "$R/dev/null" "$R/usr/bin/qemu-aarch64-static"

cp -a "$STAGE/." "$R/"
chown -R 0:0 "$R/usr/local" "$R/etc/init.d" "$R/etc/conf.d" "$R/usr/share/einkd"
[ -d "$R/vendor" ] && chown -R 0:0 "$R/vendor"
[ -d "$R/opt/android" ] && chown -R 0:0 "$R/opt/android"
mkdir -p "$R/root" && chmod 700 "$R/root"
[ -d "$R/root/.ssh" ] && chown -R 0:0 "$R/root/.ssh" && chmod 700 "$R/root/.ssh"
[ -e "$R/usr/share/zoneinfo/$TIMEZONE" ] || { echo "populate: unknown timezone $TIMEZONE" >&2; exit 1; }
ln -sf "/usr/share/zoneinfo/$TIMEZONE" "$R/etc/localtime"
echo "$TIMEZONE" > "$R/etc/timezone"

# No VTs on this device: no gettys on tty1..6; the shells are on ttyGS0 (USB) and the panel
sed -i '/^tty[0-9]*::/d' "$R/etc/inittab"
echo '::respawn:/usr/local/sbin/b6-serial' >> "$R/etc/inittab"

# Runlevels (what setup-alpine would do, plus our services)
add() {
	lvl=$1
	shift
	mkdir -p "$R/etc/runlevels/$lvl"
	for s in "$@"; do
		[ -e "$R/etc/init.d/$s" ] || { echo "populate: no service $s" >&2; exit 1; }
		ln -sf "/etc/init.d/$s" "$R/etc/runlevels/$lvl/$s"
	done
}
add sysinit devfs dmesg sysfs mdevd mdevd-init
if [ "${PROFILE:-v1}" = mainline ]; then
	# Mainline (E3b): the init made the USB gadget (2 ACM) and runs the watchdog pinger; no b6-usb (MTP), no
	# fuelgauged (Android chroot; mt6357-fg in the kernel), WiFi through b6-consys (b6-wifi), no b6slot (slot A
	# must stay a trial boot: LK falls back to V1). b6keys: power key -> b6-power-key -> b6-suspend (s2idle)
	add boot bootmisc hostname sysctl syslog seedrng b6keys b6-resize b6-pm
	add default b6light b6net b6-time dropbear einkd einkterm b6-statusbar b6-launcher b6-overlay b6-battlog b6-wifi b6-ntp
else
	add boot bootmisc hostname sysctl syslog seedrng b6keys b6-resize
	add default b6-usb b6light b6net b6-time dropbear einkd einkterm b6-statusbar b6-launcher b6-overlay fuelgauged b6-battlog b6-wifi b6-ntp b6slot
fi
add shutdown killprocs mount-ro savecache

# ext4 without orphan_file (kernel >= 5.15); the stock kernel is 4.19
rm -f "$OUT"
mke2fs -q -t ext4 -O ^orphan_file -L "${LABEL:-b6root}" -d "$R" "$OUT" "${SIZE_MIB}M"
