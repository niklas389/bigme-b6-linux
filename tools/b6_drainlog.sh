#!/bin/sh
# b6_drainlog.sh: battery discharge log on the B6 (mainline gauge validation, docs/battery-gauge.md).
# Runs on the device. Every INTERVAL s one line to LOG (written and synced, so it survives a power loss):
#   epoch uptime status capacity voltage_uV current_uA charge_now_uAh temp_0.1C
# Below CUTOFF uV for 3 samples in a row while discharging (stock shutdown point 3.40 V): stops the e-ink
# service (no panel update during the power-off), logs "cutoff", syncs and powers off.
# Overrides (tests): B6_PS (power supply dir), B6_LOG, B6_INTERVAL, B6_CUTOFF, B6_POWEROFF, B6_STOP, B6_COUNT.
PS=${B6_PS:-/sys/class/power_supply/battery}
LOG=${B6_LOG:-/var/log/b6-drain.log}
INTERVAL=${B6_INTERVAL:-60}
CUTOFF=${B6_CUTOFF:-3400000}
POWEROFF=${B6_POWEROFF:-poweroff}
STOP=${B6_STOP:-rc-service einkd stop}
COUNT=${B6_COUNT:-0}          # 0 = until cutoff
rd() { cat "$PS/$1" 2>/dev/null || echo -; }
low=0; n=0
echo "# start $(date +%s) interval $INTERVAL cutoff $CUTOFF" >> "$LOG"
while :; do
	st=$(rd status); v=$(rd voltage_now)
	echo "$(date +%s) $(cut -d' ' -f1 /proc/uptime) $st $(rd capacity) $v $(rd current_now) $(rd charge_now) $(rd temp)" >> "$LOG"
	sync
	if [ "$st" = Discharging ] && [ "$v" != - ] && [ "$v" -lt "$CUTOFF" ]; then
		low=$((low + 1))
	else
		low=0
	fi
	if [ $low -ge 3 ]; then
		sh -c "$STOP" > /dev/null 2>&1
		echo "# cutoff $(date +%s) voltage $v" >> "$LOG"
		sync
		sh -c "$POWEROFF"
		exit 0
	fi
	n=$((n + 1))
	[ "$COUNT" -gt 0 ] && [ $n -ge "$COUNT" ] && exit 0
	sleep "$INTERVAL"
done
