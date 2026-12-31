#!/bin/sh
# screen: which driver has the screen.
#
#	screen radeon	the graphics card, in the panel's own resolution; if
#			Enter is not pressed within 20 seconds the old screen
#			comes back, for whoever sees nothing
#	screen radeon lb	the same, with the card's whole line buffer: if the
#			picture flickers or comes in stripes
#	screen radeon small	the graphics card in the firmware's size, which is
#			stretched as before: coarse, but frames come in step
#	screen fw	the frame the firmware left (/service/fb), as at boot
#
# The console's text goes along either way.  A driver that starts draws that and
# then the kernel's messages, so what this script says waits a second to stay at
# the bottom.
fw()
{
	[ ! -e /proc/service/radeon_fb ] || minix-service down radeon_fb
	while [ -e /proc/service/radeon_fb ]
	do	sleep 1
	done
	[ -e /proc/service/fb ] ||
	    minix-service up /service/fb -dev /dev/fb0 -args "card=0 kmess=2"
	sleep 1
}

case "$1" in
fw)
	fw
	;;
radeon)
	how=
	case "$2" in
	lb)	how=" lb=1" ;;
	small)	how=" native=0" ;;
	esac
	if [ -e /proc/service/radeon_fb ]
	then	[ -n "$2" ] || exit 0
		fw
	fi
	[ -e /proc/service/pci ] || minix-service up /service/pci -dev /dev/pci
	rm -f /tmp/screen.keep
	[ ! -e /proc/service/fb ] || minix-service down fb
	while [ -e /proc/service/fb ]
	do	sleep 1
	done
	if ! minix-service up /service/radeon_fb -dev /dev/fb0 \
	    -args "card=0 kmess=2$how"
	then
		fw
		echo "screen: the graphics card is not used"
		exit 1
	fi
	(
		sleep 20
		[ -e /tmp/screen.keep ] || {
			fw
			echo
			echo "screen: nobody pressed Enter, press it now"
		}
	) &
	sleep 1
	echo
	echo "screen: press Enter to keep this one (20 seconds)"
	read answer
	if [ -e /proc/service/radeon_fb ]
	then	: > /tmp/screen.keep
		echo "screen: kept"
	else	echo "screen: too late, the old one is back"
	fi
	;;
*)
	echo "usage: screen radeon [lb | small] | fw" >&2
	exit 1
	;;
esac
