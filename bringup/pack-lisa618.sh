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
BOOTARGS="${BOOTARGS:-panic=5 printk.devkmsg=on deferred_probe_timeout=-1 iommu.strict=1 androidboot.selinux=permissive}"
export WITH_BOOTLOG="${WITH_BOOTLOG:-1}"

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

python3 - "$MD" "${SLIM_BOOT:-1}" <<'PY'
import os, sys

md = sys.argv[1]
slim = sys.argv[2] == "1"

# Verified first-stage + essential Android/lisa modules in topological order
seeds = ([ "bootlog.ko" ] if os.environ.get("WITH_BOOTLOG", "1") == "1" else []) + [
    "nvmem_qfprom.ko",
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
    "spmi-pmic-arb.ko",
    "qcom-spmi-pmic.ko",
    "qcom-pon.ko",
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
    "bt_fm_slim.ko",
    "qseecom_dlkm.ko",
    "smcinvoke_dlkm.ko",
    "sched-cass.ko",
    "sched-wlt.ko",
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
