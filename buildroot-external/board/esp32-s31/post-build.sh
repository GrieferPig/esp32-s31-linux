#!/bin/sh
# Generate configuration-menu capabilities from the built kernel.
set -eu
target_dir="$1"

script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
: "${S31_KERNEL_CONFIG:?Set S31_KERNEL_CONFIG to the build kernel configuration}"
: "${HOST_DIR:?Buildroot must provide HOST_DIR for board assets}"
"${HOST_DIR}/bin/python3" "${script_dir}/scripts/build_esp32_config_assets.py" \
	--target-dir "$target_dir" \
	--kernel-config "$S31_KERNEL_CONFIG"

usb_getty='ttyGS0::respawn:/sbin/getty -L ttyGS0 115200 vt100'
if [ -f "$target_dir/etc/inittab" ] && ! grep -qxF "$usb_getty" "$target_dir/etc/inittab"; then
	printf '%s\n' "$usb_getty" >> "$target_dir/etc/inittab"
fi

if grep -Eq '^CONFIG_FB_ESP32S31_(I80|RGB)=y$' "$S31_KERNEL_CONFIG"; then
	lcd_getty='tty1::respawn:/sbin/getty 38400 tty1 linux'
	if ! grep -qxF "$lcd_getty" "$target_dir/etc/inittab"; then
		printf '%s\n' "$lcd_getty" >> "$target_dir/etc/inittab"
	fi
fi
