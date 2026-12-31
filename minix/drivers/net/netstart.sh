#!/bin/sh
# netstart - the wired network of a PC: a driver for every network card it
# has, the stack, and an address for each from DHCP.
#
# Which driver a card needs is not written here: the driver's own lines in
# /etc/system.conf.d ("pci device 10ec:8136;") say which cards it is allowed
# to touch, and /proc/pci says which cards there are.  A new driver is a new
# name in the list below, no more.
#
# The rc of either root runs this once; boot arguments:
#	net=0		do nothing
#	netdrv=NAME	this driver instead of looking
#	netaddr=ADDR	this address (10.0.0.2/24) instead of DHCP, for the
#			first card
#
# DHCP is asked in the background, so a cable that is not plugged in costs
# the boot nothing and an address arrives whenever the cable does.
PATH=/sbin:/usr/sbin:/bin:/usr/bin
conf=/etc/system.conf.d

[ "`sysenv net`" != 0 ] || exit 0

# How many cards of driver $1 there are.
count()
{
	total=0
	while read pci device id rest
	do
		[ "$pci $device" = "pci device" ] || continue
		n=`grep -ci "^[^ ]* [^ ]* ${id%;}:" /proc/pci`
		total=$((total + n))
	done < $conf/$1
	echo $total
}

started=
start()
{
	if minix-service up /service/$1 -label $1_$2 -args instance=$2
	then	started="$started $1_$2"
	else	echo "WARNING: the network driver $1 did not start"
	fi
}

if sysenv netdrv >/dev/null
then
	start `sysenv netdrv` 0
else
	for drv in e1000 rtl8139 rtl8169 virtio_net
	do
		[ -x /service/$drv ] && [ -r $conf/$drv ] || continue
		cards=`count $drv`
		i=0
		while [ $i -lt $cards ]
		do
			start $drv $i
			i=$((i + 1))
		done
	done
fi

# The stack runs without a card too: programs on this machine talk to each
# other through 127.0.0.1.
minix-service up /service/lwip -dev /dev/bpf || {
	echo "WARNING: no network stack"
	exit 1
}
ifconfig lo0 inet 127.0.0.1 up 2>/dev/null
[ -n "$started" ] || exit 0

# An interface appears when the stack has heard from its driver.
set -- $started
wanted=$#
for t in 1 2 3 4 5
do
	netif=
	n=0
	for i in `ifconfig -l 2>/dev/null`
	do
		[ "$i" != lo0 ] || continue
		netif="$netif $i"
		n=$((n + 1))
	done
	[ $n -lt $wanted ] || break
	sleep 1
done
if [ -z "$netif" ]
then
	echo "WARNING: no interface from$started"
	exit 1
fi
echo "Network:$netif (by$started)"

set -- $netif
if sysenv netaddr >/dev/null
then
	ifconfig $1 inet `sysenv netaddr` up
	shift
fi
[ $# -gt 0 ] || exit 0
for i
do	ifconfig $i up
done
# Told of one interface as an argument, dhcpcd ends when that goes, which it
# does for a moment when the driver is started anew.  With -z it waits.
dhcpcd -q -b -z "$*" >/dev/null 2>&1 || echo "WARNING: no DHCP client"
