#!/bin/sh
# Inspect the boot FDT and stage property changes / overlays via esp32-dt.

dt_operation()
{
	local command base directory saved input draft result
	command="$1"
	shift
	base="$CONFIG_ROOT/sys/firmware/fdt"
	directory="$CONFIG_ROOT/persist/etc/esp32-conf"
	saved="$directory/device-tree.dtb"
	input="$base"
	if [ -f "$saved" ]; then
		input="$saved"
	fi

	case "$command" in
		nodes) [ "$#" -eq 0 ] && esp32-dt nodes "$input" ;;
		properties) [ "$#" -eq 1 ] && esp32-dt properties "$input" "$1" ;;
		get) [ "$#" -eq 2 ] && esp32-dt get "$input" "$@" ;;
		export) [ "$#" -eq 0 ] && cat "$input" ;;
		save)
			[ "$#" -ge 3 ] || return 2
			mkdir -p "$directory" || return 1
			draft="$(mktemp "$directory/device-tree.XXXXXX")" || return 1
			if esp32-dt set "$input" "$@" >"$draft" &&
			   chmod 0600 "$draft" && mv -f "$draft" "$saved"; then
				mark_reboot_required
				result=0
			else
				result=1
			fi
			rm -f "$draft"
			return "$result"
			;;
		discard)
			[ "$#" -eq 0 ] || return 2
			rm -f "$saved"
			;;
		*)
			warn 'Usage: esp32-config dt nodes|properties PATH|get PATH PROPERTY|save PATH PROPERTY TYPE [VALUE ...]|export|discard'
			return 2
			;;
	esac
}

dt_cli()
{
	case "$1" in
		save|discard)
			cap_persist || { warn '/persist is not mounted.'; return 1; }
			dt_locked_operation "$@" 9>"$RUN_DIR/device-tree.lock"
			;;
		*) dt_operation "$@" ;;
	esac
}

dt_locked_operation()
{
	flock -x 9 || return 1
	dt_operation "$@"
}

dt_dialog_pick_node()
{
	local node_list node
	node_list="$(dt_cli nodes 2>/dev/null | head -n 60)"
	if [ -n "$node_list" ]; then
		set --
		while IFS= read -r node; do
			[ -n "$node" ] || continue
			set -- "$@" "$node" 'DT node'
		done <<EOF
$node_list
EOF
		set -- "$@" '__manual__' 'Type custom DT node path'
		node="$(ui_menu 'Device Tree Nodes' 'Choose a device tree node:' Back "$@")" || return 1
		[ "$node" != '__manual__' ] || node="$(ui_input 'Node Path' 'Enter full DT node path (e.g. /chosen):' '/')" || return 1
		printf '%s\n' "$node"
	else
		ui_input 'Node Path' 'Enter full DT node path (e.g. /chosen):' '/'
	fi
}

dt_dialog_menu()
{
	local choice path prop type value saved_flag
	while :; do
		saved_flag="$([ -f "$CONFIG_ROOT/persist/etc/esp32-conf/device-tree.dtb" ] && printf 'Staged (pending reboot)' || printf 'None')"
		choice="$(ui_menu 'Device Tree & Overlays' "Staged DTB: $saved_flag${UI_NOTICE:+\n$UI_NOTICE}" Back \
			nodes 'List device tree nodes' \
			props 'List node properties' \
			get 'Read a property value' \
			set 'Stage a property change in device-tree.dtb' \
			discard 'Discard staged device-tree.dtb')" || return 0
		UI_NOTICE=''
		case "$choice" in
			nodes) ui_show_command 'Device Tree Nodes' dt_cli nodes ;;
			props)
				path="$(dt_dialog_pick_node)" || continue
				ui_show_command "Properties: $path" dt_cli properties "$path" ;;
			get)
				path="$(dt_dialog_pick_node)" || continue
				prop="$(ui_input 'Read Property' "Property name on $path:" '')" || continue
				[ -n "$prop" ] || continue
				ui_show_command "$path : $prop" dt_cli get "$path" "$prop" ;;
			set)
				path="$(dt_dialog_pick_node)" || continue
				prop="$(ui_input 'Stage Property' "Property name on $path:" '')" || continue
				[ -n "$prop" ] || continue
				type="$(ui_menu 'Property Type' "Select type for $path:$prop:" Back \
					string 'Null-terminated string' \
					u32 '32-bit unsigned cell(s)' \
					hex 'Raw hex bytes' \
					empty 'Boolean empty property')" || continue
				if [ "$type" = empty ]; then
					ui_run_action 'Stage Property' 'Updating staged DTB...' "Staged $path:$prop (reboot to apply)." \
						dt_cli save "$path" "$prop" "$type" && mark_reboot_required
				else
					value="$(ui_input 'Property Value' "Value ($type) for $path:$prop:" '')" || continue
					ui_run_action 'Stage Property' 'Updating staged DTB...' "Staged $path:$prop (reboot to apply)." \
						dt_cli save "$path" "$prop" "$type" "$value" && mark_reboot_required
				fi ;;
			discard)
				if ui_yesno 'Discard Staged DT' 'Remove staged /persist/etc/esp32-conf/device-tree.dtb?'; then
					ui_run_action 'Discard Staged DT' 'Removing staged DTB...' 'Staged device tree discarded.' dt_cli discard
				fi ;;
		esac
	done
}

device_tree_menu()
{
	if have dialog && [ -t 0 ] && [ -t 1 ] && [ -t 2 ]; then
		dt_dialog_menu
		return
	fi
	local choice path property type value
	while :; do
		printf '\nESP32 device tree\n'
		printf '%s\n' '1  List device tree nodes' \
			'2  List node properties' '3  Read a property' \
			'4  Save a property to the staged device tree' '5  Discard staged device tree' 'q  Exit'
		printf 'Selection: '
		IFS= read -r choice || return 0
		case "$choice" in
			1) dt_cli nodes ;;
			2|3|4)
				printf 'Node path: '; IFS= read -r path || return 0
				if [ "$choice" = 2 ]; then dt_cli properties "$path"; continue; fi
				printf 'Property: '; IFS= read -r property || return 0
				if [ "$choice" = 3 ]; then dt_cli get "$path" "$property"; continue; fi
				printf 'Type (string, u32, hex, empty): '
				IFS= read -r type || return 0
				if [ "$type" = empty ]; then
					dt_cli save "$path" "$property" "$type"
				else
					printf 'Value: '; IFS= read -r value || return 0
					dt_cli save "$path" "$property" "$type" "$value"
				fi
				;;
			5) dt_cli discard ;;
			q) return 0 ;;
		esac
	done
}
