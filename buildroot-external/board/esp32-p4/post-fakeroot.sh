#!/bin/sh
set -eu
target_dir="$1"
board_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
"$board_dir/../esp32-common/persist-fakeroot.sh" "$target_dir"

cramfs_out="$BINARIES_DIR/rootfs-p4.cramfs"
if [ ! -x "$HOST_DIR/bin/mkcramfs" ]; then
	echo "ERROR: $HOST_DIR/bin/mkcramfs missing; build host-cramfs first" >&2
	exit 1
fi
# Userspace loads as ordinary ELF PIE. Do not force direct NOR PFNs into
# its PSRAM virtual mappings; keep file pages eligible for normal faults.
"$HOST_DIR/bin/mkcramfs" -L -b 65536 "$target_dir" "$cramfs_out"
cramfs_size=$(wc -c < "$cramfs_out")
rootfs_max=$(python3 "$board_dir/../esp32-common/flash_layout.py" p4 --rootfs-size)
if [ "$cramfs_size" -gt "$rootfs_max" ]; then
	echo "ERROR: $cramfs_out ($cramfs_size bytes) exceeds ${rootfs_max}-byte rootfs slot" >&2
	exit 1
fi
