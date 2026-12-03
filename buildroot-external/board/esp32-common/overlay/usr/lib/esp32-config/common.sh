#!/bin/sh
# Shared runtime, SoC detection, capability probes and raspi-config dialog UI helpers.
CONFIG_ROOT="${ESP32_CONFIG_ROOT:-}"
RUN_DIR="${ESP32_CONFIG_RUN_DIR:-/run/esp32-config}"
NETWORK_CONF="${ESP32_CONFIG_NETWORK_CONF:-$CONFIG_ROOT/persist/etc/network/interfaces.d/wlan0}"
USB_CONF="${ESP32_CONFIG_USB_CONF:-$CONFIG_ROOT/etc/default/s31-usb}"
UI_NOTICE="${UI_NOTICE:-}"
SOC="${SOC:-s31}"
BOARD_MODEL="${BOARD_MODEL:-ESP32}"
BACKTITLE="${BACKTITLE:-ESP32 Software Configuration Tool}"
ASK_TO_REBOOT="${ASK_TO_REBOOT:-0}"
WT_HEIGHT="${WT_HEIGHT:-20}"
WT_WIDTH="${WT_WIDTH:-76}"
WT_MENU_HEIGHT="${WT_MENU_HEIGHT:-12}"

prepare_runtime()
{
	umask 077 || return 1
	mkdir -p "$RUN_DIR"
}

soc_init()
{
	local compat model
	compat="$CONFIG_ROOT/sys/firmware/devicetree/base/compatible"
	model="$CONFIG_ROOT/sys/firmware/devicetree/base/model"
	if [ -r "$compat" ] && tr '\000' '\n' <"$compat" | grep -qx 'espressif,esp32p4'; then
		SOC=p4
		BACKTITLE='ESP32-P4 Software Configuration Tool'
	else
		SOC=s31
		BACKTITLE='ESP32-S31 Software Configuration Tool'
	fi
	if [ -r "$model" ]; then
		BOARD_MODEL="$(tr -d '\000\r\n' <"$model")"
	else
		BOARD_MODEL="ESP32-$SOC"
	fi
}

mark_reboot_required()
{
	ASK_TO_REBOOT=1
}

save_file()
{
	local destination="$1" mode="$2" source="$3" temporary
	if [ -L "$destination" ]; then
		destination="$(readlink -f "$destination")" || return 1
	fi
	mkdir -p "${destination%/*}" || return 1
	temporary="$(mktemp "${destination}.XXXXXX")" || return 1
	if ! cat "$source" >"$temporary" || ! chmod "$mode" "$temporary" || ! mv -f "$temporary" "$destination"; then
		rm -f "$temporary"
		return 1
	fi
}

write_lines()
{
	local destination="$1" mode="$2" temporary result
	shift 2
	temporary="$(mktemp "$RUN_DIR/settings.XXXXXX")" || return 1
	printf '%s\n' "$@" >"$temporary" && save_file "$destination" "$mode" "$temporary"
	result=$?
	rm -f "$temporary"
	return "$result"
}

die()
{
	printf 'esp32-config: %s\n' "$*" >&2
	exit 1
}

warn()
{
	printf 'esp32-config: %s\n' "$*" >&2
}

have()
{
	command -v "$1" >/dev/null 2>&1
}

sanitize_output()
{
	local source="$1" destination="$2" escape
	escape="$(printf '\033')"
	LC_ALL=C sed "s/${escape}\\[[0-9;?]*[ -\/]*[@-~]//g; s/\r$//" "$source" |
		LC_ALL=C tr -cd '\011\012\040-\176' >"$destination"
}

require_root()
{
	[ "$(id -u)" -eq 0 ] || die "this operation must be run as root"
}

ui_prepare_terminal()
{
	local size rows columns
	TERM="${TERM:-vt100}"
	[ "$TERM" = dumb ] && TERM=vt100
	size="$(stty size 2>/dev/null || true)"
	rows="${size%% *}"
	columns="${size#* }"
	case "$rows" in ''|0|*[!0-9]*) rows=24 ;; esac
	case "$columns" in ''|0|*[!0-9]*) columns=80 ;; esac
	LINES="${LINES:-$rows}"
	COLUMNS="${COLUMNS:-$columns}"
	LC_ALL=C
	LANG=C
	NCURSES_NO_UTF8_ACS=1
	export TERM LINES COLUMNS LC_ALL LANG NCURSES_NO_UTF8_ACS
}

ui_dialog()
{
	dialog --ascii-lines --no-shadow --backtitle "$BACKTITLE" "$@"
}

ui_menu()
{
	local title="$1" prompt="$2" cancel_label="$3"
	shift 3
	ui_dialog --stdout --title "$title" --cancel-label "$cancel_label" \
		--menu "$prompt" "$WT_HEIGHT" "$WT_WIDTH" "$WT_MENU_HEIGHT" "$@"
}

ui_input()
{
	local title="$1" prompt="$2" initial="${3:-}"
	ui_dialog --stdout --title "$title" --cancel-label Back \
		--inputbox "$prompt" 10 70 "$initial"
}

ui_password()
{
	local title="$1" prompt="$2"
	ui_dialog --stdout --insecure --title "$title" --cancel-label Back \
		--passwordbox "$prompt" 10 70
}

ui_yesno()
{
	local title="$1" prompt="$2"
	ui_dialog --title "$title" --yesno "$prompt" 8 68
}

ui_msg()
{
	local title="$1" message="$2"
	ui_dialog --title "$title" --msgbox "$message" 10 70
}

ui_error()
{
	ui_dialog --title 'Error' --msgbox "$1" 9 68
}

ui_textbox()
{
	local title="$1" file="$2"
	ui_dialog --title "$title" --exit-label Back --textbox "$file" 20 74
}

ui_show_command()
{
	local title="$1" output clean result
	shift
	output="$(mktemp "${RUN_DIR}/dialog.XXXXXX")" || return 1
	clean="${output}.clean"
	( "$@" ) >"$output" 2>&1
	result=$?
	sanitize_output "$output" "$clean"
	if [ ! -s "$clean" ]; then
		printf '%s\n' 'No information was returned.' >"$clean"
	fi
	if [ "$result" -ne 0 ]; then
		printf '\nThe operation did not complete (error %s).\n' "$result" >>"$clean"
	fi
	ui_textbox "$title" "$clean"
	rm -f "$output" "$clean"
	return "$result"
}

ui_run_action()
{
	local title="$1" busy="$2" success="$3" output clean result
	shift 3
	output="$(mktemp "${RUN_DIR}/action.XXXXXX")" || return 1
	clean="${output}.clean"
	ui_dialog --title "$title" --infobox "$busy" 6 62
	( "$@" ) >"$output" 2>&1
	result=$?
	sanitize_output "$output" "$clean"
	if [ "$result" -eq 0 ]; then
		UI_NOTICE="$success"
	else
		UI_NOTICE=''
		{
			printf '%s\n\n' 'The operation could not be completed.'
			[ -s "$clean" ] && cat "$clean"
		} >"${clean}.message"
		mv "${clean}.message" "$clean"
		ui_textbox "$title - error" "$clean"
	fi
	rm -f "$output" "$clean"
	return "$result"
}

interface_feature()
{
	grep -qx "$1=1" "${ESP32_CONFIG_FEATURES_FILE:-$CONFIG_ROOT/usr/share/esp32-config/kernel-features}" 2>/dev/null
}

cap_persist()
{
	if [ -n "$CONFIG_ROOT" ]; then
		[ -d "$CONFIG_ROOT/persist/etc" ]
	else
		mountpoint -q /persist
	fi
}

cap_wifi()
{
	have wpa_supplicant && have wpa_passphrase
}

cap_radio()
{
	[ "$SOC" = s31 ] && [ -x "$CONFIG_ROOT/etc/init.d/S00s31-radio" ]
}

cap_s31_overlay()
{
	[ "$SOC" = s31 ] && have s31-overlay
}

cap_usb_gadget()
{
	[ "$SOC" = s31 ] && interface_feature usb_gadget
}

cap_esp32_dt()
{
	have esp32-dt
}

cap_esp32_overlay()
{
	have esp32-overlay && [ -d "${ESP32_OVERLAY_DIR:-$CONFIG_ROOT/usr/lib/esp32-overlays}" ]
}

cap_tzdata()
{
	[ -d "${ESP32_CONFIG_ZONEINFO_DIR:-$CONFIG_ROOT/usr/share/zoneinfo}" ]
}

cap_ntpd()
{
	[ -x "$CONFIG_ROOT/etc/init.d/S47ntpd" ]
}

cap_network()
{
	[ -x "$CONFIG_ROOT/etc/init.d/S40network" ]
}

cap_userapp()
{
	[ -x "$CONFIG_ROOT/etc/init.d/S95userapp" ]
}

cap_zram()
{
	local sys="${ESP32_CONFIG_SYS_DIR:-$CONFIG_ROOT/sys}"
	[ -b "$CONFIG_ROOT/dev/zram0" ] || [ -d "$sys/block/zram0" ]
}
