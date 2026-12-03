#!/bin/sh
# Localisation Options: Timezone (Area -> Zone) and NTP / clock configuration.

do_timezone()
{
	local zone="$1" zones="${ESP32_CONFIG_ZONEINFO_DIR:-$CONFIG_ROOT/usr/share/zoneinfo}"
	case "$zone" in ''|/*|*..*|*[!A-Za-z0-9_+/-]*) warn 'Invalid timezone name.'; return 1 ;; esac
	[ -f "$zones/$zone" ] || { warn "Timezone '$zone' is not installed."; return 1; }
	cap_persist || { warn '/persist is not mounted.'; return 1; }
	mkdir -p "$CONFIG_ROOT/persist/etc" || return 1
	ln -sfn "/usr/share/zoneinfo/$zone" "$CONFIG_ROOT/persist/etc/localtime" &&
		write_lines "$CONFIG_ROOT/persist/etc/timezone" 0644 "$zone"
}

choose_timezone()
{
	local zones="${ESP32_CONFIG_ZONEINFO_DIR:-$CONFIG_ROOT/usr/share/zoneinfo}"
	local area zone entry areas=''
	[ -d "$zones" ] || { ui_error 'No timezones are installed in this image.'; return 1; }
	while :; do
		set --
		for entry in $(find "$zones" -mindepth 1 -maxdepth 1 -type d ! -name posix ! -name right | sort); do
			area="${entry##*/}"
			set -- "$@" "$area" "Timezone area: $area"
		done
		for entry in $(find "$zones" -mindepth 1 -maxdepth 1 -type f | sort); do
			zone="${entry##*/}"
			set -- "$@" "__file__/$zone" "Single timezone: $zone"
		done
		[ "$#" -gt 0 ] || { ui_error 'No timezones found.'; return 1; }
		area="$(ui_menu 'Timezone - Geographic Area' 'Select geographic area:' Back "$@")" || return 0
		case "$area" in
			__file__/*)
				zone="${area#__file__/}"
				ui_run_action 'Timezone' 'Saving timezone...' "Timezone set to $zone." do_timezone "$zone" && return 0 ;;
			*)
				set --
				for entry in $(find "$zones/$area" -type f | sort); do
					zone="${entry#"$zones/"}"
					set -- "$@" "$zone" "${zone#"$area/"}"
				done
				[ "$#" -gt 0 ] || { ui_error "No zones under $area."; continue; }
				zone="$(ui_menu "Timezone - $area" 'Select city or region:' Back "$@")" || continue
				ui_run_action 'Timezone' 'Saving timezone...' "Timezone set to $zone." do_timezone "$zone" && return 0 ;;
		esac
	done
}

do_ntp()
{
	local action="$1" conf="$CONFIG_ROOT/etc/default/ntpd" ntp_conf="$CONFIG_ROOT/etc/ntp.conf" server
	case "$action" in
		enable)
			write_lines "$conf" 0644 '# Enable at boot; servers are in /etc/ntp.conf.' 'ENABLED=1' || return 1
			[ -n "$CONFIG_ROOT" ] || "$CONFIG_ROOT/etc/init.d/S47ntpd" restart ;;
		disable)
			write_lines "$conf" 0644 '# Enable at boot; servers are in /etc/ntp.conf.' 'ENABLED=0' || return 1
			[ -n "$CONFIG_ROOT" ] || "$CONFIG_ROOT/etc/init.d/S47ntpd" stop || : ;;
		servers)
			shift
			[ "$#" -ge 1 ] || { warn 'Provide at least one NTP server.'; return 1; }
			: >"$RUN_DIR/ntp.tmp"
			for server in "$@"; do
				case "$server" in ''|*[!A-Za-z0-9.:-]*) rm -f "$RUN_DIR/ntp.tmp"; warn "Invalid NTP server: $server"; return 1 ;; esac
				printf 'server %s\n' "$server" >>"$RUN_DIR/ntp.tmp"
			done
			save_file "$ntp_conf" 0644 "$RUN_DIR/ntp.tmp" || { rm -f "$RUN_DIR/ntp.tmp"; return 1; }
			rm -f "$RUN_DIR/ntp.tmp"
			[ -n "$CONFIG_ROOT" ] || "$CONFIG_ROOT/etc/init.d/S47ntpd" restart || : ;;
		*)
			warn 'Usage: do_ntp enable|disable|servers HOST ...'
			return 2 ;;
	esac
}

ntp_menu()
{
	local choice ENABLED=0 cur_srv conf="$CONFIG_ROOT/etc/default/ntpd" ntp_conf="$CONFIG_ROOT/etc/ntp.conf"
	while :; do
		ENABLED=0
		[ ! -r "$conf" ] || . "$conf"
		cur_srv="$(sed -n 's/^server[[:space:]]\+//p' "$ntp_conf" 2>/dev/null | tr '\n' ' ' | sed 's/ $//')"
		choice="$(ui_menu 'NTP Clock Sync' \
			"Boot status: $([ "$ENABLED" = 1 ] && printf Enabled || printf Disabled)\nServers: ${cur_srv:-pool.ntp.org}${UI_NOTICE:+\n$UI_NOTICE}" \
			Back \
			enable 'Enable NTP synchronisation at boot' \
			disable 'Disable NTP synchronisation' \
			servers 'Configure NTP server(s)')" || return 0
		UI_NOTICE=''
		case "$choice" in
			enable|disable) ui_run_action 'NTP Clock Sync' "Running $choice..." "NTP ${choice}d." do_ntp "$choice" ;;
			servers)
				cur_srv="$(ui_input 'NTP Servers' 'Space-separated NTP server hostnames or IPs:' "${cur_srv:-pool.ntp.org}")" || continue
				set -- $cur_srv
				ui_run_action 'NTP Servers' 'Updating ntp.conf...' 'NTP servers updated.' do_ntp servers "$@" ;;
		esac
	done
}

localisation_menu()
{
	local choice cur_tz cur_dt
	while :; do
		cur_tz="$(cat "$CONFIG_ROOT/persist/etc/timezone" 2>/dev/null || printf 'Unset')"
		set --
		cap_tzdata && set -- "$@" L1 "Timezone     Set local timezone (current: $cur_tz)"
		cap_ntpd && set -- "$@" L2 'NTP Sync     Configure network time synchronisation'
		set -- "$@" L3 'System Date  Set manual date and time (YYYY-MM-DD HH:MM:SS)'
		choice="$(ui_menu 'Localisation Options' "Configure timezone and time:${UI_NOTICE:+\n$UI_NOTICE}" Back "$@")" || return 0
		UI_NOTICE=''
		case "$choice" in
			L1) choose_timezone ;;
			L2) ntp_menu ;;
			L3)
				cur_dt="$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || printf '2026-01-01 00:00:00')"
				cur_dt="$(ui_input 'System Date' 'Enter UTC/local date & time (YYYY-MM-DD HH:MM:SS):' "$cur_dt")" || continue
				ui_run_action 'System Date' 'Setting clock...' "Clock set to $cur_dt." date -s "$cur_dt" ;;
		esac
	done
}
