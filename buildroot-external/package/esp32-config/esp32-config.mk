################################################################################
#
# esp32-config
#
################################################################################

ESP32_CONFIG_VERSION = 1.0
ESP32_CONFIG_SITE = $(BR2_EXTERNAL_ESP32_S31_PATH)/package/esp32-config
ESP32_CONFIG_SITE_METHOD = local
ESP32_CONFIG_LICENSE = GPL-2.0-only
ESP32_CONFIG_DEPENDENCIES = linux esp32-libdialog ncurses host-pkgconf
ESP32_CONFIG_INSTALL_TARGET = YES

ESP32_CONFIG_CFLAGS = $(TARGET_CFLAGS) -std=gnu11 -Wno-missing-field-initializers
ESP32_CONFIG_LDFLAGS = $(TARGET_LDFLAGS)
ESP32_CONFIG_LIBS = -ldialog `$(PKG_CONFIG_HOST_BINARY) --static --libs ncurses` -lm
ifeq ($(BR2_ENABLE_LOCALE),)
ESP32_CONFIG_LIBS += -liconv
endif
ESP32_CONFIG_LIBS += $(TARGET_NLS_LIBS)

define ESP32_CONFIG_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) all \
		CC="$(TARGET_CC)" CFLAGS="$(ESP32_CONFIG_CFLAGS)" \
		LDFLAGS="$(ESP32_CONFIG_LDFLAGS)" \
		LDLIBS="$(ESP32_CONFIG_LIBS)" KERNEL_DIR="$(LINUX_DIR)" \
		DT_SOURCE="$(BR2_EXTERNAL_ESP32_S31_PATH)/package/esp32-dt/src"
endef

define ESP32_CONFIG_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/build/esp32-config $(TARGET_DIR)/usr/sbin/esp32-config
	ln -sf esp32-config $(TARGET_DIR)/usr/sbin/esp32-dt
	ln -sf esp32-config $(TARGET_DIR)/usr/sbin/esp32-overlay
	ln -sf esp32-config $(TARGET_DIR)/usr/sbin/s31-overlay
endef

$(eval $(generic-package))
