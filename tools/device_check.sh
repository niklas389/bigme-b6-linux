#!/usr/bin/env bash
# Read-only inventory of the connected B6. Changes nothing on the device.
# Works in Android (adb) or bootloader (fastboot) state.
# Output: work/device/check-<timestamp>.txt
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$HERE/../work/device
mkdir -p "$OUT"
F=$OUT/check-$(date +%Y%m%d-%H%M%S).txt

{
  echo "# host"; command -v adb fastboot picocom mtk 2>/dev/null; echo
  if adb get-state >/dev/null 2>&1; then
    echo "# adb (Android)"
    adb shell getprop ro.product.model
    adb shell getprop ro.build.fingerprint
    adb shell getprop ro.boot.slot_suffix
    adb shell getprop ro.boot.verifiedbootstate
    adb shell getprop ro.boot.flash.locked
    adb shell uname -a
    adb shell cat /proc/cmdline 2>/dev/null || echo "(cmdline needs root)"
  elif fastboot devices | grep -q .; then
    echo "# fastboot"
    fastboot getvar all 2>&1
  else
    echo "no device in adb or fastboot mode"
  fi
} > "$F" 2>&1
cat "$F"
echo "saved: $F"
