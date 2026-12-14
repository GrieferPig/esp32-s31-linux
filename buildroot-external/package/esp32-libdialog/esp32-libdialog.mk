################################################################################
#
# esp32-libdialog
#
################################################################################

ESP32_LIBDIALOG_VERSION = 1.3-20251001
ESP32_LIBDIALOG_SOURCE = dialog-$(ESP32_LIBDIALOG_VERSION).tgz
ESP32_LIBDIALOG_SITE = https://invisible-mirror.net/archives/dialog
ESP32_LIBDIALOG_LICENSE = LGPL-2.1
ESP32_LIBDIALOG_LICENSE_FILES = COPYING

ESP32_LIBDIALOG_DEPENDENCIES = host-pkgconf ncurses $(TARGET_NLS_DEPENDENCIES)
ESP32_LIBDIALOG_CONF_OPTS = --with-ncurses --with-curses-dir=$(STAGING_DIR)/usr \
	--disable-rpath-hack \
	NCURSES_CONFIG=$(STAGING_DIR)/usr/bin/$(NCURSES_CONFIG_SCRIPTS)

ifneq ($(BR2_ENABLE_LOCALE),y)
ESP32_LIBDIALOG_DEPENDENCIES += libiconv
endif

# Install the configured headers and archive to the compiler sysroot. Do
# not ship the upstream dialog executable: the widgets run in esp32-config.
ESP32_LIBDIALOG_INSTALL_STAGING = YES
ESP32_LIBDIALOG_INSTALL_STAGING_OPTS = DESTDIR=$(STAGING_DIR) install-lib
ESP32_LIBDIALOG_INSTALL_TARGET = NO

$(eval $(autotools-package))
