#!/bin/sh
set -eu

target=$1
factory="$target/usr/lib/esp32-persist"
rm -f "$target/init"
mkdir -p "$target/persist"

while read -r action path; do
	case "$action" in
	link|copy) ;;
	*) continue ;;
	esac

	entry="$target$path"
	default="$factory/defaults$path"
	if [ -L "$entry" ] && [ "$(readlink "$entry")" = "/persist$path" ]; then
		continue
	fi
	if [ -e "$entry" ] || [ -L "$entry" ]; then
		mkdir -p "${default%/*}"
		case "$action" in
		copy) cp -aT "$entry" "$default" ;;
		link) mv -fT "$entry" "$default" ;;
		esac
	fi
	if [ "$action" = link ]; then
		mkdir -p "${entry%/*}"
		ln -s "/persist$path" "$entry"
	fi
done < "$factory/paths"

mkdir -m 0700 -p "$factory/defaults/root"
mkdir -m 0755 -p "$factory/defaults/home"
