#!/bin/sh
set -eu
target_dir="$1"

rm -f "$target_dir/init"
mkdir -p "$target_dir/persist"
store="$target_dir/usr/lib/p4-persist"
while read -r action path; do
	case "$action" in link|copy) ;; *) continue ;; esac
	entry="$target_dir$path"
	default="$store/defaults$path"
	if [ -L "$entry" ] && [ "$(readlink "$entry")" = "/persist$path" ]; then
		continue
	fi
	if [ -e "$entry" ] || [ -L "$entry" ]; then
		mkdir -p "${default%/*}"
		if [ "$action" = copy ]; then
			cp -a "$entry" "$default"
		else
			mv -fT "$entry" "$default"
		fi
	fi
	if [ "$action" = link ]; then
		mkdir -p "${entry%/*}"
		ln -s "/persist$path" "$entry"
	fi
done < "$store/paths"
mkdir -m 0700 -p "$store/defaults/root"
mkdir -m 0755 -p "$store/defaults/home"

cramfs_out="$BINARIES_DIR/rootfs-xip.cramfs"
if [ ! -x "$HOST_DIR/bin/mkcramfs" ]; then
	echo "ERROR: $HOST_DIR/bin/mkcramfs missing; build host-cramfs first" >&2
	exit 1
fi
"$HOST_DIR/bin/mkcramfs" -L -b 65536 -X -X "$target_dir" "$cramfs_out"
cramfs_size=$(wc -c < "$cramfs_out")
if [ "$cramfs_size" -gt 3604480 ]; then
	echo "ERROR: $cramfs_out ($cramfs_size bytes) exceeds 3604480-byte rootfs slot" >&2
	exit 1
fi
