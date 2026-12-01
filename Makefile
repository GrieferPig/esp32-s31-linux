# Buildroot owns the kernel, root filesystem and final board image.
.DEFAULT_GOAL := image
ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
TARGET ?= esp32s31
OUT_ROOT ?= $(ROOT)/out-buildroot-$(TARGET)
OUTPUT := $(abspath $(OUT_ROOT))
BR2_DL_DIR ?= $(ROOT)/cache/downloads/buildroot
JOBS ?= $(shell nproc)
BUILDROOT_SOURCE := $(ROOT)/buildroot

ifeq ($(TARGET),esp32s31)
DEFCONFIG := esp32s31_defconfig
else ifeq ($(TARGET),esp32p4)
DEFCONFIG := esp32p4_defconfig
else
$(error Unknown TARGET "$(TARGET)"; use esp32s31 or esp32p4)
endif

BUILDROOT = $(MAKE) -C "$(BUILDROOT_SOURCE)" O="$(OUTPUT)" \
	BR2_EXTERNAL="$(ROOT)/buildroot-external" BR2_DL_DIR="$(BR2_DL_DIR)" BR2_JLEVEL="$(JOBS)"

.PHONY: config image build linux rootfs help
CONFIG_INPUT := $(ROOT)/buildroot-external/configs/$(DEFCONFIG)
CONFIG_TARGET := $(DEFCONFIG)

config: $(CONFIG_INPUT)
	$(BUILDROOT) $(CONFIG_TARGET)

$(OUTPUT)/.config: $(CONFIG_INPUT)
	$(BUILDROOT) $(CONFIG_TARGET)

image build: rootfs

rootfs: $(OUTPUT)/.config
	$(BUILDROOT)

linux: $(OUTPUT)/.config
	$(BUILDROOT) linux

help:
	@printf '%s\n' 'make image TARGET=esp32s31 or TARGET=esp32p4' \
		'make linux TARGET=... builds the kernel without assembling the image' \
		'Use OUT_ROOT=... to select an independent Buildroot output directory'
