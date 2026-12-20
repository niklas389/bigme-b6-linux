#!/usr/bin/env bash
# Build a mainline test boot image for slot A of the Bigme B6 (docs/mainline.md).
#
# Usage: mainline/build.sh [STOCK_BOOT_TEMPLATE] [OUT]
#   template default dumps/2026-12-06/full/boot_a.bin (header v2 layout, load addresses, AVB properties)
#   out      default work/mainline/b6-mainline.img
# Needs: kernel.org source in work/src/mainline/linux-$KVER (sha256 checked when downloaded),
#        aarch64-linux-gnu-gcc, avbtool, python3. B6_EXTRA_CONFIG=FILE appends a config fragment (one-off debug builds).
# Image: arm64 defconfig with every platform but MediaTek off + mainline/b6.config, no modules;
#        DTB mt6765-bigme-b6 (dtc -@: LK applies the stock dtbo_a overlay); initramfs = mainline/init-test.c;
#        cmdline keeps the stock "bootopt" (LK reads it) + ignore_loglevel printk.devkmsg=on (init report not
#        rate-limited) clk_ignore_unused pd_ignore_unused regulator_ignore_unused (nothing LK left on is switched
#        off) panic=10 mem_sleep_default=s2idle ("mem" = s2idle: PSCI SYSTEM_SUSPEND ("deep") is untested,
#        docs/power-mainline.md "Suspend"). Kernel patches: mainline/patches/*.patch.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
KVER=${KVER:-7.3.8}
KSRC=${KSRC:-$REPO/work/src/mainline/linux-$KVER}
O=$REPO/work/mainline/build
TEMPLATE=${1:-$REPO/dumps/2026-12-06/full/boot_a.bin}
OUT=${2:-$REPO/work/mainline/b6-mainline.img}
CROSS=${CROSS_COMPILE:-aarch64-linux-gnu-}
export PATH=$REPO/tools/hostbin:$PATH   # bc stand-in (timeconst.h)
MK=(make -C "$KSRC" O="$O" ARCH=arm64 CROSS_COMPILE="$CROSS" -j"$(nproc)")
[ -f "$KSRC/Makefile" ] || { echo "kernel source missing: $KSRC" >&2; exit 1; }
mkdir -p "$O" "$REPO/work/mainline"

# Kernel patches (mainline/patches/*.patch, -p1), applied once: skipped when they already reverse-apply
for p in "$REPO"/mainline/patches/*.patch; do
	[ -e "$p" ] || continue
	if patch -d "$KSRC" -p1 -R -s -f --dry-run < "$p" >/dev/null 2>&1; then continue; fi
	# forward dry run first: a patch that fails half-way would leave the tree changed (hunks applied twice)
	patch -d "$KSRC" -p1 -s -N -f --dry-run < "$p" >/dev/null 2>&1 ||
		{ echo "patch failed (tree unchanged; overlapping context with a later patch?): $p" >&2; exit 1; }
	patch -d "$KSRC" -p1 -s -N < "$p" || { echo "patch failed: $p" >&2; exit 1; }
	echo "applied $(basename "$p")"
done

# Device tree: our files into the tree, built with the kernel's dtc and includes; -@ for __symbols__
# Own drivers (mainline/drivers/, Kconfig/Makefile entries from the patches): copied on every build
cp "$REPO/mainline/drivers/b6-epd-pmic.c" "$KSRC/drivers/misc/"
# E2: e-ink engine + the portable core (mainline/eink/) + the panel driver (patch 0015 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/mtk_eink.c" "$REPO/mainline/eink/eink_core.c" "$REPO/mainline/eink/eink_core.h" \
	"$REPO/mainline/eink/eink_stock.c" "$REPO/mainline/eink/eink_stock.h" \
	"$KSRC/drivers/gpu/drm/mediatek/"
cp "$REPO/mainline/drivers/panel-b6-eink.c" "$KSRC/drivers/gpu/drm/panel/"
cp "$REPO/mainline/drivers/b6-eink.h" "$KSRC/include/linux/"
# Fuel gauge (docs/battery-gauge.md; patch 0016 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/mt6357-fg.c" "$KSRC/drivers/power/supply/"
# CONNSYS power control, WiFi step W1 (docs/wifi-mainline.md; patch 0019 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/b6-consys.c" "$KSRC/drivers/misc/"
# Power management bring-up, SPM/MCDI ATF calls (docs/power-mainline.md; patch 0021 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/b6-pm.c" "$KSRC/drivers/misc/"
# CPU DVFS through the SSPM (docs/power-mainline.md "cpufreq"; patch 0023 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/b6-cpufreq.c" "$REPO/mainline/drivers/b6-cpufreq.h" "$KSRC/drivers/cpufreq/"
# CPU voltage tracking with the EEM block (docs/power-mainline.md "Live voltage tracking"; same Kconfig entry)
cp "$REPO/mainline/drivers/b6-eem.c" "$KSRC/drivers/cpufreq/"
# eFuse copy from LK as nvmem (thermal calibration; patch 0025 adds Kconfig/Makefile entries)
cp "$REPO/mainline/drivers/b6-devinfo.c" "$KSRC/drivers/nvmem/"
# RAM console of LK: kernel part cleared as stock, no crash-dump pass after a reboot (patch 0030)
cp "$REPO/mainline/drivers/b6-bootreason.c" "$KSRC/drivers/power/reset/"

DTSDIR=$KSRC/arch/arm64/boot/dts/mediatek
cp "$REPO"/mainline/dts/*.dts* "$DTSDIR/"
grep -q 'mt6765-bigme-b6.dtb' "$DTSDIR/Makefile" ||
	printf '\ndtb-$(CONFIG_ARCH_MEDIATEK) += mt6765-bigme-b6.dtb\nDTC_FLAGS_mt6765-bigme-b6 := -@\n' >> "$DTSDIR/Makefile"

# Config: defconfig, all other platforms off, our fragment on top; check that every fragment line took effect
FRAG=$O/b6-full.config
{
	sed -nE 's/^config (ARCH_[A-Z0-9_]+)$/\1/p' "$KSRC/arch/arm64/Kconfig.platforms" |
		grep -v -x -e ARCH_MEDIATEK | sed 's/.*/# CONFIG_& is not set/'
	cat "$REPO/mainline/b6.config"
	# optional extra fragment for one-off debug builds (e.g. tracing), not checked below
	[ -z "${B6_EXTRA_CONFIG:-}" ] || cat "$B6_EXTRA_CONFIG"
} > "$FRAG"
"${MK[@]}" -s defconfig >/dev/null
(cd "$O" && "$KSRC/scripts/kconfig/merge_config.sh" -m -O "$O" .config "$FRAG" >/dev/null)
"${MK[@]}" -s olddefconfig >/dev/null
miss=0
while IFS= read -r l; do
	case $l in
	CONFIG_*=*) grep -qx "$l" "$O/.config" || { echo "config: $l not set" >&2; miss=1; } ;;
	"# CONFIG_"*" is not set") s=${l#\# }; s=${s% is not set}; ! grep -q "^$s=" "$O/.config" ||
		{ echo "config: $s still set" >&2; miss=1; } ;;
	esac
done < "$REPO/mainline/b6.config"
[ $miss = 0 ] || exit 1

"${MK[@]}" -s Image.gz mediatek/mt6765-bigme-b6.dtb
DTB=$O/arch/arm64/boot/dts/mediatek/mt6765-bigme-b6.dtb
grep -q __symbols__ "$DTB" || { echo "DTB has no __symbols__" >&2; exit 1; }

# initramfs: the test init + static busybox (shell on the USB gadget; applets linked at boot)
BUSYBOX=${BUSYBOX:-$REPO/work/busybox-static}
[ -x "$BUSYBOX" ] || { echo "static aarch64 busybox missing: $BUSYBOX (initramfs/build.sh downloads it)" >&2; exit 1; }
R=$REPO/work/mainline/root
rm -rf "$R" && mkdir -p "$R"/{dev,proc,sys,bin,sbin,usr/bin,usr/sbin,mnt,tmp}
cp "$BUSYBOX" "$R/bin/busybox"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6i2cget" "$REPO/initramfs/b6i2cget.c"
"${CROSS}strip" "$R/bin/b6i2cget"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6kms" "$REPO/initramfs/b6kms.c"
"${CROSS}strip" "$R/bin/b6kms"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6play" "$REPO/initramfs/b6play.c"
"${CROSS}strip" "$R/bin/b6play"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6du" "$REPO/initramfs/b6du.c"
"${CROSS}strip" "$R/bin/b6du"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6empty" "$REPO/initramfs/b6empty.c"
"${CROSS}strip" "$R/bin/b6empty"
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/bin/b6peek" "$REPO/initramfs/b6peek.c"
"${CROSS}strip" "$R/bin/b6peek"
# E2a: test client of the e-ink engine (atomic KMS); its model uses the same portable core as the engine
"${CROSS}gcc" -static -O2 -Wall -Wextra -Werror -I "$REPO/mainline/eink" -o "$R/bin/b6e2" "$REPO/initramfs/b6e2.c" \
	"$REPO/mainline/eink/eink_core.c"
"${CROSS}strip" "$R/bin/b6e2"
# E3a: einkd (KMS backend), einkctl, einkterm, run from /run/b6bin in the chroot
for p in einkd einkctl einkterm; do
	"${CROSS}gcc" -static -O2 -Wall -Wextra -Werror -o "$R/bin/$p" "$REPO/einkd/$p.c" -lm
	"${CROSS}strip" "$R/bin/$p"
done
# M4-2: control-line template frame with drive 0 (derived from the DT timing, no panel data)
mkdir -p "$R/frames"
python3 "$REPO/tools/eink_frames.py" template -o "$R/frames/template.raw"
# M4-4: DU square frames (generator) and the DU drive sequences per temperature range (stock waveform; panel data:
# only in the image, which stays in work/). WAVEFORM overrides the waveform dump.
WAVEFORM=${WAVEFORM:-$REPO/dumps/waveform.bin}
python3 "$REPO/tools/eink_frames.py" square --area 200,848,327,975 --drive 1 -o "$R/frames/du_black.raw"
python3 "$REPO/tools/eink_frames.py" square --area 200,848,327,975 --drive 2 -o "$R/frames/du_white.raw"
python3 "$REPO/tools/eink_frames.py" du-seq "$WAVEFORM" -o "$R/frames/du_seq.txt"
# M4-5: full-screen updates for b6play (gzip; the manifest carries frame count and FNV-1a 64): INIT at range 13
# (what LK runs on every boot), GC16 white -> 16 grey bands and back for ranges 7..10 (room temperature)
P=$R/frames/play
rm -rf "$P" && mkdir -p "$P"
head -1 "$R/frames/du_seq.txt" > "$P/manifest.txt"
playraw() {  # name kind slot range old new
	python3 "$REPO/tools/eink_frames.py" raw "$WAVEFORM" --slot "$3" --temp-index "$4" --old "$5" --new "$6" \
		-o "$P/$1.raw" --manifest "$P/manifest.txt" --name "$1" --kind "$2"
	gzip -9 -n "$P/$1.raw"
}
playraw init_r13 fixed INIT 13 white white
for r in 7 8 9 10; do
	playraw gc16_up_r$r temp GC16 $r white ramp16
	playraw gc16_down_r$r temp GC16 $r ramp16 white
done
# E0: waveform for the kernel engine (request_firmware "b6/waveform.bin"; panel data: image only, never committed)
mkdir -p "$R/lib/firmware/b6"
cp "$WAVEFORM" "$R/lib/firmware/b6/waveform.bin"
# stock dither type 2 map (request_firmware "b6/dither2.bin", optional; Bigme data from the stock Image)
if ! python3 "$REPO/tools/b6_dither2.py" extract "${STOCK_IMAGE:-$REPO/work/boot/Image}" -o "$R/lib/firmware/b6/dither2.bin" > /dev/null; then
	echo "no dither type 2 map (stock Image missing): the plane refuses dither 2" >&2
fi
"${CROSS}gcc" -static -Os -Wall -Wextra -Werror -o "$R/init" "$REPO/mainline/init-test.c"
"${CROSS}strip" "$R/init"
python3 "$REPO/tools/mkcpio.py" "$R" -o "$REPO/work/mainline/initramfs.cpio.gz" \
	--dev /dev/console:c:5:1:600 --dev /dev/kmsg:c:1:11:644 --dev /dev/null:c:1:3:666

python3 "$REPO/tools/repack_boot.py" "$TEMPLATE" -o "$OUT" --kernel "$O/arch/arm64/boot/Image.gz" --dtb "$DTB" \
	--ramdisk "$REPO/work/mainline/initramfs.cpio.gz" --cmdline "bootopt=64S3,32N2,64N2 ignore_loglevel printk.devkmsg=on clk_ignore_unused pd_ignore_unused regulator_ignore_unused panic=10 mem_sleep_default=s2idle"
"$REPO/tools/avb_footer.sh" "$TEMPLATE" "$OUT"
echo "$OUT: Linux $(cat "$O/include/config/kernel.release")"
