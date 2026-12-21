#!/bin/bash
# Pack boot-lisa618.img, vendor_boot-lisa618.img, and dtbo-lisa618.img for lisa (SM7325)
# Usage: pack-lisa618.sh <slot boot.img> <slot vendor_boot.img>
set -euo pipefail

BOOT="${1:?Usage: $0 <boot.img> <vendor_boot.img>}"
VBOOT="${2:?Usage: $0 <boot.img> <vendor_boot.img>}"

R="${R:-/run/media/klozz/CrucialMX500/YupikKernel6.18}"
XPE="${XPE:-/run/media/klozz/CrucialMX500/xpe-21.0}"
O="$R/out"
ODT="$R/out-dt"
W="$R/pack-lisa"
MOD_STAGE="$R/out-lisa/modules"

UNPACK="python3 $XPE/system/tools/mkbootimg/unpack_bootimg.py"
MKBOOT="python3 $XPE/system/tools/mkbootimg/mkbootimg.py"
MKDTBO="python3 $XPE/system/libufdt/utils/src/mkdtboimg.py"

REL="$(cat "$O/include/config/kernel.release")"
BOOTARGS="${BOOTARGS:-panic=5 printk.devkmsg=on deferred_probe_timeout=-1 androidboot.selinux=permissive audit=0 clk_ignore_unused pd_ignore_unused firmware_class.path=/vendor/firmware}"
export WITH_BOOTLOG="${WITH_BOOTLOG:-1}"
WITH_TMPFS_DATA="${WITH_TMPFS_DATA:-0}"

if [ ! -d "$MOD_STAGE" ] || [ -z "$(ls -A "$MOD_STAGE"/*.ko 2>/dev/null)" ]; then
    echo "ERROR: $MOD_STAGE has no .ko modules. Stage modules first." >&2
    exit 1
fi

unpack_rd() {
    local img="$1" out="$2" fmt
    fmt="$(file -b "$img")"
    case "$fmt" in
        *gzip*) (cd "$out" && gzip -dc "$img" | cpio -id --quiet); echo gzip ;;
        *LZ4*)  (cd "$out" && lz4 -dc "$img" | cpio -id --quiet); echo lz4 ;;
        *Zstandard*) (cd "$out" && zstd -dc "$img" | cpio -id --quiet); echo zstd ;;
        *cpio*) (cd "$out" && cpio -id --quiet < "$img"); echo raw ;;
        *) echo "ERROR: Unsupported ramdisk format: $fmt" >&2; return 1 ;;
    esac
}

pack_rd() {
    local dir="$1" type="$2" out="$3"
    case "$type" in
        gzip) (cd "$dir" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | gzip -n -9 > "$out" ;;
        lz4)  (cd "$dir" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | lz4 -l -12 --favor-decSpeed -q > "$out" ;;
        zstd) (cd "$dir" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) | zstd -q -19 > "$out" ;;
        raw)  (cd "$dir" && find . | LC_ALL=C sort | cpio -o -H newc -R 0:0 --quiet) > "$out" ;;
    esac
}

rm -rf "$W"
mkdir -p "$W/rd" "$W/vrd" "$W/b" "$W/vb"

# 1. dtbo-lisa618.img
$MKDTBO create "$W/dtbo-lisa618.img" --page_size=4096 "$ODT/lisa-overlay.dtbo"

# 2. boot-lisa618.img (6.18 Image + 6.18 modules in /lib/modules/<release>)
$UNPACK --boot_img "$BOOT" --out "$W/b" >/dev/null
RD_TYPE="$(unpack_rd "$W/b/ramdisk" "$W/rd")"

if [ -f "$W/rd/init.real" ]; then
    rm -f "$W/rd/init" "$W/rd/kernelsu.ko" "$W/rd/ksu_config"
    mv "$W/rd/init.real" "$W/rd/init"
fi

MD="$W/rd/lib/modules/$REL"
mkdir -p "$MD"
cp "$MOD_STAGE"/*.ko "$MD/"
depmod -b "$W/rd" "$REL" 2>/dev/null || true

python3 - "$MD" "${SLIM_BOOT:-1}" <<'PY'
import os, sys

md = sys.argv[1]
slim = sys.argv[2] == "1"

# Verified first-stage + essential Android/lisa modules in topological order
seeds = ([ "bootlog.ko" ] if os.environ.get("WITH_BOOTLOG", "1") == "1" else []) + [
    "nvmem_qfprom.ko",
    "qfprom-sys.ko",
    "qcom-cpufreq-hw.ko",
    "qrtr.ko",
    "qrtr-smd.ko",
    "smp2p.ko",
    "smp2p_sleepstate.ko",
    "qcom_lpm.ko",
    "qcom_cpucp.ko",
    "qcom-pdc.ko",
    "qcom-ipcc.ko",
    "qcom_hwspinlock.ko",
    "qcom_aoss.ko",
    "msm_qmp.ko",
    "qnoc-yupik.ko",
    "qnoc-qos.ko",
    "pinctrl-yupik.ko",
    "pinctrl-spmi-gpio.ko",
    "pinctrl-spmi-mpp.ko",
    "gcc-sc7280.ko",
    "gpucc-sc7280.ko",
    "dispcc-sc7280.ko",
    "camcc-sc7280.ko",
    "videocc-sc7280.ko",
    "clk-qcom.ko",
    "clk-rpmh.ko",
    "qcom_rpmh.ko",
    "rpmh-regulator.ko",
    "refgen.ko",
    "spmi-pmic-arb.ko",
    "qcom-spmi-pmic.ko",
    "qcom-pon.ko",
    "rtc-pm8xxx.ko",
    "qcom-spmi-adc5.ko",
    "qcom-spmi-adc-tm5.ko",
    "qcom-spmi-temp-alarm.ko",
    "qcom_tsens.ko",
    "llcc-qcom.ko",
    "qcom-reboot-reason.ko",
    "icc-rpmh.ko",
    "icc-bcm-voter.ko",
    "arm_smmu.ko",
    "msm_dma_iommu_mapping.ko",
    "qcom_iommu_util.ko",
    "ufs-qcom.ko",
    "phy-qcom-ufs-qmp-v4-yupik.ko",
    "eud.ko",
    "dwc3-msm.ko",
    "phy-msm-ssusb-qmp.ko",
    "phy-msm-snps-hs.ko",
    "qcom-phy-lib.ko",
    "phy-generic.ko",
    "extcon-usb-gpio.ko",
    "usbrole.ko",
    "qcom_glink_smem.ko",
    "qti_pmic_glink.ko",
    "altmode-glink.ko",
    "qcom_q6v5_pas.ko",
    "qcom_pd_mapper.ko",
    "pmic-pon-log.ko",
    "nvmem_qcom-spmi-sdam.ko",
    "subsys_compat.ko",
    "qcom_dma_heaps.ko",
    "heap_mem_ext_v01.ko",
    "ashmem_compat.ko",
    "ioncompat.ko",
    "frpc-adsprpc.ko",
    "msm_drm.ko",
    "msm_kgsl.ko",
    "goodix_berlin_core.ko",
    "goodix_berlin_spi.ko",
    "xiaomi_touch.ko",
    "fpc1020_tee.ko",
    "aw8624-haptic.ko",
    "mi_thermal.ko",
    "mi_disp.ko",
    "ir-spi.ko",
    "btpower.ko",
    "slim-qcom-ngd-ctrl.ko",
    "bt_fm_slim.ko",
    "qseecom_dlkm.ko",
    "smcinvoke_dlkm.ko",
    "sched-cass.ko",
    "sched-wlt.ko",
    "q6_pdr_dlkm.ko",
    "q6_notifier_dlkm.ko",
    "snd_event_dlkm.ko",
    "apr_dlkm.ko",
    "adsp_loader_dlkm.ko",
    "q6_dlkm.ko",
    "platform_dlkm.ko",
    "native_dlkm.ko",
    "stub_dlkm.ko",
    "bolero_cdc_dlkm.ko",
    "pinctrl_lpi_dlkm.ko",
    "wsa_macro_dlkm.ko",
    "va_macro_dlkm.ko",
    "rx_macro_dlkm.ko",
    "tx_macro_dlkm.ko",
    "swr_dlkm.ko",
    "swr_ctrl_dlkm.ko",
    "wcd_core_dlkm.ko",
    "mbhc_dlkm.ko",
    "wcd9xxx_dlkm.ko",
    "pinctrl_wcd_dlkm.ko",
    "wcd937x_dlkm.ko",
    "wcd937x_slave_dlkm.ko",
    "wcd938x_dlkm.ko",
    "wcd938x_slave_dlkm.ko",
    "msm_gpi.ko",
    "i2c-msm-geni.ko",
    "i2c-dev.ko",
    "spi-msm-geni.ko",
    "focaltech_touch.ko",
    "qti-battery-charger.ko",
    "charger-ulog-glink.ko",
    "qti-glink-adc.ko",
    "ucsi_qti_glink.ko",
    "qti_battery_debug.ko",
    "governor_msm_adreno_tz.ko",
    "governor_gpubw_mon.ko",
    "cnss_nl.ko",
    "cnss_prealloc.ko",
    "cnss_utils.ko",
    "wlan_firmware_service.ko",
    "icnss2.ko",
    "wlan.ko",
    "btpower.ko",
    "btqca.ko",
    "msm_geni_serial.ko",
    "hci_uart.ko",
    "msm-vidc.ko",
    "mem_buf.ko",
    "zsmalloc.ko",
    "zram.ko",
    "bwmon.ko",
    "memlat.ko",
    "msm_lmh_dcvs.ko",
    "bcl_pmic5.ko",
    "bcl_soc.ko",
    "qti_cpufreq_cdev.ko",
    "qti_devfreq_cdev.ko",
    "qti_qmi_cdev.ko",
    "qti_qmi_sensor.ko",
    "thermal_config.ko",
    "thermal_pause.ko",
    "qti_thermal_vendor_hooks.ko",
    "pm8941-pwrkey.ko",
    "qce50_dlkm.ko",
    "qcedev-mod_dlkm.ko",
    "qcrypto-msm_dlkm.ko",
    "qrng_dlkm.ko",
    "smmu_proxy_dlkm.ko",
    "nfc.ko",
    "nxp-nci.ko",
    "xiaomi_fp.ko",
    "qcom-pm8008.ko",
    "qcom-pm8008-regulator.ko",
    "leds-qti-flash.ko",
    "leds-qcom-flash.ko",
    "camera.ko",
    "bam_dma.ko",
    "sps_drv.ko",
    "glink_pkt.ko",
    "msm_sharedmem.ko",
    "msm_memshare.ko",
    "tipc.ko",
    "gsim.ko",
    "rmnet_core.ko",
    "rmnet_ctl.ko",
    "rmnet_mem.ko",
    "ipam.ko",
    "ipanetm.ko",
    "usb_f_gsi.ko",
    "usb_f_qdss.ko",
    "snd-soc-tfa98xx.ko",
    "machine_dlkm.ko",
]

skip = {
    "testguard.ko", "logcap.ko",
    "tz_log_dlkm.ko", "qcom_wdt_core.ko", "qcom_soc_wdt.ko",
}
if os.environ.get("WITH_BOOTLOG", "1") != "1":
    skip.add("bootlog.ko")

deps = {}
for line in open(os.path.join(md, "modules.dep")):
    k, _, v = line.partition(":")
    b = os.path.basename(k)
    deps[b] = [os.path.basename(x) for x in v.split() if x.strip()]

order = []
seen = set()
def visit(m):
    if m in seen or m in skip or not os.path.exists(os.path.join(md, m)):
        return
    seen.add(m)
    for d in deps.get(m, []):
        visit(d)
    order.append(m)

for s in seeds:
    visit(s)

if not slim:
    for f in sorted(os.listdir(md)):
        if f.endswith(".ko") and not f.startswith("coresight") and not f.endswith("-test.ko"):
            visit(f)
else:
    keep = set(order)
    for f in os.listdir(md):
        if f.endswith(".ko") and f not in keep:
            os.remove(os.path.join(md, f))

with open(os.path.join(md, "modules.load"), "w") as fp:
    for m in order:
        fp.write(m + "\n")

print(f"modules.load: {len(order)} modules")
PY

depmod -b "$W/rd" "$REL" 2>/dev/null || true

if [ "$WITH_TMPFS_DATA" = "1" ]; then
    [ -f "$R/out-lisa/logsaver618" ] || { echo "ERROR: missing $R/out-lisa/logsaver618" >&2; exit 1; }
    [ -f "$R/out-lisa/fstab-tmpfs.img" ] || { echo "ERROR: missing $R/out-lisa/fstab-tmpfs.img" >&2; exit 1; }
    mv "$W/rd/init" "$W/rd/init.android"
    cp "$R/out-lisa/logsaver618" "$W/rd/init"
    chmod 755 "$W/rd/init"
    cp "$R/out-lisa/fstab-tmpfs.img" "$W/rd/fstab.img"
    if [ -f "${ADB_PUB:-$HOME/.android/adbkey.pub}" ]; then
        cp "${ADB_PUB:-$HOME/.android/adbkey.pub}" "$W/rd/adb_keys"
        chmod 644 "$W/rd/adb_keys"
        echo "adb_keys: installed from ${ADB_PUB:-$HOME/.android/adbkey.pub}"
    fi
    echo "logsaver618: enabled (/data on tmpfs, /metadata & /persist ro)"
fi

pack_rd "$W/rd" "$RD_TYPE" "$W/ramdisk.packed"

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
$MKBOOT "${bargs[@]}" --cmdline "" --output "$W/boot-lisa618.img"

# 3. vendor_boot-lisa618.img (replace dtb with 6.18 yupik.dtb, strip stale 5.4 modules)
VARGS="$($UNPACK --boot_img "$VBOOT" --out "$W/vb" --format=mkbootimg)"
VRD_IMG=""
if [ -f "$W/vb/vendor_ramdisk" ]; then
    VRD_TYPE="$(unpack_rd "$W/vb/vendor_ramdisk" "$W/vrd")"
    rm -rf "$W/vrd/lib/modules"
    pack_rd "$W/vrd" "$VRD_TYPE" "$W/vendor_ramdisk.packed"
    VRD_IMG="$W/vendor_ramdisk.packed"
fi
eval "set -- $VARGS"
vargs=()
while [ $# -gt 0 ]; do
    case "$1" in
        --dtb) vargs+=("$1" "$ODT/yupik.dtb"); shift 2 ;;
        --vendor_ramdisk) [ -n "$VRD_IMG" ] && vargs+=("$1" "$VRD_IMG") || vargs+=("$1" "$2"); shift 2 ;;
        --vendor_cmdline)
            VCMD="$(python3 -c 'import sys; drop=("video=","msm_rtb.","service_locator.","iptable_raw.","ip6table_raw."); seen=set(); out=[]
for t in sys.argv[1].split():
    if not t.startswith(drop) and t not in seen:
        seen.add(t); out.append(t)
print(" ".join(out))' "$2")"
            vargs+=("$1" "$VCMD $BOOTARGS"); shift 2 ;;
        --output|-o) shift 2 ;;
        *) vargs+=("$1"); shift ;;
    esac
done
$MKBOOT "${vargs[@]}" --vendor_boot "$W/vendor_boot-lisa618.img"

ls -lh "$W/boot-lisa618.img" "$W/vendor_boot-lisa618.img" "$W/dtbo-lisa618.img"
