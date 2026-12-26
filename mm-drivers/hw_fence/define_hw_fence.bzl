load("//build/kernel/kleaf:kernel.bzl", "ddk_module")
load("@rules_pkg//pkg:install.bzl", "pkg_install")
load("@rules_pkg//pkg:mappings.bzl", "pkg_files", "strip_prefix")
load("//vendor/xiaomi/sm8350-modules/mm-drivers:target_variants.bzl", "get_16k_tv", "get_all_variants", "targets", "target_16k")

def _define_module(target, variant):
    tv = "{}_{}".format(target, variant)

    deps = [
            "//vendor/xiaomi/sm8350-kernel:all_headers",
        ]
    kernel_build = "//vendor/xiaomi/sm8350-kernel:{}".format(tv)

    if target in ["pineapple", "alor-le"]:
        target_config = "defconfig"
    else:
        target_config = "{}_defconfig".format(target)

    ddk_module(
        name = "{}_msm_hw_fence".format(tv),
        srcs = [
            "src/hw_fence_drv_debug.c",
            "src/hw_fence_drv_ipc.c",
            "src/hw_fence_drv_priv.c",
            "src/hw_fence_drv_utils.c",
            "src/msm_hw_fence.c",
        ],
        out = "msm_hw_fence.ko",
        defconfig = target_config,
        kconfig = "Kconfig",
        conditional_srcs = {
            "CONFIG_DEBUG_FS": {
                True: ["src/hw_fence_ioctl.c"],
            },
            "CONFIG_QTI_HW_FENCE_USE_SYNX": {
                True: [
                    "src/msm_hw_fence_synx_translation.c",
                    "src/hw_fence_drv_interop.c",
                ],
            },
            "CONFIG_MSM_HAB": {
                True: ["src/hw_fence_drv_virtio.c"],
            },
        },
        deps = deps + [
            "//vendor/xiaomi/sm8350-modules/mm-drivers:mm_drivers_headers",
        ],
        kernel_build = kernel_build,
    )

    pkg_files(
        name = tv + "_dist_files",
        srcs = [":{}_msm_hw_fence".format(tv)],
        visibility = ["//visibility:private"],
        strip_prefix = strip_prefix.files_only(),
    )

    pkg_install(
        name = "{}_msm_hw_fence_dist".format(tv),
        srcs = [":{}_dist_files".format(tv)],
        destdir = "out/target/product/{}/dlkm/lib/modules".format(target),
    )

def matching_la_variant(t):
    for target in targets:
        if t.startswith(target):
            return target
    return None

def define_16k_aliases(t):
    target = "{}".format(matching_la_variant(t))
    native.alias(
        name = "{}_defconfig".format(t),
        actual = "{}_defconfig".format(target),
    )

def define_hw_fence():
    for target in target_16k:
        define_16k_aliases(target)
    for (t, v) in get_all_variants():
        if t == "parrot" or t == "malabar" or t == "bengal-le":
            continue
        _define_module(t, v)
