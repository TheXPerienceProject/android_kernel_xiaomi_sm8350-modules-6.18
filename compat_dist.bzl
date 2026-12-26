# SPDX-License-Identifier: GPL-2.0
# Minimal compatibility shim for CLO 6.18 module .bzl files that still call
# copy_to_dist_dir(). Top-level dist packaging is handled by sm8350-build.

def copy_to_dist_dir(name, data = [], **kwargs):
    native.filegroup(
        name = name,
        srcs = data,
        visibility = ["//visibility:public"],
    )
