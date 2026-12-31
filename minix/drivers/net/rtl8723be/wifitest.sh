#!/bin/sh
# What the RTL8723BE hears, on one screen: every network in range, once.
# The card only listens. No name, no password, nothing is sent on the air
# and nothing is written to any disk. The argument is for how many seconds.

secs=${1:-10}
printf '\033[H\033[J'
[ -e /proc/service/pci ] || minix-service up /service/pci -dev /dev/pci
if minix-service -f up /service/rtl8723be 2>/dev/null
then
	sleep "$secs"
	minix-service down rtl8723be
	while [ -e /proc/service/rtl8723be ]
	do	sleep 1
	done
else	echo "wifitest: the service did not start"
fi
sleep 1
echo "wifitest: the end"
