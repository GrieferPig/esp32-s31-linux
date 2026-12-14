# SPDX-License-Identifier: GPL-2.0-only
# Build one binary without copying or launching any of the backend programs.
BUILD_DIR ?= build
KERNEL_DIR ?=
DT_SOURCE ?= ../esp32-dt/src
LIBFDT := $(KERNEL_DIR)/scripts/dtc/libfdt
OVERLAY_UAPI := $(KERNEL_DIR)/include/uapi/linux/esp32s31-overlay.h
FDT_SOURCES := $(wildcard $(LIBFDT)/*.c)

.PHONY: all
all: $(BUILD_DIR)/esp32-config

$(BUILD_DIR)/include/linux/esp32s31-overlay.h: $(OVERLAY_UAPI)
	install -D -m 0644 $< $@

$(BUILD_DIR)/esp32-dt.o: $(DT_SOURCE)/esp32-dt.c $(BUILD_DIR)/include/linux/esp32s31-overlay.h
	mkdir -p $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(LIBFDT) -I$(BUILD_DIR)/include/linux -DESP32_CONFIG_MULTICALL -c $< -o $@

$(BUILD_DIR)/esp32-overlay.o: $(DT_SOURCE)/esp32-overlay.c $(BUILD_DIR)/include/linux/esp32s31-overlay.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(LIBFDT) -I$(BUILD_DIR)/include/linux -DESP32_CONFIG_MULTICALL -c $< -o $@

$(BUILD_DIR)/esp32-config: src/esp32-config.c src/settings.c src/wifi.c src/usb.c src/ui.c src/settings.h $(BUILD_DIR)/esp32-dt.o $(BUILD_DIR)/esp32-overlay.o $(FDT_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I$(LIBFDT) -I$(BUILD_DIR)/include -I$(DT_SOURCE) $(LDFLAGS) $(filter-out %.h,$^) $(LDLIBS) -o $@
