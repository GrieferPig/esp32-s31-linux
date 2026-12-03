#!/bin/sh
set -eu

out="$BINARIES_DIR/rootfs-xip.cramfs"
"$HOST_DIR/bin/mkcramfs" -L -b 65536 -X -X "$1" "$out"
if [ "$(wc -c < "$out")" -gt $((0x370000)) ]; then
	echo "P4 MMU CramFS exceeds the 0x370000-byte rootfs slot" >&2
	exit 1
fi
