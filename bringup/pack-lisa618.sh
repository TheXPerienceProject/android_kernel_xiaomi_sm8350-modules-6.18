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
if [ "${SLIM_BOOT:-1}" = "1" ]; then
    for f in "$MOD_STAGE"/*.ko; do
        bn="$(basename "$f")"
        case "$bn" in
            wlan.ko|ipam.ko|ipanetm.ko|gsim.ko|kheaders.ko|camera.ko|msm-vidc.ko|cfg80211.ko|mac80211.ko|bluetooth.ko|rfcomm.ko|hidp.ko|tipc*.ko|thunderbolt.ko|coresight*.ko|can*.ko|*6lowpan*|*ieee802154*|*mac802154*|9p*.ko|l2tp*.ko|*-test.ko|snd-soc-tfa98xx.ko|platform_dlkm.ko|q6_dlkm.ko|bolero_cdc_dlkm.ko|wcd938x_dlkm.ko|wsa883x_dlkm.ko|machine_dlkm.ko|apr_dlkm.ko|adsp_loader_dlkm.ko|audio_prm_dlkm.ko|hdmi_dlkm.ko|mbhc_dlkm.ko|native_dlkm.ko|pinctrl_lpi_dlkm.ko|pinctrl_wcd_dlkm.ko|rx_macro_dlkm.ko|tx_macro_dlkm.ko|va_macro_dlkm.ko|wsa_macro_dlkm.ko|stub_dlkm.ko|swr_*|q6_notifier_dlkm.ko|q6_pdr_dlkm.ko|msm_ext_display.ko|nxp-nci.ko|metis.ko|migt.ko|millet.ko|low_lat_mem.ko)
                continue ;;
        esac
        cp "$f" "$MD/"
    done
else
    cp "$MOD_STAGE"/*.ko "$MD/"
fi
depmod -b "$W/rd" "$REL" 2>/dev/null || true

# Build deterministic modules.load (ufs-qcom first, then in-tree modules.order, then remaining .ko)
{
    echo "ufs-qcom.ko"
    if [ -f "$O/modules.order" ]; then
        sed 's|.*/||' "$O/modules.order"
    fi
    find "$MD" -maxdepth 1 -name '*.ko' -printf '%f\n' | sort
} | grep -vxE 'testguard\.ko|logcap\.ko|bootlog\.ko|tz_log_dlkm\.ko|qcom_lpm\.ko|coresight.*\.ko|qcom_wdt_core\.ko|qcom_soc_wdt\.ko' | \
    awk '!seen[$0]++' | while read -r m; do [ -f "$MD/$m" ] && echo "$m"; done > "$MD/modules.load"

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
        --vendor_cmdline) vargs+=("$1" "$2 $BOOTARGS"); shift 2 ;;
        --output|-o) shift 2 ;;
        *) vargs+=("$1"); shift ;;
    esac
done
$MKBOOT "${vargs[@]}" --vendor_boot "$W/vendor_boot-lisa618.img"

ls -lh "$W/boot-lisa618.img" "$W/vendor_boot-lisa618.img" "$W/dtbo-lisa618.img"
