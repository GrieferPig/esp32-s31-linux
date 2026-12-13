#!/bin/sh

set -eu

target_dir="$1"

# Ensure interfaces.d exists so post-fakeroot links it into /persist.
mkdir -p "${target_dir}/etc/network/interfaces.d"

uart_getty='ttyS0::respawn:/sbin/getty -L ttyS0 115200 vt100'
if [ -f "${target_dir}/etc/inittab" ] && ! grep -qxF "$uart_getty" "${target_dir}/etc/inittab"; then
	printf '%s\n' "$uart_getty" >> "${target_dir}/etc/inittab"
fi

# The read-only root filesystem has no persistent seed file.
rm -f "${target_dir}/etc/init.d/S01seedrng"

rm -rf \
	"${target_dir}/tmp" \
	"${target_dir}/run" \
	"${target_dir}/var/log" \
	"${target_dir}/var/tmp"

mkdir -m 1777 "${target_dir}/tmp"
mkdir -m 0755 "${target_dir}/run" "${target_dir}/var/log"
ln -s /tmp "${target_dir}/var/tmp"
