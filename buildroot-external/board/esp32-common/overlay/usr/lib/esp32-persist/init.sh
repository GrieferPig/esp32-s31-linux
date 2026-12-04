#!/bin/sh
# Board manifests keep factory paths and ordered migrations separate from boot logic.

persist_absent()
{
	[ ! -e "$1" ] && [ ! -L "$1" ]
}

persist_install()
{
	local source="$1" destination="$2" defaults="${3:-}" stage

	persist_absent "$source" && return 0
	persist_absent "$destination" || return 0
	mkdir -p "${destination%/*}" || return 1
	stage=$(mktemp -d "${destination%/*}/.persist.XXXXXX") || return 1
	if [ -d "$source" ] && [ ! -L "$source" ] &&
	   [ -n "$defaults" ] && [ "$source" != "$defaults" ] && [ -d "$defaults" ]; then
		cp -a "$defaults" "$stage/item" &&
			cp -a "$source/." "$stage/item/"
	else
		cp -a "$source" "$stage/item"
	fi &&
		mv "$stage/item" "$destination" &&
		rmdir "$stage" && return 0
	rm -rf "$stage"
	return 1
}

persist_link_zone()
{
	local source="$1" destination="$2" zones="$3" zone

	persist_absent "$destination" || return 0
	zone=$(readlink "$source") || return 1
	zone="${zone#../usr/share/zoneinfo/}"
	zone="${zone#/usr/share/zoneinfo/}"
	case "$zone" in
	''|/*|*..*) zone=Etc/UTC ;;
	esac
	[ -f "$zones/$zone" ] || zone=Etc/UTC
	mkdir -p "${destination%/*}" &&
		ln -s "/usr/share/zoneinfo/$zone" "$destination"
}

persist_fstab()
{
	local source="$1" destination="$2" staging

	persist_absent "$destination" || return 0
	staging=$(mktemp "${destination%/*}/.fstab.XXXXXX") || return 1
	if [ -n "$source" ] && [ -f "$source" ]; then
		# The migrated file is consumed by mount(8), not the swap subsystem.
		awk 'NF >= 3 && $1 !~ /^#/ && $3 != "swap" &&
		     $2 !~ /^\/(dev(\/pts|\/shm)?|proc|sys|run|tmp|var\/log|persist)$/' \
		    "$source" > "$staging" || { rm -f "$staging"; return 1; }
	fi
	chmod 0644 "$staging" &&
		mv "$staging" "$destination" && return 0
	rm -f "$staging"
	return 1
}

persist_migrate()
{
	local store="$1" factory="$2" zones="$3" marker="$4" legacy="$5"
	local action path argument source destination seed

	while read -r action path; do
		case "$action" in link|copy) ;; *) continue ;; esac
		source="$factory/defaults$path"
		destination="$store$path"
		if [ -n "$legacy" ] && ! persist_absent "$legacy$path"; then
			source="$legacy$path"
		fi
		if [ "$path" = /etc/localtime ] && [ -L "$source" ]; then
			persist_link_zone "$source" "$destination" "$zones" || return 1
		else
			persist_install "$source" "$destination" "$factory/defaults$path" || return 1
		fi
	done < "$factory/paths"

	mkdir -p "$store/etc/esp32-conf" &&
		chmod 0700 "$store/etc/esp32-conf" || return 1

	while read -r action path argument; do
		case "$action" in
		legacy-copy)
			[ -f "$legacy$path" ] && [ ! -L "$legacy$path" ] || continue
			persist_install "$legacy$path" "$store$argument" || return 1 ;;
		legacy-fstab)
			persist_fstab "$legacy$path" "$store/etc/fstab.extra" || return 1 ;;
		legacy-seeds)
			mkdir -p "$store$argument" && chmod 0700 "$store$argument" || return 1
			for seed in seed.credit seed.no-credit; do
				source="$legacy$path/$seed"
				destination="$store$argument/$seed"
				if [ -f "$source" ] && persist_absent "$destination"; then
					mv "$source" "$destination" || return 1
				fi
			done ;;
		mode)
			[ -f "$store$path" ] || continue
			chmod "$argument" "$store$path" || return 1 ;;
		wpa-path)
			[ -f "$store$path" ] || continue
			# Keep custom paths; only replace the legacy, image-root path.
			sed -i 's@^\([[:space:]]*wpa-conf[[:space:]]\+\)/etc/wpa_supplicant\.conf\([[:space:]]*\)$@\1/persist/etc/wpa_supplicant.conf\2@' \
				"$store$path" || return 1 ;;
		esac
	done < "$factory/layout"

	persist_fstab '' "$store/etc/fstab.extra" &&
		sync &&
		: > "$store/$marker" &&
		sync
}

persist_start()
{
	local store="$1" factory="$2" zones="$3" run="$4"
	local action path marker='' legacy=''

	if ! mountpoint -q "$store"; then
		echo 'ESP32 persist: persistent partition is not mounted' >&2
		return 1
	fi
	while read -r action path; do
		case "$action" in
		marker) marker="$path" ;;
		legacy) legacy="$store$path" ;;
		esac
	done < "$factory/layout"
	case "$marker" in
	''|*/*) echo 'ESP32 persist: invalid layout marker' >&2; return 1 ;;
	esac
	[ -f "$store/$marker" ] || persist_migrate "$store" "$factory" "$zones" "$marker" "$legacy"
	if [ -s "$store/etc/fstab.extra" ]; then
		mount -a -T "$store/etc/fstab.extra"
	fi
	if [ -r "$store/etc/hostname" ]; then
		hostname -F "$store/etc/hostname"
	fi
	if [ -r "$store/etc/resolv.static" ]; then
		cp "$store/etc/resolv.static" "$run/resolv.conf"
	fi
	echo 'ESP32 persist: configuration ready'
}
