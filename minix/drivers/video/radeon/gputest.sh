#!/bin/sh
# What the radeon service finds and tries on this machine, on one screen.
# Nothing is written to any disk.  With an argument, only what it names:
# gputest report, gputest flip=6, gputest dma=1, gputest irq=1.

case "$1" in
"")	args="flip=6 dma=1 irq=1" ;;
report)	args="flip=0" ;;
*)	args="$*" ;;
esac

printf '\033[H\033[J'
if [ -e /proc/service/radeon_fb ]
then	echo "gputest: the card has the screen; first: screen fw"
	exit 1
fi
[ -e /proc/service/pci ] || minix-service up /service/pci -dev /dev/pci
minix-service -f up /service/radeon -args "$args" 2>/dev/null
while [ -e /proc/service/radeon ]
do	sleep 1
done
sleep 1
echo "gputest: the end"
