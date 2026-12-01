#!/bin/sh
# Advanced Options & About: system diagnostics, staged DT discard, reboot.

show_status()
{
	printf 'SoC: %s (%s)\n' "$SOC" "$BOARD_MODEL"
	printf 'Hostname: %s\n' "$(hostname 2>/dev/null || cat "$CONFIG_ROOT/persist/etc/hostname" 2>/dev/null)"
	printf 'Kernel: %s\n' "$(uname -sr 2>/dev/null)"
	date 2>/dev/null || :
	printf 'Persist: %s\n' "$(cap_persist && printf 'mounted/ready' || printf 'unavailable')"
	if [ -z "$CONFIG_ROOT" ]; then
		printf '\nNETWORK\n'
		ip -brief address 2>/dev/null || ip address 2>/dev/null || :
		printf '\nSWAP\n'
		cat /proc/swaps 2>/dev/null || :
		printf '\nMOUNTS\n'
		cat /proc/mounts 2>/dev/null || :
	fi
	printf '\nDEVICE TREE / INTERFACES\n'
	if cap_s31_overlay; then
		s31-overlay status 2>/dev/null || :
	elif cap_esp32_overlay; then
		esp32-overlay status 2>/dev/null || :
	elif cap_esp32_dt; then
		esp32-dt active 2>/dev/null || :
	fi
	if [ -f "$CONFIG_ROOT/persist/etc/esp32-conf/device-tree.dtb" ]; then
		printf 'Staged DTB: %s\n' "$CONFIG_ROOT/persist/etc/esp32-conf/device-tree.dtb"
	fi
}

advanced_menu()
{
	local choice
	while :; do
		set -- A1 'System Status    Show board, network, swap, mount & DT status'
		cap_esp32_dt && set -- "$@" A2 'Discard DT       Discard staged device-tree.dtb changes'
		set -- "$@" A3 'Reboot           Reboot the system now'
		choice="$(ui_menu 'Advanced Options' "Diagnostics and system actions:${UI_NOTICE:+\n$UI_NOTICE}" Back "$@")" || return 0
		UI_NOTICE=''
		case "$choice" in
			A1) ui_show_command 'System Status' show_status ;;
			A2)
				if ui_yesno 'Discard Staged DT' 'Remove /persist/etc/esp32-conf/device-tree.dtb?'; then
					ui_run_action 'Discard Staged DT' 'Removing staged DTB...' 'Staged device tree discarded.' dt_cli discard
				fi ;;
			A3)
				if ui_yesno 'Reboot' 'Reboot the system now?'; then
					ui_dialog --clear
					sync
					reboot
					exit 0
				fi ;;
		esac
	done
}

about_menu()
{
	ui_msg 'About esp32-config' \
		"ESP32 Software Configuration Tool (raspi-config style)\n\nSoC:     $SOC\nModel:   $BOARD_MODEL\nKernel:  $(uname -sr 2>/dev/null || echo unknown)\nPersist: $(cap_persist && echo 'available' || echo 'unavailable')"
}
