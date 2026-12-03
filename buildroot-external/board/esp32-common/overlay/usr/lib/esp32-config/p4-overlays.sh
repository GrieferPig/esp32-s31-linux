#!/bin/sh
# ESP32-P4 DT overlay configurator UI driven by esp32-overlay metadata.

p4_overlay_set_label()
{
	case "$1" in
		uart1) P4_OV_LABEL='UART 1' ;;
		uart2) P4_OV_LABEL='UART 2' ;;
		uart3) P4_OV_LABEL='UART 3' ;;
		uart4) P4_OV_LABEL='UART 4' ;;
		gpspi2) P4_OV_LABEL='SPI 2 controller' ;;
		gpspi3) P4_OV_LABEL='SPI 3 controller' ;;
		i2c0) P4_OV_LABEL='I2C 0 controller' ;;
		lp-i2c) P4_OV_LABEL='LP I2C controller' ;;
		lp-uart) P4_OV_LABEL='LP UART' ;;
		lp-spi) P4_OV_LABEL='LP SPI controller' ;;
		i2s1) P4_OV_LABEL='I2S 1 audio' ;;
		i2s2) P4_OV_LABEL='I2S 2 audio' ;;
		parlio) P4_OV_LABEL='Parallel IO (PARLIO)' ;;
		timers) P4_OV_LABEL='GP Timers (0 & 1)' ;;
		watchdogs) P4_OV_LABEL='MWDT Watchdogs (0 & 1)' ;;
		twai0) P4_OV_LABEL='CAN / TWAI 0' ;;
		twai1) P4_OV_LABEL='CAN / TWAI 1' ;;
		twai2) P4_OV_LABEL='CAN / TWAI 2' ;;
		framebuffer) P4_OV_LABEL='DSI Framebuffer' ;;
		*) P4_OV_LABEL="$1" ;;
	esac
}

p4_overlay_label()
{
	p4_overlay_set_label "$1"
	printf '%s' "$P4_OV_LABEL"
}

p4_overlay_param_label()
{
	case "$1" in
		clock-frequency) printf 'Clock frequency (Hz)' ;;
		*) printf '%s' "$1" ;;
	esac
}

p4_overlay_commit()
{
	local name="$1" enabled="$2" draft="$3"
	local pkey pval tab
	if [ "$enabled" = 0 ]; then
		esp32-overlay remove "$name"
		return
	fi
	set -- "$name"
	tab="$(printf '\t')"
	while IFS="$tab" read -r pkey pval _; do
		[ -n "$pkey" ] || continue
		set -- "$@" "$pkey=$pval"
	done <"$draft"
	esp32-overlay apply "$@"
}

p4_overlay_edit()
{
	local name="$1" directory metadata draft active persisted enabled title state
	local gpio_claims resources choice selected label tab
	local kind pkey pdef pcur psav pchoices val opts item oldifs

	directory="$(mktemp -d "$RUN_DIR/p4ov.XXXXXX")" || return 1
	metadata="$directory/metadata"
	draft="$directory/draft"
	if ! esp32-overlay inspect "$name" >"$metadata" 2>"$directory/error"; then
		ui_error "$(cat "$directory/error")"
		rm -rf "$directory"
		return 1
	fi

	active="$(awk -F '\t' '$1=="active" {print $2}' "$metadata")"
	persisted="$(awk -F '\t' '$1=="persisted" {print $2}' "$metadata")"
	gpio_claims="$(awk -F '\t' '$1=="gpio_claims" {print $2}' "$metadata")"
	resources="$(awk -F '\t' '$1=="resources" {print $2}' "$metadata")"

	tab="$(printf '\t')"
	: >"$draft"
	while IFS="$tab" read -r kind pkey pdef pcur psav pchoices; do
		[ "$kind" = parameter ] || continue
		val="$pdef"
		if [ "$active" = 1 ] && [ "$pcur" != - ]; then
			val="$pcur"
		elif [ "$psav" != - ]; then
			val="$psav"
		fi
		printf '%s\t%s\t%s\n' "$pkey" "$val" "$pchoices" >>"$draft"
	done <"$metadata"

	enabled=0
	[ "$active" = 1 ] || [ "$persisted" = 1 ] && enabled=1
	title="$(p4_overlay_label "$name")"

	while :; do
		state="Runtime: $([ "$active" = 1 ] && printf Enabled || printf Disabled); On boot: $([ "$persisted" = 1 ] && printf Enabled || printf Disabled)"
		[ "$gpio_claims" = - ] || state="$state\nGPIO pins claimed: $gpio_claims"
		[ "$resources" = - ] || state="$state\nExclusive resource: $resources"
		state="$state\nChoose settings, then select Save and apply."

		label=$([ "$enabled" = 1 ] && printf Enabled || printf Disabled)
		set -- enabled "State: $label"
		if [ "$enabled" = 1 ]; then
			while IFS="$tab" read -r pkey pval pchoices; do
				[ -n "$pkey" ] || continue
				set -- "$@" "param:$pkey" "$(p4_overlay_param_label "$pkey"): $pval"
			done <"$draft"
		fi

		choice="$(ui_dialog --stdout --title "$title" --cancel-label Back \
			--menu "$state" 20 76 10 "$@" save 'Save and apply')" || break
		case "$choice" in
			enabled)
				selected="$(ui_dialog --stdout --title "$title" --cancel-label Back \
					--default-item "$enabled" \
					--menu 'Enable peripheral (applied now & on boot):' 12 60 2 \
					1 'Enabled' 0 'Disabled')" || continue
				enabled="$selected"
				;;
			param:*)
				pkey="${choice#param:}"
				pchoices="$(awk -F '\t' -v k="$pkey" '$1==k {print $3; exit}' "$draft")"
				pval="$(awk -F '\t' -v k="$pkey" '$1==k {print $2; exit}' "$draft")"
				set --
				oldifs="$IFS"
				IFS=','
				for item in $pchoices; do
					[ -n "$item" ] || continue
					set -- "$@" "$item" "$pkey = $item"
				done
				IFS="$oldifs"
				[ "$#" -gt 0 ] || continue
				selected="$(ui_dialog --stdout --title "$title" --cancel-label Back \
					--default-item "$pval" \
					--menu "Select $pkey:" 15 60 8 "$@")" || continue
				awk -F '\t' -v k="$pkey" -v v="$selected" 'BEGIN {OFS="\t"} $1==k {$2=v} {print}' \
					"$draft" >"${draft}.new" && mv "${draft}.new" "$draft"
				;;
			save)
				if ui_run_action "$title" 'Applying DT overlay...' "$title updated." \
					p4_overlay_commit "$name" "$enabled" "$draft"; then
					break
				fi
				;;
		esac
	done

	rm -rf "$directory"
}
