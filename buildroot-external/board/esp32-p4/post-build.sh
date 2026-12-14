#!/bin/sh

set -eu

target_dir="$1"
script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"

# Ensure interfaces.d exists so post-fakeroot links it into /persist.
mkdir -p "${target_dir}/etc/network/interfaces.d"

uart_getty='ttyS0::respawn:/sbin/getty -L ttyS0 115200 vt100'
if [ -f "${target_dir}/etc/inittab" ] && ! grep -qxF "$uart_getty" "${target_dir}/etc/inittab"; then
	printf '%s\n' "$uart_getty" >> "${target_dir}/etc/inittab"
fi

# The read-only root filesystem has no persistent seed file.
rm -f "${target_dir}/etc/init.d/S01seedrng"

# Keep packaged DT overlays in sync with the rebuilt P4 kernel images.
if [ -n "${BINARIES_DIR:-}" ] && [ -d "${target_dir}/usr/lib/esp32-overlays" ]; then
	for dtbo in "${BINARIES_DIR}"/esp32p4-overlay-*.dtbo; do
		[ -f "$dtbo" ] || continue
		name="${dtbo##*/esp32p4-overlay-}"
		install -D -m 0644 "$dtbo" "${target_dir}/usr/lib/esp32-overlays/${name}"
	done
fi

# Trim non-essential CPython stdlib modules/extensions and align shared libs to 64 KiB.
"${script_dir}/../esp32-common/prune-python3.sh" "$target_dir"
"${script_dir}/fix-p4-shlibs.sh" "$target_dir"

# Keep P4 CramFS comfortably inside its 6.25 MiB slot: drop unused kernel module
# metadata, Perl-only i2c-tools helpers, desktop ALSA card configs, and secondary
# CAN utilities while keeping all core GPIO/I2C/CAN/DTC/ALSA tools and Python.
rm -rf \
	"${target_dir}/lib/modules" \
	"${target_dir}/usr/share/alsa/cards" \
	"${target_dir}/usr/bin/decode-dimms" \
	"${target_dir}/usr/bin/decode-vaio" \
	"${target_dir}/usr/bin/decode-edid" \
	"${target_dir}"/usr/bin/j1939* \
	"${target_dir}"/usr/bin/isotp* \
	"${target_dir}"/usr/bin/slcan* \
	"${target_dir}/usr/bin/asc2log" \
	"${target_dir}/usr/bin/log2asc" \
	"${target_dir}/usr/bin/log2long" \
	"${target_dir}/usr/bin/bcmserver" \
	"${target_dir}/usr/bin/can-calc-bit-timing" \
	"${target_dir}/usr/bin/canlogserver" \
	"${target_dir}/usr/bin/canplayer" \
	"${target_dir}/usr/bin/mcp251xfd-dump" \
	"${target_dir}"/usr/lib/python3.*/tomllib \
	"${target_dir}"/usr/lib/python3.*/inspect.pyc \
	"${target_dir}"/usr/lib/python3.*/typing.pyc \
	"${target_dir}"/usr/lib/python3.*/configparser.pyc \
	"${target_dir}"/usr/lib/python3.*/ipaddress.pyc \
	"${target_dir}"/usr/lib/python3.*/http/cookiejar.pyc \
	"${target_dir}"/usr/lib/python3.*/http/server.pyc \
	"${target_dir}"/usr/lib/python3.*/urllib/robotparser.pyc

rm -rf \
	"${target_dir}/tmp" \
	"${target_dir}/run" \
	"${target_dir}/var/log" \
	"${target_dir}/var/tmp"

mkdir -m 1777 "${target_dir}/tmp"
mkdir -m 0755 "${target_dir}/run" "${target_dir}/var/log"
ln -s /tmp "${target_dir}/var/tmp"
