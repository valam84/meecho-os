#!/bin/sh
# diskstart - the disks of a PC: a driver for every kind of controller that has
# one.  The ramdisk's rc runs it when the root is on a disk, meecho-install when
# a system started from a USB stick is told to leave the stick.
#
# SATA is tried first, then NVMe, then virtio.  The first controller that has
# a disk is /dev/c0d0 and on, the second /dev/c1d0 and on; one with nothing on
# it does not count.  Boot argument: blkdrv=NAME, this driver only.
#
# Says no (1) when there is no disk.
PATH=/sbin:/usr/sbin:/bin:/usr/bin

blkdrv="`sysenv blkdrv`" || blkdrv="ahci nvme virtio_blk"
c=0
for drv in $blkdrv
do
	[ $c -lt 2 ] && [ -x /service/$drv ] || continue
	# -c: a copy in memory, for the root it came from will be covered.
	minix-service -c up /service/$drv -dev /dev/c${c}d0 \
	    -label ${drv}_0 -args instance=0 2>/dev/null || continue
	found=
	for d in 0 1 2 3 4 5 6 7
	do
		dd if=/dev/c${c}d$d of=/dev/null bs=4096 count=1 \
		    2>/dev/null || continue
		found="$found /dev/c${c}d$d"
	done
	if [ -z "$found" ]
	then	minix-service down ${drv}_0
		continue
	fi
	echo "Disks, by $drv:$found"
	c=$((c + 1))
done
[ $c -gt 0 ]
