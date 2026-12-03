# SPDX-License-Identifier: BSD-2-Clause
TOOLCHAIN_EXTERNAL_P4_VERSION = esp32p4-linux-gcc-15.2.0-1
TOOLCHAIN_EXTERNAL_P4_SITE = https://github.com/GrieferPig/crosstool-NG-s31/releases/download/$(TOOLCHAIN_EXTERNAL_P4_VERSION)
TOOLCHAIN_EXTERNAL_P4_SOURCE = riscv32-esp-p4-linux-musl.tar.xz
# This release contains bin/, lib/ and the sysroot directly at archive root.
TOOLCHAIN_EXTERNAL_P4_STRIP_COMPONENTS = 0

$(eval $(toolchain-external-package))
