#!/bin/sh

set -eu

target_dir="$1"

# Keep association and address assignment manual during bring-up.
rm -f "${target_dir}/etc/init.d/S40network"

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
