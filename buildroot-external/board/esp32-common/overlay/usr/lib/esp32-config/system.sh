#!/bin/sh
# System Options: Wireless LAN, IPv4 networking, Password, Hostname, Startup, Radio.

validate_hostname()
{
	case "$1" in
		''|-*|*-|*[!A-Za-z0-9-]*|*.*) return 1 ;;
	esac
	[ "${#1}" -le 63 ]
}

validate_ipv4()
{
	local o1 o2 o3 o4 rest IFS=.
	set -- $1
	[ "$#" -eq 4 ] || return 1
	for o1 in "$1" "$2" "$3" "$4"; do
		case "$o1" in ''|*[!0-9]*) return 1 ;; esac
		[ "$o1" -ge 0 ] && [ "$o1" -le 255 ] || return 1
	done
	return 0
}

do_hostname()
{
	local name="$1" dest="$CONFIG_ROOT/persist/etc/hostname"
	validate_hostname "$name" || {
		warn 'Invalid hostname. Use 1-63 letters, digits or hyphens (no leading/trailing hyphen).'
		return 1
	}
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	write_lines "$dest" 0644 "$name" || return 1
	if [ -z "$CONFIG_ROOT" ] && have hostname; then
		hostname -F "$dest" || return 1
	fi
	mark_reboot_required
	return 0
}

do_password()
{
	if [ -n "$CONFIG_ROOT" ]; then
		warn 'Password change is only supported on the live system.'
		return 1
	fi
	passwd
}

ensure_wlan_interface()
{
	local iface_file="$CONFIG_ROOT/etc/network/interfaces.d/wlan0"
	[ -f "$iface_file" ] && return 0
	write_lines "$iface_file" 0644 \
		'auto wlan0' \
		'iface wlan0 inet dhcp' \
		'  hostname $(hostname)' \
		'  wpa-conf /persist/etc/wpa_supplicant.conf'
}

do_wifi()
{
	local ssid="$1" psk="${2:-}" wpa_conf="$CONFIG_ROOT/persist/etc/wpa_supplicant.conf" tmp
	[ -n "$ssid" ] || { warn 'SSID cannot be empty.'; return 1; }
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	tmp="$(mktemp "$RUN_DIR/wpa.XXXXXX")" || return 1
	{
		printf 'ctrl_interface=/run/wpa_supplicant\n'
		printf 'update_config=1\n\n'
		if [ -z "$psk" ]; then
			printf 'network={\n'
			printf '    ssid="%s"\n' "$(printf '%s' "$ssid" | sed 's/["\\]/\\&/g')"
			printf '    key_mgmt=NONE\n'
			printf '}\n'
		else
			if [ "${#psk}" -lt 8 ] || [ "${#psk}" -gt 63 ]; then
				rm -f "$tmp"
				warn 'WPA passphrase must be 8 to 63 characters.'
				return 1
			fi
			wpa_passphrase "$ssid" "$psk" || { rm -f "$tmp"; return 1; }
		fi
	} >"$tmp"
	if ! save_file "$wpa_conf" 0600 "$tmp"; then
		rm -f "$tmp"
		return 1
	fi
	rm -f "$tmp"
	ensure_wlan_interface || return 1
	if [ -z "$CONFIG_ROOT" ] && cap_network; then
		"$CONFIG_ROOT/etc/init.d/S40network" restart
	fi
}

do_network_dhcp()
{
	local iface="${1:-wlan0}" iface_file wpa_line=''
	case "$iface" in ''|*[!A-Za-z0-9_.-]*) warn 'Invalid interface name.'; return 1 ;; esac
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	iface_file="$CONFIG_ROOT/etc/network/interfaces.d/$iface"
	if [ "$iface" = wlan0 ]; then
		wpa_line='  wpa-conf /persist/etc/wpa_supplicant.conf'
	fi
	if [ -n "$wpa_line" ]; then
		write_lines "$iface_file" 0644 \
			"auto $iface" \
			"iface $iface inet dhcp" \
			'  hostname $(hostname)' \
			"$wpa_line" || return 1
	else
		write_lines "$iface_file" 0644 \
			"auto $iface" \
			"iface $iface inet dhcp" \
			'  hostname $(hostname)' || return 1
	fi
	rm -f "$CONFIG_ROOT/persist/etc/resolv.static"
	if [ -z "$CONFIG_ROOT" ] && cap_network; then
		"$CONFIG_ROOT/etc/init.d/S40network" restart
	fi
}

do_network_static()
{
	local iface="$1" addr="$2" netmask="$3" gw="${4:-}" dns="${5:-}"
	local iface_file resolv_file ns
	case "$iface" in ''|*[!A-Za-z0-9_.-]*) warn 'Invalid interface name.'; return 1 ;; esac
	validate_ipv4 "$addr" || { warn 'Invalid IPv4 address.'; return 1; }
	validate_ipv4 "$netmask" || { warn 'Invalid netmask.'; return 1; }
	if [ -n "$gw" ] && [ "$gw" != - ]; then
		validate_ipv4 "$gw" || { warn 'Invalid gateway address.'; return 1; }
	else
		gw=''
	fi
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	iface_file="$CONFIG_ROOT/etc/network/interfaces.d/$iface"
	{
		printf 'auto %s\n' "$iface"
		printf 'iface %s inet static\n' "$iface"
		printf '  address %s\n' "$addr"
		printf '  netmask %s\n' "$netmask"
		[ -z "$gw" ] || printf '  gateway %s\n' "$gw"
		[ "$iface" != wlan0 ] || printf '  wpa-conf /persist/etc/wpa_supplicant.conf\n'
	} >"$RUN_DIR/iface.tmp"
	save_file "$iface_file" 0644 "$RUN_DIR/iface.tmp" || { rm -f "$RUN_DIR/iface.tmp"; return 1; }
	rm -f "$RUN_DIR/iface.tmp"
	resolv_file="$CONFIG_ROOT/persist/etc/resolv.static"
	if [ -n "$dns" ]; then
		: >"$RUN_DIR/resolv.tmp"
		for ns in $dns; do
			validate_ipv4 "$ns" || { rm -f "$RUN_DIR/resolv.tmp"; warn "Invalid DNS server: $ns"; return 1; }
			printf 'nameserver %s\n' "$ns" >>"$RUN_DIR/resolv.tmp"
		done
		save_file "$resolv_file" 0644 "$RUN_DIR/resolv.tmp" || { rm -f "$RUN_DIR/resolv.tmp"; return 1; }
		rm -f "$RUN_DIR/resolv.tmp"
		[ -n "$CONFIG_ROOT" ] || cp "$resolv_file" /run/resolv.conf 2>/dev/null || :
	fi
	if [ -z "$CONFIG_ROOT" ] && cap_network; then
		"$CONFIG_ROOT/etc/init.d/S40network" restart
	fi
}

do_startup()
{
	local action="$1" arg="${2:-}" conf="$CONFIG_ROOT/etc/default/userapp" script="$CONFIG_ROOT/usr/local/bin/startup-program"
	case "$action" in
		enable)
			write_lines "$conf" 0644 '# Enable /usr/local/bin/startup-program at boot.' 'ENABLED=1' || return 1
			[ -n "$CONFIG_ROOT" ] || "$CONFIG_ROOT/etc/init.d/S95userapp" restart
			;;
		disable)
			write_lines "$conf" 0644 '# Enable /usr/local/bin/startup-program at boot.' 'ENABLED=0' || return 1
			[ -n "$CONFIG_ROOT" ] || "$CONFIG_ROOT/etc/init.d/S95userapp" stop || :
			;;
		set)
			[ -n "$arg" ] || { warn 'Startup command cannot be empty.'; return 1; }
			write_lines "$script" 0755 '#!/bin/sh' "exec $arg" || return 1
			;;
		start|stop|restart)
			"$CONFIG_ROOT/etc/init.d/S95userapp" "$action"
			;;
		*)
			warn 'Usage: do_startup enable|disable|set CMD|start|stop|restart'
			return 2
			;;
	esac
}

do_radio()
{
	local action="$1" modconf="$CONFIG_ROOT/etc/modprobe.d/esp32s31-radio.conf"
	case "$action" in
		combo|wifi|bluetooth)
			write_lines "$modconf" 0644 \
				'# Module options for esp32s31_radio.' \
				"options esp32s31_radio mode=$action direct_hci=0" || return 1
			mark_reboot_required
			;;
		start|stop|restart)
			"$CONFIG_ROOT/etc/init.d/S00s31-radio" "$action"
			;;
		*)
			warn 'Usage: do_radio combo|wifi|bluetooth|start|stop|restart'
			return 2
			;;
	esac
}

wifi_menu()
{
	local ssid psk scan_list choice
	scan_list=''
	if [ -z "$CONFIG_ROOT" ] && have iw && [ -d /sys/class/net/wlan0 ]; then
		if ui_yesno 'Wireless LAN' 'Scan for nearby Wi-Fi networks first?'; then
			ui_dialog --title 'Wireless LAN' --infobox 'Scanning on wlan0...' 5 45
			scan_list="$(iw dev wlan0 scan 2>/dev/null | sed -n 's/^[[:space:]]*SSID: //p' | awk 'NF && !seen[$0]++' | head -n 20)"
		fi
	fi
	if [ -n "$scan_list" ]; then
		set --
		while IFS= read -r choice; do
			set -- "$@" "$choice" 'Discovered Wi-Fi network'
		done <<EOF
$scan_list
EOF
		set -- "$@" '__manual__' 'Enter SSID manually'
		choice="$(ui_menu 'Wireless LAN' 'Select an SSID:' Back "$@")" || return 0
		if [ "$choice" = '__manual__' ]; then
			ssid="$(ui_input 'Wireless LAN' 'Please enter SSID:' '')" || return 0
		else
			ssid="$choice"
		fi
	else
		ssid="$(ui_input 'Wireless LAN' 'Please enter SSID:' '')" || return 0
	fi
	[ -n "$ssid" ] || { ui_error 'SSID cannot be empty.'; return 0; }
	psk="$(ui_password 'Wireless LAN' 'Please enter passphrase (leave blank for open network):')" || return 0
	ui_run_action 'Wireless LAN' 'Saving Wi-Fi configuration...' "Wi-Fi configured for $ssid." do_wifi "$ssid" "$psk"
}

network_menu()
{
	local sys iface method addr mask gw dns choice
	sys="${ESP32_CONFIG_SYS_DIR:-$CONFIG_ROOT/sys}"
	set --
	for choice in "$sys"/class/net/*; do
		[ -e "$choice" ] || continue
		choice="${choice##*/}"
		[ "$choice" = lo ] && continue
		set -- "$@" "$choice" "Configure $choice"
	done
	[ "$#" -gt 0 ] || set -- eth0 'Configure eth0' wlan0 'Configure wlan0'
	iface="$(ui_menu 'Network IPv4' 'Select network interface:' Back "$@")" || return 0
	method="$(ui_menu "Network ($iface)" 'Choose IP configuration method:' Back \
		dhcp 'Automatic (DHCP)' static 'Static IPv4 address')" || return 0
	if [ "$method" = dhcp ]; then
		ui_run_action "Network ($iface)" 'Applying DHCP...' "DHCP enabled on $iface." do_network_dhcp "$iface"
		return
	fi
	addr="$(ui_input "Static IPv4 ($iface)" 'IPv4 address (e.g. 192.168.1.50):' '')" || return 0
	mask="$(ui_input "Static IPv4 ($iface)" 'Netmask (e.g. 255.255.255.0):' '255.255.255.0')" || return 0
	gw="$(ui_input "Static IPv4 ($iface)" 'Gateway IPv4 (blank for none):' '')" || return 0
	dns="$(ui_input "Static IPv4 ($iface)" 'DNS server IPv4(s), space-separated (blank to keep):' '')" || return 0
	ui_run_action "Network ($iface)" 'Applying static IPv4...' "Static IPv4 applied to $iface." \
		do_network_static "$iface" "$addr" "$mask" "${gw:--}" "$dns"
}

hostname_menu()
{
	local cur name
	cur="$(cat "$CONFIG_ROOT/persist/etc/hostname" 2>/dev/null || hostname 2>/dev/null || printf 'esp32')"
	ui_msg 'Hostname' 'Please note: RFCs mandate that a hostname contain only ASCII letters a-z, digits 0-9, and hyphen (-), with no leading or trailing hyphen.'
	name="$(ui_input 'Hostname' 'Please enter a hostname:' "$cur")" || return 0
	ui_run_action 'Hostname' 'Updating hostname...' "Hostname set to $name." do_hostname "$name"
}

startup_menu()
{
	local choice ENABLED=0 cur_cmd conf="$CONFIG_ROOT/etc/default/userapp" script="$CONFIG_ROOT/usr/local/bin/startup-program"
	while :; do
		ENABLED=0
		[ ! -r "$conf" ] || . "$conf"
		cur_cmd="$(sed -n 's/^exec //p' "$script" 2>/dev/null | head -n 1)"
		choice="$(ui_menu 'Startup Program' \
			"Boot autostart: $([ "$ENABLED" = 1 ] && printf Enabled || printf Disabled)\nCommand: ${cur_cmd:-/bin/true}${UI_NOTICE:+\n$UI_NOTICE}" \
			Back \
			enable 'Enable startup program at boot' \
			disable 'Disable startup program at boot' \
			command 'Set startup command' \
			restart 'Start/restart startup program now' \
			stop 'Stop startup program now')" || return 0
		UI_NOTICE=''
		case "$choice" in
			command)
				cur_cmd="$(ui_input 'Startup Command' 'Command to run via exec in startup-program:' "${cur_cmd:-/bin/true}")" || continue
				ui_run_action 'Startup Command' 'Saving command...' 'Startup command updated.' do_startup set "$cur_cmd" ;;
			enable) ui_run_action 'Startup Program' 'Enabling autostart...' 'Startup program enabled.' do_startup enable ;;
			disable) ui_run_action 'Startup Program' 'Disabling autostart...' 'Startup program disabled.' do_startup disable ;;
			restart|stop) ui_run_action 'Startup Program' "Running $choice..." "Startup program $choice complete." do_startup "$choice" ;;
		esac
	done
}

radio_menu()
{
	local choice
	while :; do
		choice="$(ui_menu 'Radio Options' "Configure S31 Wi-Fi / Bluetooth radio:${UI_NOTICE:+\n$UI_NOTICE}" Back \
			combo 'Set boot mode: combo (Wi-Fi + Bluetooth)' \
			wifi 'Set boot mode: wifi only' \
			bluetooth 'Set boot mode: bluetooth only' \
			restart 'Restart radio service now' \
			stop 'Stop radio service now')" || return 0
		UI_NOTICE=''
		ui_run_action 'Radio Options' "Applying $choice..." "Radio action '$choice' completed." do_radio "$choice"
	done
}

system_menu()
{
	local choice
	while :; do
		set --
		cap_wifi && set -- "$@" S1 'Wireless LAN     Configure Wi-Fi SSID and passphrase'
		cap_network && set -- "$@" S2 'Network          Configure DHCP or static IPv4 & DNS'
		set -- "$@" S3 'Password         Change password for current user'
		set -- "$@" S4 'Hostname         Set name for this board on the network'
		cap_userapp && set -- "$@" S5 'Startup Program  Configure script run at boot'
		cap_radio && set -- "$@" S6 'Radio            Select Wi-Fi/BT mode and service control'
		choice="$(ui_menu 'System Options' "Configure system settings:${UI_NOTICE:+\n$UI_NOTICE}" Back "$@")" || return 0
		UI_NOTICE=''
		case "$choice" in
			S1) wifi_menu ;;
			S2) network_menu ;;
			S3) ui_dialog --clear; do_password; printf '\nPress Enter to return.'; read -r _ ;;
			S4) hostname_menu ;;
			S5) startup_menu ;;
			S6) radio_menu ;;
		esac
	done
}
