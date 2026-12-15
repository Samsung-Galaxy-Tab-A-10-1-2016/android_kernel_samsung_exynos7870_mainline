#!/bin/sh
# Rewrite eMMC block-device paths in a LineageOS 20 gtaxllte/gtaxlwifi ramdisk
# fstab so that Android first-stage init can find the partitions on Linux 6.18.
#
# Why: first-stage init (BlockDevInitializer::HandleUevent) matches the
# fstab entry's basename against the uevent's PARTNAME (GPT label, e.g.
# "SYSTEM") and only falls back to the sysfs basename ("mmcblk0p19") when
# PARTNAME is empty.  A raw "/dev/block/mmcblk0p19" entry therefore never
# matches, init waits 10 s and calls InitFatalReboot.
#
# On 6.18 the controller sits below the soc@0 simple-bus, so ueventd creates
#   /dev/block/platform/soc@0/13540000.dwmmc0/by-name/<LABEL>
# (the 3.18 kernel produced /dev/block/platform/13540000.dwmmc0/...).
#
# Usage: fix-ramdisk-fstab.sh <extracted-ramdisk-dir>
# Edits in place with sed -i, keeps line endings and file modes (no repack).
set -eu
root="${1:?usage: $0 <extracted-ramdisk-dir>}"
base=/dev/block/platform/soc@0/13540000.dwmmc0/by-name
for f in "$root"/fstab.* "$root"/first_stage_ramdisk/fstab.*; do
	[ -f "$f" ] || continue
	echo "patching $f"
	sed -i \
	  -e "s#/dev/block/mmcblk0p3\([[:space:]]\)#$base/EFS\1#" \
	  -e "s#/dev/block/mmcblk0p9\([[:space:]]\)#$base/BOOT\1#" \
	  -e "s#/dev/block/mmcblk0p10\([[:space:]]\)#$base/RECOVERY\1#" \
	  -e "s#/dev/block/mmcblk0p11\([[:space:]]\)#$base/OTA\1#" \
	  -e "s#/dev/block/mmcblk0p19\([[:space:]]\)#$base/SYSTEM\1#" \
	  -e "s#/dev/block/mmcblk0p20\([[:space:]]\)#$base/CACHE\1#" \
	  -e "s#/dev/block/mmcblk0p21\([[:space:]]\)#$base/HIDDEN\1#" \
	  -e "s#/dev/block/mmcblk0p23\([[:space:]]\)#$base/USERDATA\1#" \
	  -e "s#/dev/block/platform/13540000.dwmmc0/by-name/#$base/#" \
	  "$f"
	grep -n "by-name\|mmcblk0p" "$f" || true
done
