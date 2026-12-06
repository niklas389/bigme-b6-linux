#!/usr/bin/env bash
# Build the minimal test boot image: stock kernel + DTB + our initramfs.
#
# Usage: initramfs/build.sh /path/to/boot_a.bin [out.img]
#        INIT=init-ping initramfs/build.sh ...   # sign-of-life image (reboots into fastboot)
# Needs: python3, curl, tar, xz, ar (binutils), aarch64-linux-gnu-as/-ld/-gcc, kbd (console font).
# Downloads Debian's static arm64 busybox (or set BUSYBOX=/path/to/static/aarch64/busybox).
set -euo pipefail

TEMPLATE=${1:?usage: $0 boot_a.bin [out.img]}
INIT=${INIT:-init}
case $INIT in init) DEF=work/b6-linux-test.img ;; *) DEF=work/b6-linux-${INIT#init-}.img ;; esac
OUT=${2:-$DEF}
AS=${AS:-aarch64-linux-gnu-as}
LD=${LD:-aarch64-linux-gnu-ld}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
WORK=$REPO/work/initramfs
DEBIAN=${DEBIAN:-https://deb.debian.org/debian}

rm -rf "$WORK" && mkdir -p "$WORK/root/bin" "$WORK/dl"

if [ -z "${BUSYBOX:-}" ]; then
  # Debian's busybox-static has the full applet set (mdev, telnetd, udhcpd);
  # Alpine's lacks telnetd/udhcpd. Integrity: SHA256 from the Packages index.
  curl -fsSL "$DEBIAN/dists/stable/main/binary-arm64/Packages.xz" | xz -dc > "$WORK/dl/Packages"
  STANZA=$(awk '/^Package: busybox-static$/{f=1} f{print} f&&/^$/{exit}' "$WORK/dl/Packages")
  FILE=$(echo "$STANZA" | awk '/^Filename:/{print $2}')
  SUM=$(echo "$STANZA" | awk '/^SHA256:/{print $2}')
  [ -n "$FILE" ] || { echo "busybox-static not found in Debian index"; exit 1; }
  echo "busybox-static: $FILE"
  curl -fsSL -o "$WORK/dl/bb.deb" "$DEBIAN/$FILE"
  echo "$SUM  $WORK/dl/bb.deb" | sha256sum -c --quiet
  (cd "$WORK/dl" && ar x bb.deb && tar -xJf data.tar.xz ./usr/bin/busybox)
  BUSYBOX=$WORK/dl/usr/bin/busybox
fi
file "$BUSYBOX" 2>/dev/null | grep -q "aarch64.*static" || \
  echo "warning: $BUSYBOX does not look like a static aarch64 binary"

install -m 0755 "$BUSYBOX" "$WORK/root/bin/busybox"
install -m 0755 "$HERE/$INIT" "$WORK/root/init"
"$AS" -o "$WORK/reboot-bootloader.o" "$HERE/reboot-bootloader.S"
"$LD" -static -o "$WORK/reboot-bootloader" "$WORK/reboot-bootloader.o"
install -m 0755 "$WORK/reboot-bootloader" "$WORK/root/bin/reboot-bootloader"
mkdir -p "$WORK/root"/{proc,sys,dev,tmp,run,mnt,sbin,etc}

# Device tools and the e-ink console (einkd/, initramfs/*.c)
CC=${CC:-aarch64-linux-gnu-gcc}
STRIP=${STRIP:-aarch64-linux-gnu-strip}
OUT=$WORK/root/bin CC=$CC STRIP=$STRIP bash "$REPO/einkd/build.sh" >/dev/null
for p in eink-test evdump b6keys b6slot; do
  "$CC" -static -Os -Wall -Wextra -Werror -o "$WORK/root/bin/$p" "$HERE/$p.c"
  "$STRIP" "$WORK/root/bin/$p"
done
install -m 0755 "$HERE/b6-console.sh" "$WORK/root/etc/b6-console.sh"
# Console font: not in the repo; default from the host's kbd package (Terminus 8x16, drawn at 2x)
FONT=${FONT:-/usr/share/kbd/consolefonts/Lat2-Terminus16.psfu.gz}
mkdir -p "$WORK/root/usr/share/einkd"
case $FONT in
  *.gz) gzip -dc "$FONT" > "$WORK/root/usr/share/einkd/font.psf" ;;
  *) install -m 0644 "$FONT" "$WORK/root/usr/share/einkd/font.psf" ;;
esac
# Regal data file ("eink_key", docs/eink-driver.md): proprietary, never in git. Taken from the
# device's own vendor partition (tools/collect_vendor.sh); the image then must not be shared.
EINK_KEY=${EINK_KEY:-$REPO/work/super/vendor/system/eink_key}
if [ -f "$EINK_KEY" ]; then
  mkdir -p "$WORK/root/vendor/system"
  install -m 0644 "$EINK_KEY" "$WORK/root/vendor/system/eink_key"
  echo "eink_key included: Regal available. This image contains vendor data; do not share it."
else
  echo "eink_key not found ($EINK_KEY): einkd falls back from Regal to HD"
fi

python3 "$REPO/tools/mkcpio.py" "$WORK/root" -o "$WORK/initramfs.cpio.gz" \
  --dev /dev/console:c:5:1:600 --dev /dev/null:c:1:3:666 --dev /dev/kmsg:c:1:11:644
mkdir -p "$(dirname "$OUT")"
python3 "$REPO/tools/repack_boot.py" "$TEMPLATE" -o "$OUT" --ramdisk "$WORK/initramfs.cpio.gz"

# AVB hash footer, like the stock boot image. Without one LK never loads the header
# (ASSERT g_boot_info.hdr_loaded). boot is a chained partition in vbmeta_x; we cannot sign
# with Bigme's key, so we sign with a local test key: on an unlocked (orange) device libavb
# reports the key mismatch as an allowed verification error and boots.
AVBTOOL=${AVBTOOL:-avbtool}
if command -v "$AVBTOOL" >/dev/null; then
  INFO=$("$AVBTOOL" info_image --image "$TEMPLATE")
  PART_SIZE=$(echo "$INFO" | awk '/^Image size:/{print $3; exit}')
  KEY=$REPO/work/avb/test-rsa2048.pem
  [ -f "$KEY" ] || { mkdir -p "$(dirname "$KEY")"; openssl genrsa -out "$KEY" 2048 2>/dev/null; }
  PROPS=()
  while IFS= read -r p; do PROPS+=(--prop "$p"); done < <(echo "$INFO" |
    sed -nE "s/^ +Prop: (com\.android\.build\.boot\.[a-z_]+) -> '(.*)'$/\1:\2/p")
  "$AVBTOOL" add_hash_footer --image "$OUT" --partition_name boot --partition_size "$PART_SIZE" \
    --algorithm SHA256_RSA2048 --key "$KEY" "${PROPS[@]}"
  echo "AVB footer added (partition size $PART_SIZE, test key $KEY)"
else
  echo "warning: avbtool not found; image has no AVB footer and LK will refuse it"
fi
echo
echo "fastboot boot is broken on the May 2026 LK; test via slot B:"
echo "  fastboot flash boot_b $OUT && fastboot --set-active=b && fastboot reboot   (docs/first-boot.md)"
