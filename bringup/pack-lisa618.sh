#!/bin/bash
# Pack boot-lisa618.img, vendor_boot-lisa618.img, and dtbo-lisa618.img for lisa (SM7325)
# Usage: pack-lisa618.sh <slot boot.img> <slot vendor_boot.img>
set -euo pipefail

BOOT="${1:?Usage: $0 <boot.img> <vendor_boot.img>}"
VBOOT="${2:?Usage: $0 <boot.img> <vendor_boot.img>}"

R="${R:-/run/media/klozz/CrucialMX500/YupikKernel6.18}"
XPE="${XPE:-/run/media/klozz/CrucialMX500/xpe-21.0}"
CLANG_BIN="${CLANG:-$XPE/prebuilts/clang/host/linux-x86/clang-r596125/bin}"
O="$R/out"
ODT="$R/out-dt"
W="$R/pack-lisa"
MOD_STAGE="$R/out-lisa/modules"

UNPACK="python3 $XPE/system/tools/mkbootimg/unpack_bootimg.py"
MKBOOT="python3 $XPE/system/tools/mkbootimg/mkbootimg.py"
MKDTBO="python3 $XPE/system/libufdt/utils/src/mkdtboimg.py"

REL="$(cat "$O/include/config/kernel.release")"
BOOTARGS="${BOOTARGS:-panic=5 printk.devkmsg=on deferred_probe_timeout=-1 iommu.strict=1 androidboot.selinux=permissive}"

if [ ! -d "$MOD_STAGE" ] || [ -z "$(ls -A "$MOD_STAGE"/*.ko 2>/dev/null)" ]; then
    echo "ERROR: $MOD_STAGE has no .ko modules. Stage modules first." >&2
    exit 1
fi

rm -rf "$W"
mkdir -p "$W/rd" "$W/b" "$W/vb"

# 1. dtbo-lisa618.img
$MKDTBO create "$W/dtbo-lisa618.img" --page_size=4096 "$ODT/lisa-overlay.dtbo"

# 2. boot-lisa618.img (6.18 Image + 6.18 modules in /lib/modules/<release>)
$UNPACK --boot_img "$BOOT" --out "$W/b" >/dev/null
RD_FMT="$(file -b "$W/b/ramdisk")"
case "$RD_FMT" in
    *gzip*) RD_TYPE=gzip; (cd "$W/rd" && gzip -dc "$W/b/ramdisk" | cpio -id --quiet) ;;
    *LZ4*)  RD_TYPE=lz4;  (cd "$W/rd" && lz4 -dc "$W/b/ramdisk" | cpio -id --quiet) ;;
    *Zstandard*) RD_TYPE=zstd; (cd "$W/rd" && zstd -dc "$W/b/ramdisk" | cpio -id --quiet) ;;
    *cpio*) RD_TYPE=raw;  (cd "$W/rd" && cpio -id --quiet < "$W/b/ramdisk") ;;
    *) echo "ERROR: Unsupported ramdisk format: $RD_FMT" >&2; exit 1 ;;
esac
if [ -f "$W/rd/init.real" ]; then
    rm -f "$W/rd/init" "$W/rd/kernelsu.ko" "$W/rd/ksu_config"
    mv "$W/rd/init.real" "$W/rd/init"
fi

MD="$W/rd/lib/modules/$REL"
mkdir -p "$MD"
cp "$MOD_STAGE"/*.ko "$MD/"
depmod -b "$W/rd" "$REL" 2>/dev/null || true

# Build deterministic modules.load (ufs-qcom first, skip debug/unused modules)
{
    echo "ufs-qcom.ko"
    find "$MD" -maxdepth 1 -name '*.ko' -printf '%f\n' | sort | \
        grep -vxE 'ufs-qcom\.ko|testguard\.ko|logcap\.ko|bootlog\.ko|tz_log_dlkm\.ko|qcom_lpm\.ko|coresight.*\.ko|qcom_wdt_core\.ko|qcom_soc_wdt\.ko' || true
} | awk '!seen[$0]++' > "$MD/modules.load"

case "$RD_TYPE" in
    gzip) (cd "$W/rd" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | gzip -n -9 > "$W/ramdisk.packed" ;;
    lz4)  (cd "$W/rd" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | lz4 -l -12 --favor-decSpeed -q > "$W/ramdisk.packed" ;;
    zstd) (cd "$W/rd" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | zstd -q -19 > "$W/ramdisk.packed" ;;
    raw)  (cd "$W/rd" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) > "$W/ramdisk.packed" ;;
esac

BARGS="$($UNPACK --boot_img "$BOOT" --out "$W/b" --format=mkbootimg)"
eval "set -- $BARGS"
bargs=()
while [ $# -gt 0 ]; do
    case "$1" in
        --kernel) bargs+=("$1" "$O/arch/arm64/boot/Image"); shift 2 ;;
        --ramdisk) bargs+=("$1" "$W/ramdisk.packed"); shift 2 ;;
        --cmdline|--output|-o) shift 2 ;;
        *) bargs+=("$1"); shift ;;
    esac
done
$MKBOOT "${bargs[@]}" --cmdline "$BOOTARGS" --output "$W/boot-lisa618.img"

# 3. vendor_boot-lisa618.img (replace dtb with 6.18 yupik.dtb)
VARGS="$($UNPACK --boot_img "$VBOOT" --out "$W/vb" --format=mkbootimg)"
eval "set -- $VARGS"
vargs=()
while [ $# -gt 0 ]; do
    case "$1" in
        --dtb) vargs+=("$1" "$ODT/yupik.dtb"); shift 2 ;;
        --vendor_cmdline) vargs+=("$1" "$BOOTARGS"); shift 2 ;;
        --output|-o) shift 2 ;;
        *) vargs+=("$1"); shift ;;
    esac
done
$MKBOOT "${vargs[@]}" --vendor_boot "$W/vendor_boot-lisa618.img"

ls -lh "$W/boot-lisa618.img" "$W/vendor_boot-lisa618.img" "$W/dtbo-lisa618.img"
