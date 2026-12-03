################################################################################
#
# esp32-dt
#
################################################################################

ESP32_DT_VERSION = 1.0
ESP32_DT_SITE = $(BR2_EXTERNAL_ESP32_S31_PATH)/package/esp32-dt/src
ESP32_DT_SITE_METHOD = local
ESP32_DT_LICENSE = GPL-2.0-only
ESP32_DT_DEPENDENCIES = linux

# Link the kernel source tree's portable libfdt sources directly rather than
# building the Buildroot dtc package.
ESP32_DT_LIBFDT = $(LINUX_DIR)/scripts/dtc/libfdt

define ESP32_DT_BUILD_CMDS
	$(INSTALL) -m 0644 $(LINUX_DIR)/include/uapi/linux/esp32s31-overlay.h $(@D)/esp32s31-overlay.h
	$(TARGET_CC) $(TARGET_CFLAGS) $(TARGET_LDFLAGS) -I$(ESP32_DT_LIBFDT) \
		$(@D)/esp32-dt.c $(ESP32_DT_LIBFDT)/*.c -o $(@D)/esp32-dt
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra $(TARGET_LDFLAGS) -I$(ESP32_DT_LIBFDT) \
		$(@D)/esp32-overlay.c $(ESP32_DT_LIBFDT)/*.c -o $(@D)/esp32-overlay
endef

define ESP32_DT_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/esp32-dt $(TARGET_DIR)/usr/sbin/esp32-dt
	$(INSTALL) -D -m 0755 $(@D)/esp32-overlay $(TARGET_DIR)/usr/sbin/esp32-overlay
	$(if $(filter espressif/esp32p4%,$(call qstrip,$(BR2_LINUX_KERNEL_INTREE_DTS_NAME))),\
		$(if $(wildcard $(LINUX_DIR)/arch/riscv/boot/dts/espressif/esp32p4-overlay-*.dtbo),\
			$(INSTALL) -d -m 0755 $(TARGET_DIR)/usr/lib/esp32-overlays && \
			$(INSTALL) -m 0644 $(wildcard $(LINUX_DIR)/arch/riscv/boot/dts/espressif/esp32p4-overlay-*.dtbo) \
				$(TARGET_DIR)/usr/lib/esp32-overlays/))
endef

$(eval $(generic-package))
