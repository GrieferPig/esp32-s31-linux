#!/bin/sh
# Manage persistent /persist/etc/fstab.extra mounts.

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
	fstab_menu
}
