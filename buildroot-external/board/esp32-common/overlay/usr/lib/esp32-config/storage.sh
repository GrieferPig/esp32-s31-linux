#!/bin/sh
# Performance & Storage Options: ZRAM swap and persistent /persist/etc/fstab.extra mounts.

do_zram()
{
	local action="$1" sys="${ESP32_CONFIG_SYS_DIR:-$CONFIG_ROOT/sys}"
	cap_zram || { warn 'zram0 is not available in this image.'; return 1; }
	[ -z "$CONFIG_ROOT" ] || { warn 'zram operations require a live system.'; return 1; }
	case "$action" in
		enable)
			swapon /dev/zram0 2>/dev/null && return 0
			if [ "$(cat "$sys/block/zram0/disksize" 2>/dev/null || echo 0)" = 0 ]; then
				echo 8M >"$sys/block/zram0/disksize" || return 1
				mkswap /dev/zram0 >/dev/null || return 1
			fi
			swapon /dev/zram0 ;;
		disable)
			swapoff /dev/zram0 ;;
		size)
			local mb="${2:-8}"
			case "$mb" in ''|*[!0-9]*) warn 'Size must be integer MiB.'; return 1 ;; esac
			[ "$mb" -ge 1 ] && [ "$mb" -le 64 ] || { warn 'Size must be 1..64 MiB.'; return 1; }
			swapoff /dev/zram0 2>/dev/null || :
			echo 1 >"$sys/block/zram0/reset" || return 1
			echo "${mb}M" >"$sys/block/zram0/disksize" || return 1
			mkswap /dev/zram0 >/dev/null && swapon /dev/zram0 ;;
		*)
			warn 'Usage: do_zram enable|disable|size MB'
			return 2 ;;
	esac
}

do_fstab_add()
{
	local dev="$1" mnt="$2" fstype="${3:-auto}" opts="${4:-defaults}"
	local fstab="$CONFIG_ROOT/persist/etc/fstab.extra" tmp
	case "$dev" in ''|*[[:space:]]*) warn 'Invalid device specification.'; return 1 ;; esac
	case "$mnt" in /*) ;; *) warn 'Mount point must be an absolute path.'; return 1 ;; esac
	case "$mnt" in *[[:space:]]*) warn 'Mount point cannot contain spaces.'; return 1 ;; esac
	case "$fstype" in ''|*[[:space:]]*) warn 'Invalid filesystem type.'; return 1 ;; esac
	case "$opts" in ''|*[[:space:]]*) warn 'Invalid mount options.'; return 1 ;; esac
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	tmp="$(mktemp "$RUN_DIR/fstab.XXXXXX")" || return 1
	[ ! -r "$fstab" ] || awk -v mnt="$mnt" '$2 != mnt { print }' "$fstab" >"$tmp"
	printf '%s %s %s %s 0 0\n' "$dev" "$mnt" "$fstype" "$opts" >>"$tmp"
	save_file "$fstab" 0644 "$tmp"
	rm -f "$tmp"
}

do_fstab_remove()
{
	local mnt="$1" fstab="$CONFIG_ROOT/persist/etc/fstab.extra" tmp
	[ -r "$fstab" ] || return 0
	tmp="$(mktemp "$RUN_DIR/fstab.XXXXXX")" || return 1
	awk -v mnt="$mnt" '$2 != mnt { print }' "$fstab" >"$tmp"
	save_file "$fstab" 0644 "$tmp"
	rm -f "$tmp"
}

fstab_menu()
{
	local choice fstab="$CONFIG_ROOT/persist/etc/fstab.extra" dev mnt fstype opts
	while :; do
		choice="$(ui_menu 'Extra Mounts' "Manage /persist/etc/fstab.extra:${UI_NOTICE:+\n$UI_NOTICE}" Back \
			list 'Show configured extra mounts' \
			add 'Add or update a mount entry' \
			remove 'Remove a mount entry' \
			mount 'Mount all entries now (mount -a)')" || return 0
		UI_NOTICE=''
		case "$choice" in
			list) ui_show_command 'Extra Mounts (fstab.extra)' sh -c "cat \"$fstab\" 2>/dev/null || echo '(empty)'" ;;
			add)
				dev="$(ui_input 'Add Mount' 'Device (e.g. /dev/mmcblk0p1 or UUID=...):' '')" || continue
				mnt="$(ui_input 'Add Mount' 'Mount point (e.g. /mnt/sd):' '/mnt/sd')" || continue
				fstype="$(ui_input 'Add Mount' 'Filesystem type (e.g. ext4, vfat, auto):' 'auto')" || continue
				opts="$(ui_input 'Add Mount' 'Mount options:' 'defaults,nofail')" || continue
				ui_run_action 'Add Mount' 'Saving fstab.extra...' "Saved mount entry for $mnt." do_fstab_add "$dev" "$mnt" "$fstype" "$opts" ;;
			remove)
				[ -s "$fstab" ] || { ui_msg 'Extra Mounts' 'No extra mount entries configured.'; continue; }
				set --
				while read -r dev mnt fstype _; do
					case "$dev" in ''|'#'*) continue ;; esac
					set -- "$@" "$mnt" "$dev ($fstype)"
				done <"$fstab"
				[ "$#" -gt 0 ] || { ui_msg 'Extra Mounts' 'No extra mount entries configured.'; continue; }
				mnt="$(ui_menu 'Remove Mount' 'Select mount point to remove:' Back "$@")" || continue
				ui_run_action 'Remove Mount' 'Updating fstab.extra...' "Removed $mnt." do_fstab_remove "$mnt" ;;
			mount)
				ui_run_action 'Extra Mounts' 'Mounting fstab.extra...' 'Extra mounts applied.' mount -a -T "$fstab" ;;
		esac
	done
}

storage_menu()
{
	local choice swap_state
	while :; do
		set --
		if cap_zram; then
			swap_state="$(grep -q '/dev/zram0' "${ESP32_CONFIG_PROC_DIR:-$CONFIG_ROOT/proc}/swaps" 2>/dev/null && printf Active || printf Inactive)"
			set -- "$@" P1 "ZRAM Swap    Configure compressed RAM swap ($swap_state)"
		fi
		set -- "$@" P2 'Extra Mounts Configure persistent fstab.extra mounts'
		choice="$(ui_menu 'Performance & Storage' "Configure memory and storage:${UI_NOTICE:+\n$UI_NOTICE}" Back "$@")" || return 0
		UI_NOTICE=''
		case "$choice" in
			P1)
				choice="$(ui_menu 'ZRAM Swap' 'Manage zram0 swap:' Back \
					enable 'Enable zram0 swap' \
					disable 'Disable zram0 swap' \
					size4 'Resize zram0 to 4 MiB' \
					size8 'Resize zram0 to 8 MiB' \
					size16 'Resize zram0 to 16 MiB')" || continue
				case "$choice" in
					enable|disable) ui_run_action 'ZRAM Swap' "Running $choice..." "ZRAM swap ${choice}d." do_zram "$choice" ;;
					size*) ui_run_action 'ZRAM Swap' 'Resizing zram0...' "ZRAM resized to ${choice#size} MiB." do_zram size "${choice#size}" ;;
				esac ;;
			P2) fstab_menu ;;
		esac
	done
}
