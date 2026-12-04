#!/bin/sh
set -eu

images="$1"
board_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
shift

case "${1:-}" in
	"") dtb_suffix=; rootfs=rootfs.squashfs ;;
	--native-mmu) dtb_suffix=-mmu; rootfs=rootfs-p4.cramfs ;;
	*) echo "Unknown P4 image variant: $1" >&2; exit 2 ;;
esac

case "${ESP32_FLASH_MIB:-16}" in
    16) variant= ;;
    32) variant=-32m ;;
    *) echo "Unsupported ESP32 NOR capacity" >&2; exit 2 ;;
esac
export PATH="$HOST_DIR/bin:$PATH"

for board in generic waveshare-wifi6-dev-kit; do
	out="$images/fit-200/$board$variant"
	python3 "$board_dir/pack-fit.py" "$@" --mkimage "$HOST_DIR/bin/mkimage" \
		--rootfs "$images/$rootfs" \
		"$images/spl-p4-200.bin" "$images/uboot-p4.bin" \
		"$images/xipImage" "$images/esp32p4-$board$dtb_suffix.dtb" "$out"
	mv "$out/p4_full_flash.bin" "$images/p4-${board}${variant}_full_flash.bin"
done
