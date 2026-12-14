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

# Keep packaged DT overlays in sync with the rebuilt S31 kernel images.
if [ -n "${BINARIES_DIR:-}" ] && [ -d "${target_dir}/usr/lib/esp32-overlays" ]; then
	rm -f "${target_dir}/usr/lib/esp32-overlays"/*.dtbo
	for dtbo in "${BINARIES_DIR}"/esp32s31-overlay-*.dtbo; do
		[ -f "$dtbo" ] || continue
		name="${dtbo##*/esp32s31-overlay-}"
		install -D -m 0644 "$dtbo" "${target_dir}/usr/lib/esp32-overlays/${name}"
	done
fi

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

# Trim non-essential CPython stdlib modules/extensions to keep XZ rootfs compact.
"${script_dir}/../esp32-common/prune-python3.sh" "$target_dir"

# Drop unused libgpiod C++ bindings and libstdc++ if nothing else links to it.
rm -f "${target_dir}"/usr/lib/libgpiodcxx.so*
need_libstdcpp=0
for f in $(find "${target_dir}" -type f \( -name "*.so*" -o -perm /111 \)); do
	case "$f" in
		*/libstdc++.so*) continue ;;
	esac
	if readelf -d "$f" 2>/dev/null | grep -q '(NEEDED).*libstdc++.so'; then
		need_libstdcpp=1
		break
	fi
done
if [ "$need_libstdcpp" -eq 0 ]; then
	rm -f "${target_dir}"/lib/libstdc++.so* "${target_dir}"/usr/lib/libstdc++.so*
fi

# Keep S31 ZSTD SquashFS comfortably inside its 6.625 MiB slot: drop unused
# kernel module metadata, Perl-only i2c-tools helpers, desktop ALSA card
# configs, unused libnl sub-libraries, and secondary CAN utilities while
# keeping all core GPIO/I2C/CAN/DTC/ALSA/wireless tools and Python 3.14.
rm -rf \
	"${target_dir}/usr/share/alsa/cards" \
	"${target_dir}/usr/bin/decode-dimms" \
	"${target_dir}/usr/bin/decode-vaio" \
	"${target_dir}/usr/bin/decode-edid" \
	"${target_dir}"/usr/bin/j1939* \
	"${target_dir}/usr/bin/testj1939" \
	"${target_dir}"/usr/bin/isotp* \
	"${target_dir}"/usr/bin/slcan* \
	"${target_dir}"/usr/bin/isobusfs-* \
	"${target_dir}/usr/bin/asc2log" \
	"${target_dir}/usr/bin/log2asc" \
	"${target_dir}/usr/bin/log2long" \
	"${target_dir}/usr/bin/bcmserver" \
	"${target_dir}/usr/bin/can-calc-bit-timing" \
	"${target_dir}/usr/bin/canlogserver" \
	"${target_dir}/usr/bin/canplayer" \
	"${target_dir}/usr/bin/mcp251xfd-dump" \
	"${target_dir}"/usr/lib/libnl-nf-3.so* \
	"${target_dir}"/usr/lib/libnl-xfrm-3.so* \
	"${target_dir}"/usr/lib/libnl-idiag-3.so* \
	"${target_dir}"/usr/lib/libnl-cli-3.so* \
	"${target_dir}"/usr/lib/python3.*/tomllib \
	"${target_dir}"/usr/lib/python3.*/inspect.pyc \
	"${target_dir}"/usr/lib/python3.*/typing.pyc \
	"${target_dir}"/usr/lib/python3.*/configparser.pyc \
	"${target_dir}"/usr/lib/python3.*/ipaddress.pyc \
	"${target_dir}"/usr/lib/python3.*/http/cookiejar.pyc \
	"${target_dir}"/usr/lib/python3.*/http/server.pyc \
	"${target_dir}"/usr/lib/python3.*/urllib/robotparser.pyc

# Additional S31 gzip-fit trims: drop optional Unicode table, BTstack demo apps,
# pip packaging metadata, extra logging handlers, legacy encodings, and trim
# terminfo + zoneinfo to common profiles/zones; symlink arecord -> aplay.
rm -rf \
	"${target_dir}"/usr/lib/python3.*/lib-dynload/unicodedata*.so \
	"${target_dir}/usr/bin/a2dp_sink_demo" \
	"${target_dir}/usr/bin/hfp_hf_demo" \
	"${target_dir}/usr/bin/gatt_counter" \
	"${target_dir}"/usr/lib/python3.*/importlib/metadata \
	"${target_dir}"/usr/lib/python3.*/importlib/resources \
	"${target_dir}"/usr/lib/python3.*/logging/config.pyc \
	"${target_dir}"/usr/lib/python3.*/logging/handlers.pyc

if [ -d "${target_dir}/usr/lib/python3.14/encodings" ]; then
	find "${target_dir}/usr/lib/python3.14/encodings" -type f \
		! -name '__init__.pyc' ! -name 'aliases.pyc' ! -name 'ascii.pyc' \
		! -name 'utf_8*.pyc' ! -name 'utf_16*.pyc' ! -name 'utf_32*.pyc' \
		! -name 'latin_1.pyc' ! -name 'raw_unicode_escape.pyc' \
		! -name 'unicode_escape.pyc' ! -name 'idna.pyc' ! -name 'punycode.pyc' \
		! -name 'charmap.pyc' ! -name 'hex_codec.pyc' ! -name 'base64_codec.pyc' \
		! -name 'cp437.pyc' ! -name 'cp1252.pyc' -delete
fi

if [ -d "${target_dir}/usr/share/terminfo" ]; then
	find "${target_dir}/usr/share/terminfo" -type f \
		! -name 'vt100' ! -name 'vt102' ! -name 'linux' \
		! -name 'xterm' ! -name 'xterm-256color' ! -name 'ansi' \
		! -name 'dumb' ! -name 'screen' -delete
fi

if [ -d "${target_dir}/usr/share/zoneinfo" ]; then
	tz_keep="$(mktemp -d)"
	for z in UTC GMT Etc/UTC Etc/GMT \
	         America/Los_Angeles America/Denver America/Chicago America/New_York \
	         Europe/London Europe/Berlin Europe/Paris \
	         Asia/Shanghai Asia/Tokyo Asia/Singapore \
	         Australia/Sydney; do
		if [ -e "${target_dir}/usr/share/zoneinfo/$z" ]; then
			mkdir -p "${tz_keep}/$(dirname "$z")"
			cp -L "${target_dir}/usr/share/zoneinfo/$z" "${tz_keep}/$z"
		fi
	done
	rm -rf "${target_dir}/usr/share/zoneinfo"
	mv "${tz_keep}" "${target_dir}/usr/share/zoneinfo"
fi

if [ -f "${target_dir}/usr/bin/aplay" ] && [ -f "${target_dir}/usr/bin/arecord" ] && [ ! -L "${target_dir}/usr/bin/arecord" ]; then
	ln -sf aplay "${target_dir}/usr/bin/arecord"
fi
