# SPDX-License-Identifier: BSD-2-Clause
P4_FIRMWARE_SITE = file://$(BR2_EXTERNAL_ESP32_S31_PATH)/../firmware-inputs
P4_FIRMWARE_SITE_METHOD = file
ifeq ($(BR2_TOOLCHAIN_EXTERNAL_P4),y)
P4_FIRMWARE_SOURCE = p4-firmware-inputs-mmu.tar
P4_FIRMWARE_VERSION = shared-layout-766f87c3562e
else
P4_FIRMWARE_SOURCE = p4-firmware-inputs.tar
P4_FIRMWARE_VERSION = universal-16bd201abaf2
endif
P4_FIRMWARE_STRIP_COMPONENTS = 0
P4_FIRMWARE_LICENSE = GPL-2.0+
P4_FIRMWARE_DEPENDENCIES = host-dtc
P4_FIRMWARE_INSTALL_TARGET = NO
P4_FIRMWARE_INSTALL_IMAGES = YES

define P4_FIRMWARE_INSTALL_IMAGES_CMDS
	$(INSTALL) -m 0644 $(@D)/spl-p4-200.bin $(BINARIES_DIR)/spl-p4-200.bin
	$(INSTALL) -m 0644 $(@D)/uboot-p4.bin $(BINARIES_DIR)/uboot-p4.bin
endef

$(eval $(generic-package))
