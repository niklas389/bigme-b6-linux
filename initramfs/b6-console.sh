#!/bin/sh
# Runs inside einkterm on the e-ink panel at boot (started by /init): shows the init messages
# once init is ready (or after 30 s), then a shell. einkterm restarts it when the shell exits.
echo "Bigme B6 Linux - kernel $(uname -r)"
echo
i=0
while [ ! -e /run/b6-ready ] && [ $i -lt 30 ]; do sleep 1; i=$((i+1)); done
dmesg | grep -o 'b6-init: .*'
echo
echo "Rescue: hold power 3 s -> reboot to fastboot"
echo "Keys:   Esc Tab Up Down Ctrl-C (soft keys, left to right)"
echo
exec /bin/sh
