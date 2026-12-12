#!/bin/sh
# debian/firmware-deb.sh [OUTDIR]: Debian package b6-connsys-firmware (Architecture all) with the CONNSYS firmware
# b6-consys and mt76 load on mainline (WiFi/BT MCU ROM patch + RAM code, N9 WiFi RAM code, WMT config).
# Source: the device's own vendor partition as extracted to work/super/vendor/firmware (tools/collect_vendor.sh);
# version = the vendor build (ro.vendor.build.version.incremental). Proprietary MediaTek firmware: the package is
# built locally from the device's data and stays in work/ (never committed or published).
# Built with dpkg-deb in the Debian tool root (tools/debian_toolroot.py; the host needs no dpkg).
# Output: OUTDIR (default work/debian/pkgs)/b6-connsys-firmware_VERSION_all.deb; prints its path.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
FW=${FW:-$REPO/work/super/vendor/firmware}
PROP=${PROP:-$REPO/work/super/vendor/build.prop}
OUT=${1:-$REPO/work/debian/pkgs}
TR=${TOOLROOT:-$REPO/work/debian/toolroot}
FILES="soc1_0_patch_mcu_1_1_hdr.bin soc1_0_ram_mcu_1_1_hdr.bin soc1_0_ram_bt_1_1_hdr.bin soc1_0_ram_wifi_1_1_hdr.bin
WIFI_RAM_CODE_soc1_0_1_1.bin WMT_SOC.cfg"

for f in $FILES; do
	[ -s "$FW/$f" ] || { echo "missing $FW/$f (tools/collect_vendor.sh)" >&2; exit 1; }
done
INC=$(sed -n 's/^ro\.vendor\.build\.version\.incremental=//p' "$PROP" 2>/dev/null | head -n1)
case $INC in ''|*[!0-9A-Za-z.+~]*) echo "no usable vendor build id in $PROP" >&2; exit 1 ;; esac
VER="$INC-1"
case $INC in [0-9]*) ;; *) VER="0~$INC-1" ;; esac

mkdir -p "$OUT"
case $OUT in "$REPO"/work/*) ;; *) echo "OUTDIR must be under work/ (tool root sees only work/)" >&2; exit 1 ;; esac
P=$REPO/work/debian/fwpkg
rm -rf "$P"
mkdir -p "$P/DEBIAN" "$P/usr/lib/firmware" "$P/usr/share/doc/b6-connsys-firmware"
for f in $FILES; do install -m 0644 "$FW/$f" "$P/usr/lib/firmware/$f"; done
SIZE=$(du -sk "$P/usr" | cut -f1)
cat > "$P/DEBIAN/control" <<EOF
Package: b6-connsys-firmware
Version: $VER
Architecture: all
Maintainer: bigme-b6-linux <root@localhost>
Section: non-free-firmware/kernel
Priority: optional
Installed-Size: $SIZE
Description: MediaTek MT6765 CONNSYS firmware for the Bigme B6 (mainline)
 WiFi/BT MCU ROM patch and RAM code, N9 WiFi RAM code and the WMT configuration, loaded by b6-consys and
 mt76 on the mainline kernel. Taken from the device's own vendor partition (build $INC).
EOF
cat > "$P/usr/share/doc/b6-connsys-firmware/copyright" <<EOF
Proprietary MediaTek firmware from the Bigme B6's vendor partition (build $INC).
Built locally from the device's own data; not for redistribution.
EOF
NAME="b6-connsys-firmware_${VER}_all.deb"
in_tr() { echo "/work/${1#"$REPO"/work/}"; }
python3 "$REPO/tools/debian_toolroot.py" run "$TR" dpkg-deb --root-owner-group -Zxz --build "$(in_tr "$P")" \
	"$(in_tr "$OUT")/$NAME" > /dev/null
rm -rf "$P"
echo "$OUT/$NAME"
