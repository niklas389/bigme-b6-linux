#!/bin/sh
# debian/pkg.sh [OUTDIR]: the B6's own Debian packages (arm64), from this repository only: no dumps, no device
# data, nothing that may not be redistributed. Run by the image build (debian/build.sh) and by CI
# (.github/workflows/packages.yml), which publishes them through the APT archive (tools/aptrepo.py).
#
#   b6-base            scripts, configuration, units, small static helpers, MTP responder
#   b6-einkd           e-ink display server (einkd, einkctl, einkterm, b6-clocksleep)
#   b6-ui              Qt system app, launcher, Settings, einkd Qt platform plugin
#   b6-ui-fonts        icon fonts (large and rarely changed: a package of their own)
#   b6-release         only the version of the release; the one package that is new in every release
#   b6-koreader-port   KOReader port (frontend, plugins) and its start script; needs the koreader package
#   b6-kernel          mainline boot image; installing it writes the slot that is not booted as a trial
#                      (b6-kernel install); only with B6_KERNEL_IMAGE or an image in work/mainline/
#
# B6_PREV=DIR (packages of the published archive, tools/aptrepo.py pull): a package with the same content as the
# newest one there is not released again; its published file is put into OUTDIR (tools/pkgsame.py). Only for a
# tagged version; other builds only say which packages are unchanged. Our packages therefore have different
# versions, and depend on each other with ">=" the version that was current when they were built.
#
# b6-base carries the APT source of the project's archive (B6_APT_URL) when debian/b6-archive.asc exists.
# Version: B6_VERSION, else from git: tag vX on HEAD -> X, otherwise 0~git<commit count>.<hash> (sorts below
# every tagged version). Paths stay under /usr/local and /etc as the image has always had them. Units are
# enabled at the first installation, never started or restarted by a package (an update takes effect at the
# next start of the service or reboot). Configuration under /etc that users change is a conffile.
# Output: OUTDIR (default work/debian/pkgs, must be under work/); prints the package paths.
# Test: tools/tests/test_debian_pkg.py.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$REPO/work/debian/pkgs}
W=$REPO/work/debian/pkg
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
case $OUT in "$REPO"/work/*) ;; *) echo "OUTDIR must be under $REPO/work" >&2; exit 1 ;; esac
if [ -z "${B6_VERSION:-}" ]; then
	tag=$(git -C "$REPO" describe --tags --exact-match --match 'v[0-9]*' 2>/dev/null || true)
	if [ -n "$tag" ]; then B6_VERSION=${tag#v}
	else B6_VERSION="0~git$(git -C "$REPO" rev-list --count HEAD).$(git -C "$REPO" rev-parse --short=8 HEAD)"; fi
fi
V=$B6_VERSION
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -C "$REPO" log -1 --format=%ct 2>/dev/null || echo 0)}
OV=$REPO/debian/overlay
rm -rf "$W"
mkdir -p "$W" "$OUT"

# Units enabled at the first installation, by package (debian/build.sh enabled the same list before)
UNITS_base="b6-panel-data.service b6-watchdog.service b6-serial.service b6net.service b6-pm.service b6-wifi.service
b6-usb.service b6keys.service b6light.service b6-battlog.service b6-gauge.service b6-gauge.timer b6-boot-ok.service
systemd-networkd.service systemd-resolved.service systemd-timesyncd.service"
UNITS_einkd="einkd.service"
UNITS_ui="b6-system.service b6-launcher.service b6-rescue-ui.service b6-clockfont.service b6-settings-helper.socket"
UNITS_koreader=""
MASK_base="systemd-networkd-wait-online.service apt-daily.timer apt-daily-upgrade.timer getty@tty1.service"
# Overlay files that belong to the image, not to a package (they differ between the main and the rescue root)
# (etc/default/dropbear belongs to Debian's dropbear package: the image build replaces its content)
IMAGE_ONLY="etc/fstab etc/hostname etc/hosts etc/b6-mainline etc/default/dropbear var/log/journal/.keep"

owner() {	# overlay path -> package
	case $1 in
	etc/systemd/system/einkd.service|etc/systemd/system/einkterm.service|etc/default/einkd) echo einkd ;;
	etc/systemd/system/b6-system.service|etc/systemd/system/b6-launcher.service|etc/systemd/system/b6-rescue-ui.service|etc/systemd/system/b6-clockfont.service|\
	etc/systemd/system/b6-settings*|etc/polkit-1/*|etc/fonts/*|usr/share/b6/apps/20-terminal.app|\
	usr/share/b6/apps/30-settings.app) echo ui ;;
	etc/systemd/system/koreader.service|usr/share/b6/apps/10-koreader.app) echo koreader ;;
	*) echo base ;;
	esac
}
(cd "$OV" && find . \( -type f -o -type l \) | sed 's|^\./||' | sort) | while read -r f; do
	case " $IMAGE_ONLY " in *" $f "*) continue ;; esac
	p=$(owner "$f")
	mkdir -p "$W/$p/$(dirname "$f")"
	cp -a "$OV/$f" "$W/$p/$f"
done

# ---- b6-base
B=$W/base
mkdir -p "$B/usr/local/bin" "$B/usr/local/sbin" "$B/etc"
for f in b6-pm b6-wifi b6-suspend b6-battlog b6-gauge b6-serial b6-power-key b6-power b6-panel-data b6-sdcard b6-bluetooth b6-factory-reset; do
	install -m 0755 "$REPO/rootfs/overlay/usr/local/sbin/$f" "$B/usr/local/sbin/$f"
done
for f in b6-pm.conf b6-wifi.conf b6-power.conf b6-keys.conf; do
	install -D -m 0644 "$REPO/rootfs/overlay/etc/$f" "$B/etc/$f"
done
for p in b6net b6light b6peek b6keys b6slot; do
	"$CC" -static -Os -Wall -Wextra -Werror -o "$B/usr/local/bin/$p" "$REPO/initramfs/$p.c"
	"$STRIP" "$B/usr/local/bin/$p"
done
${AS:-aarch64-linux-gnu-as} -o "$W/rb.o" "$REPO/initramfs/reboot-bootloader.S"
${LD:-aarch64-linux-gnu-ld} -static -o "$B/usr/local/bin/reboot-bootloader" "$W/rb.o"
# umtprd: the commit and SHA-512 of rootfs/umtp/APKBUILD, plus our two patches, static
UC=$(sed -n 's/^_commit=//p' "$REPO/rootfs/umtp/APKBUILD")
USUM=$(awk '/^sha512sums=/ { f = 1; next } f && /tar\.gz/ { print $1; exit }' "$REPO/rootfs/umtp/APKBUILD")
U=$REPO/work/src/umtp
[ -n "$UC" ] && [ -n "$USUM" ] || { echo "umtprd: no commit/sha512 in rootfs/umtp/APKBUILD" >&2; exit 1; }
if ! echo "$USUM  $U/src.tar.gz" | sha512sum -c - > /dev/null 2>&1; then
	mkdir -p "$U"
	curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors "https://github.com/viveris/uMTP-Responder/archive/$UC.tar.gz" -o "$U/src.tar.gz"
	echo "$USUM  $U/src.tar.gz" | sha512sum -c - > /dev/null
fi
rm -rf "$U/uMTP-Responder-$UC"
tar -xzf "$U/src.tar.gz" -C "$U"
patch -d "$U/uMTP-Responder-$UC" -p1 -s < "$REPO/rootfs/umtp/reopen-endpoints.patch"
patch -d "$U/uMTP-Responder-$UC" -p1 -s < "$REPO/rootfs/umtp/endpoint-shutdown.patch"
# (it prints its build date: the last change of our patches)
SOURCE_DATE_EPOCH=$("$REPO/tools/src_epoch.sh" rootfs/umtp) make -s -C "$U/uMTP-Responder-$UC" CC="$CC" CFLAGS="-I./inc -Wall -Os" LDFLAGS="-static -lpthread -lrt" > /dev/null
install -m 0755 "$U/uMTP-Responder-$UC/umtprd" "$B/usr/local/bin/umtprd"
"$STRIP" "$B/usr/local/bin/umtprd"
mkdir -p "$B/usr/share/b6" "$B/var/lib/b6-wifi" "$B/etc/wpa_supplicant" "$B/mnt/main"
# APT source of this project's archive, once its public key is in the repository (docs/packages.md): the reader
# then gets new versions through Settings -> System updates. The key is the only one this source trusts.
APT_URL=${B6_APT_URL:-https://niklas389.github.io/bigme-b6-linux}
if [ -f "$REPO/debian/b6-archive.asc" ]; then
	install -D -m 0644 "$REPO/debian/b6-archive.asc" "$B/usr/share/keyrings/b6-archive.asc"
	mkdir -p "$B/etc/apt/sources.list.d"
	cat > "$B/etc/apt/sources.list.d/b6.sources" <<EOF
Types: deb
URIs: $APT_URL
Suites: stable
Components: main
Architectures: arm64
Signed-By: /usr/share/keyrings/b6-archive.asc
EOF
else
	echo "no archive key (debian/b6-archive.asc): b6-base without the APT source" >&2
fi

# ---- b6-einkd
E_=$W/einkd
mkdir -p "$E_/usr/local/bin" "$E_/usr/share/einkd" "$E_/usr/share/b6"
OUT=$E_/usr/local/bin CC=$CC STRIP=$STRIP bash "$REPO/einkd/build.sh" > /dev/null
FONT=${FONT:-}
for f in /usr/share/kbd/consolefonts/Lat2-Terminus16.psfu.gz /usr/share/consolefonts/Lat2-Terminus16.psf.gz; do
	[ -z "$FONT" ] && [ -f "$f" ] && FONT=$f
done
[ -n "$FONT" ] || { echo "console font Lat2-Terminus16 missing (kbd / console-setup-linux, or FONT=file)" >&2; exit 1; }
case $FONT in
	*.gz) gzip -dc "$FONT" > "$E_/usr/share/einkd/font.psf" ;;
	*) install -m 0644 "$FONT" "$E_/usr/share/einkd/font.psf" ;;
esac
python3 "$REPO/tools/b6_sleep_image.py" -o "$E_/usr/share/b6/sleep.pam"

# ---- b6-ui
Q=$W/ui
F=$W/uifonts
mkdir -p "$Q/usr/local/bin" "$Q/usr/share/fonts" "$F"
CC=$CC STRIP=$STRIP bash "$REPO/ui/build.sh" aarch64 > /dev/null
install -m 0755 "$REPO/work/ui/aarch64/b6-screen" "$Q/usr/local/bin/b6-screen"
"$REPO/qt/build.sh" arm64 > /dev/null
install -D -m 0644 "$REPO/work/qt/stage-arm64/usr/local/lib/qt6/plugins/platforms/libqeinkd.so" \
	"$Q/usr/lib/aarch64-linux-gnu/qt6/plugins/platforms/libqeinkd.so"
for q in b6-system b6-launcher b6-settings b6-clockfont; do
	install -m 0755 "$REPO/work/qt/stage-arm64/usr/local/bin/$q" "$Q/usr/local/bin/$q"
done
install -D -m 0755 "$REPO/work/qt/stage-arm64/usr/local/libexec/b6-settings-helper" "$Q/usr/local/libexec/b6-settings-helper"
"$REPO/qt/fetch-icons.sh" > /dev/null
MAT=$REPO/work/src/fonts/material
install -D -m 0644 "$MAT/MaterialSymbolsRounded.ttf" "$F/usr/share/fonts/material/MaterialSymbolsRounded.ttf"
install -D -m 0644 "$MAT/LICENSE" "$F/usr/share/doc/b6-ui-fonts/LICENSE.material-symbols"
sh "$REPO/ui/fetch-fonts.sh" 2> /dev/null
TABLER=$REPO/work/src/fonts/x/usr/share/fonts/tabler
for f in tabler-icons-200.ttf tabler-icons.ttf; do install -D -m 0644 "$TABLER/$f" "$F/usr/share/fonts/tabler/$f"; done
install -D -m 0644 "$TABLER/LICENSE" "$F/usr/share/doc/b6-ui-fonts/LICENSE.tabler-icons"
ln -sfn ../../lib/koreader/fonts/noto "$Q/usr/share/fonts/noto"
ln -sfn truetype/dejavu "$Q/usr/share/fonts/dejavu"

# ---- b6-koreader-port
K=$W/koreader
mkdir -p "$K/usr/local/share/koreader-b6" "$K/usr/local/sbin"
cp -r "$REPO/koreader/frontend" "$REPO/koreader/plugins" "$K/usr/local/share/koreader-b6/"
install -m 0755 "$REPO/rootfs/overlay/usr/local/sbin/b6-koreader" "$K/usr/local/sbin/b6-koreader"

# ---- b6-release
mkdir -p "$W/release/usr/share/b6"
echo "$V" > "$W/release/usr/share/b6/release"

# ---- maintainer scripts
postinst() {	# package, units to enable, units to mask
	cat > "$W/$1.postinst" <<EOF
#!/bin/sh
# Units are enabled (and a few of Debian's masked) at the first installation only; nothing is started or
# restarted: the new files take effect at the next start of the service or reboot.
set -e
if [ "\$1" = configure ] && [ -z "\$2" ]; then
	for u in $(echo $2); do systemctl enable "\$u" > /dev/null 2>&1 || echo "$1: could not enable \$u" >&2; done
	for u in $(echo $3); do systemctl mask "\$u" > /dev/null 2>&1 || true; done
fi
if [ "\$1" = configure ] && [ -d /run/systemd/system ]; then
	systemctl daemon-reload || true
	[ -z "\$2" ] || : > /run/reboot-required
fi
exit 0
EOF
}
postinst b6-base "$UNITS_base" "$MASK_base"
postinst b6-einkd "$UNITS_einkd" ""
# einkterm.service started at boot until 2026-12-25: take that enablement away on an update
sed -i 's|^exit 0$|rm -f /etc/systemd/system/multi-user.target.wants/einkterm.service\nexit 0|' "$W/b6-einkd.postinst"
postinst b6-ui "$UNITS_ui" ""
postinst b6-koreader-port "$UNITS_koreader" ""

v() { cat "$W/$1.version"; }	# version of a package of this build (an older one when it is unchanged)
deb() {	# stage name arch depends description [mkdeb options...]
	s=$1; n=$2; a=$3; d=$4; desc=$5; shift 5
	conf=$( (cd "$W/$s" && find etc -type f 2>/dev/null) | grep -v -e '^etc/systemd/system/' -e '^etc/udev/' \
		-e '^etc/tmpfiles.d/' -e '^etc/polkit-1/' | sort | sed 's|^|--conffile /|' | tr '\n' ' ')
	# shellcheck disable=SC2086
	python3 "$REPO/tools/mkdeb.py" "$W/$s" -o "$OUT/${n}_${V}_$a.deb" --name "$n" --version "$V" --arch "$a" \
		--depends "$d" --description "$desc" --section misc \
		--field "Homepage: https://github.com/niklas389/bigme-b6-linux" $conf "$@"
	v=$V
	if [ -n "${B6_PREV:-}" ] && same=$(python3 "$REPO/tools/pkgsame.py" "$OUT/${n}_${V}_$a.deb" "$B6_PREV"); then
		echo "$n: unchanged since ${same##*/}" >&2
		case $V in
		0~*) ;;
		*)	rm "$OUT/${n}_${V}_$a.deb"
			cp "$same" "$OUT/"
			v=$(python3 "$REPO/tools/aptrepo.py" fields "$same" | sed -n 's/^Version: //p') ;;
		esac
	fi
	echo "$v" > "$W/$n.version"
	echo "$OUT/${n}_${v}_$a.deb"
}
rm -f "$OUT"/b6-release_*.deb "$OUT"/b6-base_*.deb "$OUT"/b6-einkd_*.deb "$OUT"/b6-ui_*.deb "$OUT"/b6-ui-fonts_*.deb "$OUT"/b6-koreader-port_*.deb "$OUT"/b6-kernel_*.deb
deb release b6-release all "" \
	"Bigme B6: release version\nThe version of the whole system (Settings, Info). The other packages keep the version of the release that\nlast changed them."
deb base b6-base arm64 "b6-release, systemd, udev, dbus, iproute2, iw, wpasupplicant, rfkill, bluez, kmod, util-linux, e2fsprogs" \
	"Bigme B6: system scripts, configuration and units\nPower, sleep, WiFi, USB, battery gauge, kernel slots and the small helpers of the Bigme B6 e-ink reader\non the mainline kernel." \
	--script "postinst=$W/b6-base.postinst"
deb einkd b6-einkd arm64 "libc6" \
	"Bigme B6: e-ink display server\neinkd owns the panel and the input devices; einkctl controls it; einkterm is a terminal." \
	--script "postinst=$W/b6-einkd.postinst"
deb uifonts b6-ui-fonts all "" \
	"Bigme B6: icon fonts of the system app\nMaterial Symbols Rounded and Tabler Icons." --field "Replaces: b6-ui"
deb ui b6-ui arm64 "b6-base (>= $(v b6-base)), b6-einkd (>= $(v b6-einkd)), b6-ui-fonts (>= $(v b6-ui-fonts)), polkitd, $("$REPO/qt/sdk.sh" arm64 --print-runtime | tr ' ' '\n' | paste -sd, | sed 's/,/, /g')" \
	"Bigme B6: system app, launcher and Settings\nStatus bar, quick menu, power menu, home screen and Settings (Qt 6) with the einkd platform plugin." \
	--script "postinst=$W/b6-ui.postinst"
deb koreader b6-koreader-port all "b6-base (>= $(v b6-base)), b6-einkd (>= $(v b6-einkd)), koreader" \
	"Bigme B6: KOReader port\nDevice, screen and input support for KOReader on einkd, the B6 plugins and the start script." \
	--script "postinst=$W/b6-koreader-port.postinst"

# ---- b6-kernel (boot image built by mainline/build.sh)
IMG=${B6_KERNEL_IMAGE:-$REPO/work/mainline/b6-mainline.img}
if [ -f "$IMG" ]; then
	KS=$W/kernel
	install -D -m 0644 "$IMG" "$KS/usr/lib/b6/boot/b6-mainline.img"
	cat > "$W/b6-kernel.postinst" <<'EOF'
#!/bin/sh
# Writes the boot image to the slot that is not booted and makes it the next boot as a trial (b6-kernel
# install: read-back check; a failed trial falls back to the booted slot). Not in an image build (no slots).
set -e
if [ "$1" = configure ] && [ -e /dev/disk/by-partlabel/boot_a ] && grep -q androidboot.slot_suffix= /proc/cmdline 2>/dev/null; then
	/usr/local/sbin/b6-kernel install /usr/lib/b6/boot/b6-mainline.img
	: > /run/reboot-required
	echo "b6-kernel: the new kernel starts with the next reboot (trial boot)"
fi
exit 0
EOF
	deb kernel b6-kernel arm64 "b6-base (>= $(v b6-base))" \
		"Bigme B6: mainline Linux kernel (boot image)\nLinux with the B6 device tree and drivers as a signed boot image. Carries no panel data: the e-ink\nengine reads the waveform from the device's own partition (b6-panel-data in b6-base)." \
		--script "postinst=$W/b6-kernel.postinst" --section kernel
else
	echo "no boot image ($IMG): b6-kernel not built" >&2
fi
