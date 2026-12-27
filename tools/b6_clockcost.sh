#!/bin/sh
# b6_clockcost.sh [-n N] [-p SECONDS] PHASE...: what one minute wake of the sleep-screen clock costs (runs on the
# reader, on battery, as root; docs/power-mainline.md "Clock wake"). Charge from the coulomb counter, per phase:
#   floor    two sleeps of 6 x SECONDS: the current asleep, taken off in the other phases
#   plain    N sleeps of SECONDS, nothing done while awake: the kernel's suspend and resume
#   idle     the same with 1 s awake after every wake: the current awake and idle
#   draw     the same with "einkctl sleep-clock" after every wake: + einkd and the panel update
#   real     b6-suspend itself with a clock whose minute lasts SECONDS
# DOTS=1 / 0: einkd's EINKD_CLOCK_DOTS (DU / 16-grey update of the changed pixels).
# einkd runs with a faked clock (EINKD_CLOCK_FILE, drop-in in /run) for the time of the test and is restarted
# before and after it. Log: $OUT (default /root/clockcost.log). Do not touch the reader meanwhile.
N=10; P=10
while getopts n:p: o; do case $o in n) N=$OPTARG ;; p) P=$OPTARG ;; *) exit 2 ;; esac; done
shift $((OPTIND - 1))
OUT=${OUT:-/root/clockcost.log}
R=/run/b6-clockcost
CC=/sys/class/power_supply/battery/charge_counter
ALARM=/sys/class/rtc/rtc0/wakealarm
DROP=/run/systemd/system/einkd.service.d
[ "$(cat /sys/class/power_supply/mt6370-charger/online)" = 0 ] || { echo "unplug USB first" >&2; exit 1; }
rm -rf $R; mkdir -p $R $DROP
exec >> "$OUT" 2>&1
echo "== $(date +'%F %T') $(uname -v | cut -d' ' -f1-8) b6-base $(dpkg-query -W -f '${Version}' b6-base) n $N p $P: $*"

# the clock whose minute lasts P seconds of /proc/uptime; stands in for date(1) in b6-suspend
cat > $R/date <<D
#!/bin/sh
read -r up _ < /proc/uptime; up=\${up%.*}; m=\$((up / $P))
case \$1 in
+%S) echo \$((60 - $P + up % $P)) ;;
+%H%M)
	read -r last n < $R/last
	if [ \$last != \$m ]; then
		echo \$((m * 60)) > $R/now
		n=\$((n + 1)); echo "\$m \$n" > $R/last
		read -r c < $CC; read -r u _ < /proc/uptime
		[ -x /usr/local/bin/b6-clocksleep ] || echo "\$u \$c" >> $R/ticks
		[ \$n -gt $N ] && [ ! -x /usr/local/bin/b6-clocksleep ] && : > /run/b6-suspend.cancel
	fi
	echo \$m ;;
esac
D
chmod +x $R/date
echo 0 > $R/now
printf '[Service]\nEnvironment=EINKD_CLOCK_FILE=%s EINKD_CLOCK_DOTS=%s\n' $R/now "${DOTS:-0}" > $DROP/clockcost.conf
systemctl daemon-reload
systemctl restart einkd; sleep 6
st=$(/usr/local/bin/b6light status 2> /dev/null)
finish() {
	rm -f $DROP/clockcost.conf; systemctl daemon-reload
	echo 1 > /sys/power/sync_on_suspend; echo 0 > $ALARM
	rm -f /run/b6-screen.off /run/b6-suspend.clock /run/b6-suspend.cancel
	einkctl resume > /dev/null 2>&1
	systemctl restart einkd
	case $st in cold*) set -- $st; /usr/local/bin/b6light -t set "$2" "$4" > /dev/null 2>&1 ;; esac
	[ "$wifi" = 1 ] && systemctl start b6-wifi.service
	echo "== end $(date +%T)"; sync
}
trap finish EXIT
wifi=0; systemctl -q is-active b6-wifi.service && { wifi=1; systemctl stop b6-wifi.service; }
/usr/local/bin/b6light -t off > /dev/null 2>&1
off() { einkctl sleep clock > /dev/null 2>&1; : > /run/b6-screen.off; echo x > /run/b6-suspend.clock; }
off
sleep 3
now() { read -r u _ < /proc/uptime; read -r c < $CC; }
cpu() { for f in /proc/[0-9]*/stat; do { read -r l < $f; } 2> /dev/null && echo "$l"; done | sed 's/^\([0-9]*\) (\(.*\)) /\1 \2|/' | awk -F'|' '{ split($2, a, " "); print $1 "|" a[12] + a[13] }' > "$1"; }
nap() { echo 0 > $ALARM; echo "+$1" > $ALARM; echo mem > /sys/power/state || echo "suspend refused"; }
echo 0 > /sys/power/sync_on_suspend
report() { # phase n u0 c0 u1 c1
	awk -v p="$1" -v n="$2" -v a="$3" -v c0="$4" -v b="$5" -v c1="$6" -v f="$(cat $R/floor 2> /dev/null)" 'BEGIN {
		s = b - a; q = c0 - c1; printf "%-6s %2d wakes %6.1f s %6d uAh %6.2f mA", p, n, s, q, q * 3.6 / s
		if (f != "") printf "  per wake %5.1f uAh", (q - f * s / 3.6) / n; print "" }'
}
for ph in "$@"; do
	i=0; now; u0=$u; c0=$c; cpu $R/cpu0
	case $ph in
	floor)
		nap 3; now; u0=$u; c0=$c
		nap $((6 * P)); nap $((6 * P)); now
		awk -v s="$u0" -v e="$u" -v a="$c0" -v b="$c" 'BEGIN { print (a - b) * 3.6 / (e - s) }' > $R/floor
		report floor 2 "$u0" "$c0" "$u" "$c" ;;
	plain|idle|draw)
		while [ $i -lt "$N" ]; do
			nap "$P"; i=$((i + 1))
			case $ph in
			idle) sleep 1 ;;
			draw) echo $((i * 60)) > $R/now; einkctl sleep-clock > /dev/null ;;
			esac
		done
		now; report $ph "$N" "$u0" "$c0" "$u" "$c" ;;
	real)
		rm -f $R/ticks; echo "0 0" > $R/last
		B6_CLOCK_PERIOD=$P B6_CLOCK_FAKE=$R/now B6_CLOCK_MAX=$N B6_CLOCK_TICKS=$R/ticks \
			B6_DATE=$R/date /usr/local/sbin/b6-suspend now
		now
		read -r u0 c0 < $R/ticks; read -r u1 c1 <<-T
			$(tail -1 $R/ticks)
		T
		report real $(($(wc -l < $R/ticks) - 1)) "$u0" "$c0" "$u1" "$c1"
		sleep 2; off; echo 0 > /sys/power/sync_on_suspend; sleep 2 ;;
	esac
	cpu $R/cpu1
	awk -F'|' 'NR == FNR { a[$1] = $2; next } { d = $2 - a[$1]; if (d > 2) print d, $1 }' $R/cpu0 $R/cpu1 | sort -rn | head -8 | sed 's/^/       cpu 10ms: /'
done
echo "-- kernel log of the last wakes"
journalctl -k --no-pager -o short-monotonic -n 160
