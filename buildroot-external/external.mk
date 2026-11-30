include $(sort $(wildcard $(BR2_EXTERNAL_ESP32_S31_PATH)/toolchain/*/*.mk))
include $(sort $(wildcard $(BR2_EXTERNAL_ESP32_S31_PATH)/package/*/*.mk))

ifeq ($(BR2_PACKAGE_P4_FIRMWARE),y)
# The P4 kernel uses the ESP compiler. Userspace uses Buildroot's NOMMU toolchain.
P4_CROSS_COMPILE ?= riscv32-esp-elf-
LINUX_MAKE_FLAGS += CROSS_COMPILE="$(P4_CROSS_COMPILE)"
# NOMMU userspace uses FLAT binaries. Kernel modules are still ELF.
LINUX_MAKE_FLAGS += INSTALL_MOD_STRIP=1
# Kbuild adds this include path for O= builds. Use the driver's existing
# kernel stdint shim when Buildroot builds inside the Linux source tree.
LINUX_MAKE_FLAGS += CFLAGS_esp32p4-dsi.o=-I$(LINUX_DIR)/drivers/video/fbdev
endif

# Generic uses the same S31 kernel and userspace as CoreBoard, with its own
# factory startup policy. Let Buildroot apply the usual fakeroot and timestamps.
ifneq ($(filter espressif/esp32s31-generic,$(call qstrip,$(BR2_LINUX_KERNEL_INTREE_DTS_NAME))),)
ROOTFS_S31_GENERIC_IMAGE_NAME = rootfs-generic.squashfs
ROOTFS_S31_GENERIC_DEPENDENCIES = host-squashfs

# BusyBox uses this list to load modular peripherals at boot. AXI and AHB
# GDMA are built in. DMA2D is the only module in the generic list.
define S31_GENERIC_MODULES
	echo espressif_dma2d > $(TARGET_DIR)/etc/modules-load.d/board-peripherals.conf
endef
ROOTFS_S31_GENERIC_PRE_GEN_HOOKS += S31_GENERIC_MODULES

define ROOTFS_S31_GENERIC_CMD
	$(HOST_DIR)/bin/mksquashfs $(TARGET_DIR) $@ $(ROOTFS_SQUASHFS_ARGS) -e \
		etc/init.d/S65ptp4l etc/init.d/S66phc2sys
endef

$(eval $(call inner-rootfs,s31-generic,S31_GENERIC))
TARGETS_ROOTFS += rootfs-s31-generic
endif
