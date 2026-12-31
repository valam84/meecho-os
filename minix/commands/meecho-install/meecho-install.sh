#!/bin/sh
# meecho-install - put the system on a disk of this PC, to start from there.
#
#	meecho-install [-y disk]	-y: no questions, all of the disk
#
# Takes the whole disk, or puts a newer version on one that has MEECHO, where
# the user's files stay (meecho-update).  What it installs is a file system the
# boot loader brought along (/dev/boot; releasetools/amd64_diskimage.sh makes it,
# and the menu entry "Install MEECHO on this computer" loads it): one version of
# the system, laid out as releasetools/amd64_systemproto.py says, and GRUB.
#
# The disk, by parttab(8):
#	p0	GRUB's second stage, for a BIOS
#	p1	the EFI system partition: GRUB for UEFI, and nothing else
#	p2	/boot: every version's kernel, boot archive; GRUB's menu.  The old MFS,
#		V3, for GRUB reads that; and so can the running system.
#	p3	the root, MFS V4
#
# The boot loader goes on last, so that a disk whose installation was cut
# short does not start half a system.
PATH=/sbin:/usr/sbin:/bin:/usr/bin
export PATH
T=/tmp/install
disk=
mounted=
# Nobody has set this yet when the start-up script runs us.
umask 022

leave()
{
	for m in $mounted
	do umount $m >/dev/null 2>&1
	done
	exit $1
}

die()
{
	echo
	echo "The installation failed: $1"
	[ -z "$2" ] || echo "$2"
	leave 1
}

# mnt DEVICE NAME [-r]
mnt()
{
	mkdir -p $T/$2
	mount $3 $1 $T/$2 >/dev/null || die "cannot mount $1"
	mounted="$T/$2 $mounted"
}

unmnt()
{
	umount $T/$1 >/dev/null || die "cannot unmount $T/$1"
	left=
	for m in $mounted
	do [ $m = $T/$1 ] || left="$left $m"
	done
	mounted=$left
}

trap 'echo; echo "Interrupted."; leave 1' INT TERM

yes=
if [ "$1" = -y ] && [ $# -eq 2 ]
then	yes=1
	disk=$2
elif [ $# -ne 0 ]
then	echo "usage: meecho-install [-y disk]" >&2
	exit 2
fi

echo
echo "Installing MEECHO on this computer"
echo
if ! sysenv bootmod >/dev/null
then
	echo "This start of the system did not bring what is to be installed."
	echo "Restart from the USB stick and choose \"Install MEECHO on this"
	echo "computer\" in its menu."
	exit 1
fi
mnt /dev/boot new -r
new=$T/new
v=`ls $new/system`
[ -f $new/system/$v/boot/kernel ] || die "the USB stick is damaged"
# This system is small; what else it takes, the new one has.
PATH=$PATH:$new/system/$v/bin:$new/system/$v/sbin
PATH=$PATH:$new/system/$v/usr/bin:$new/system/$v/usr/sbin

disks=`parttab list` || {
	diskstart >/dev/null
	# What the drivers have to say reaches the screen a little later, and
	# is not to land in the list.
	sleep 1
	disks=`parttab list` ||
		die "this computer has no disk that MEECHO knows" \
		    "SATA and NVMe disks work; disks behind RAID (Intel RST) do not."
}

if [ -z "$disk" ]
then
	echo "The disks of this computer:"
	echo
	n=0
	for d in $disks
	do
		n=$((n + 1))
		echo " $n)  `parttab show $d`"
		echo
	done
	while [ -z "$disk" ]
	do
		printf "Which disk is for MEECHO? Its number, or q to leave: "
		read answer || leave 1
		case "$answer" in
		q|Q)	echo "Nothing was changed."
			leave 1 ;;
		esac
		n=0
		for d in $disks
		do
			n=$((n + 1))
			[ "$answer" != $n ] || disk=$d
		done
	done
fi
why=`parttab check $disk 2>&1` || die "${why#parttab: }" "Nothing was changed."

# A disk that has MEECHO can keep what is the user's.
old=
[ -n "$yes" ] || case "`parttab show $disk`" in
*"MEECHO, system"*)	old=1 ;;
esac
while [ -n "$old" ]
do
	echo
	echo "This disk has MEECHO already:"
	echo
	echo " u)  update it; your files and settings stay"
	echo " e)  erase everything on the disk and install MEECHO anew"
	echo
	printf "Update or erase? u or e, or q to leave: "
	read answer || leave 1
	case "$answer" in
	u|U)	break ;;
	e|E)	old= ;;
	q|Q)	echo "Nothing was changed."
		leave 1 ;;
	esac
done
if [ -n "$old" ]
then
	echo
	fsck_mfs -p ${disk}p3 >/dev/null ||
		die "the system on this disk is damaged"
	mnt ${disk}p3 root
	[ -h $T/root/system/now ] ||
		die "the MEECHO on this disk is too old to be updated" \
		    "It can only be erased and installed anew."
	meecho-update install $new/system $T/root ${disk}p2 ||
		die "the system on the disk is as it was"
	unmnt root
	diskctl $disk flush >/dev/null 2>&1
	echo
	echo "MEECHO is updated.  If the new version does not come up, the start"
	echo "after that is the old one again."
	echo "Take the USB stick out and press Enter to restart."
	read answer
	unmnt new
	reboot
	sleep 60
fi

if [ -z "$yes" ]
then
	echo
	echo "EVERYTHING on this disk will be erased, other systems too:"
	echo
	echo "     `parttab show $disk`"
	echo
	printf "Type yes to erase it and install MEECHO: "
	read answer
	if [ "$answer" != yes ]
	then	echo "Nothing was changed."
		leave 1
	fi
fi

echo
echo "[1/5] Dividing the disk"
id=`parttab write $disk` || die "the disk could not be divided"
root=`parttab find $id` || die "the new partitions are not there"
[ "$root" = ${disk}p3 ] || die "$root has the number of the new system"

echo "[2/5] Making the file systems"
# A file for every 16 KB, and no more than two million: the default is made
# for small disks, and on a large one would write gigabytes of nothing.
mkfs.mfs -B 4096 ${disk}p2 || die "no file system on ${disk}p2"
mkfs.mfs -4 -B 4096 -i `parttab inodes $root` $root ||
	die "no file system on $root"

echo "[3/5] Copying the system"
mnt $root root
mnt ${disk}p2 boot
skel=$new/system/$v/skel
for f in $skel/* $skel/.[!.]*
do
	[ -e "$f" ] || [ -h "$f" ] || continue
	cp -RpP "$f" $T/root/ || die "copying ${f#$skel} failed"
done
cp -RpP $new/system $T/root/ && ln -s $v $T/root/system/now ||
	die "copying the system failed"
# mkfs.mfs leaves the top open to everybody.
chmod 755 $T/root $T/boot
mkdir -p $T/boot/meecho $T/boot/grub
cp -Rp $new/system/$v/boot $T/boot/meecho/$v ||
	die "copying the kernel failed"
sed "s/@ROOTID@/$id/" $new/loader/grub.cfg >$T/boot/grub/grub.cfg &&
	meecho-update state $T/boot $v || die "writing the boot menu failed"
sync
unmnt root
unmnt boot

echo "[4/5] Reading it back"
# Unmounting has emptied the caches: this comes from the disk.
mnt $root root -r
mnt ${disk}p2 boot -r
bad=`treecmp $new/system $T/root/system; treecmp $skel $T/root
	treecmp $new/system/$v/boot $T/boot/meecho/$v` || :
[ -z "$bad" ] || {
	echo "$bad"
	die "these files are not what was written" "The disk may be failing."
}
unmnt root
unmnt boot

echo "[5/5] Making the disk start"
loader=$new/loader
dd if=$loader/esp.img of=${disk}p1 bs=64k 2>/dev/null &&
    dd if=$loader/core.img of=${disk}p0 bs=64k 2>/dev/null &&
    sync &&
    dd if=$loader/boot.img of=$disk bs=440 count=1 conv=notrunc 2>/dev/null ||
	die "the boot loader could not be written"
sync
diskctl $disk flush >/dev/null 2>&1

echo
echo "MEECHO is on the disk."
if [ -z "$yes" ]
then
	echo "Take the USB stick out and press Enter to restart."
	read answer
	unmnt new
	reboot
	# The restart takes this script with it; no login in the meantime.
	sleep 60
fi
leave 0
