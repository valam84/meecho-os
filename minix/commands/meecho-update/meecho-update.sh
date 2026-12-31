#!/bin/sh
# meecho-update - another version of the system, with the way back to this one.
#
#	meecho-update			which versions there are
#	meecho-update file | https://...	put the version in this file in
#	meecho-update back		start the version before from now on
#
# For the system itself:
#	meecho-update started		by /etc/rc at its end: the system has come up
#	meecho-update install from root partition	by meecho-install, for a
#					disk that has a system already
#	meecho-update state boot version	by meecho-install, for a new one
#
# How the versions lie on the disk is said in releasetools/amd64_systemproto.py,
# and what the boot loader does with them in releasetools/amd64_diskimage.sh.  A
# version is put in beside the one that runs, which nothing here touches; the
# boot loader's file "state" is written last, so that an update cut short at
# any point leaves a disk that starts as before.  GRUB starts the new version
# once; only when that gets to the end of /etc/rc does it become the one that
# starts by itself ("started" below).
#
# /etc comes with the version, for the start-up scripts and the services'
# descriptions must fit it.  What the user has changed in it is carried over.
PATH=/sbin:/usr/sbin:/bin:/usr/bin:$PATH
export PATH
umask 022
root=
boot=/boot
bootdev=
open=

say()
{
	echo "$*"
	echo "`date '+%Y-%m-%d %H:%M:%S'` $*" >>$root/var/log/update.log
}

close_boot()
{
	[ -n "$open" ] || return 0
	open=
	umount $boot >/dev/null
}

die()
{
	echo "meecho-update: $1" >&2
	[ -z "$2" ] || echo "$2" >&2
	rm -rf $root/system/.new $root/system/.update.tgz
	close_boot
	exit 1
}

# The partition the boot loader reads.  It is mounted only while it is needed:
# it is the old MFS, which keeps no journal, so it is checked first.
open_boot()
{
	if [ -z "$bootdev" ]
	then
		id=`sysenv rootid` && [ -h /system/now ] && sysenv system >/dev/null &&
		    bootdev=`parttab find $id` ||
			die "this system was not started from its own disk"
		bootdev=${bootdev%p3}p2
	fi
	if [ "$1" != -r ]
	then	fsck_mfs -p $bootdev >/dev/null ||
			die "the partition with the kernels ($bootdev) is damaged"
	fi
	mount $1 $bootdev $boot >/dev/null ||
		die "cannot mount $bootdev" "Is another meecho-update at work?"
	open=1
	read_state
}

read_state()
{
	f=$boot/grub/state
	grep -q '^good=.' $f || f=$boot/grub/state2
	versions=`sed -n 's/^versions=//p' $f`
	good=`sed -n 's/^good=//p' $f`
	try=`sed -n 's/^try=//p' $f`
	tried=`sed -n 's/^tried=//p' $f`
	[ -n "$good" ] || die "the boot loader's file is damaged"
}

# write_state VERSIONS GOOD TRY
# In place: GRUB knows the file by its blocks, and all that counts is in one
# sector.  The second copy is for a disk that did not get even that one right.
write_state()
{
	for f in state2 state
	do
		awk -v versions="$1" -v good="$2" -v try="$3" 'BEGIN {
			s = "# GRUB Environment Block\nversions=" versions \
			    "\ngood=" good "\ntry=" try "\ntried=\n"
			while (length(s) < 1024)
				s = s "#"
			printf "%s", s
		}' | dd of=$boot/grub/$f bs=1024 conv=notrunc 2>/dev/null &&
		    sync && grep -q "^good=$2\$" $boot/grub/$f || die "cannot write to $bootdev"
	done
}

# carry_etc OLD NEW: into the /etc of the new version, what is different in the
# old one from what that came with.
carry_etc()
{
	(cd $1 && treecmp etc.dist etc) | while IFS= read -r f
	do
		[ -e "$1/$f" ] || [ -h "$1/$f" ] || rm -rf "$2/$f"
	done
	(cd $1 && treecmp etc etc.dist) | while IFS= read -r f
	do
		f=${f#etc.dist/}
		from=$1/etc/$f
		[ "$f" != etc.dist ] || continue
		if [ -d "$from" ] && [ ! -h "$from" ] && [ -d "$2/etc/$f" ]
		then	continue
		fi
		rm -rf "$2/etc/$f"
		cp -RpP "$from" "$2/etc/$f" || echo "$f" >>$2/etc.failed
		if [ -f "$1/etc.dist/$f" ] && [ -f "$2/etc.dist/$f" ] &&
		   ! cmp -s "$1/etc.dist/$f" "$2/etc.dist/$f"
		then
			case "$f" in
			*.db|passwd)	;;
			*)	say "/etc/$f stays as you changed it;" \
				    "the new one is /system/${2##*/}/etc.dist/$f"
			esac
		fi
	done
	[ ! -f $2/etc.failed ] || return 1

	# Accounts and groups that only the new version has: its services may
	# run as them.
	for f in group master.passwd
	do
		cmp -s $2/etc/$f $2/etc.dist/$f && continue
		awk -F: 'NR == FNR { have[$1] = 1; next } !($1 in have)' \
		    $2/etc/$f $2/etc.dist/$f >$2/added || return 1
		[ -s $2/added ] || continue
		cat $2/added >>$2/etc/$f
		[ $f = group ] || pwd_mkdb -p -d $2 $2/etc/$f || return 1
	done
	rm -f $2/added
}

# add VERSION OLD COMMAND: put a version in; COMMAND brings it to $1.
add()
{
	v=$1
	old=$2
	s=$root/system
	shift 2
	[ "$v" != "$old" ] || die "version $v is what this computer has"
	[ -d $s/$old/etc.dist ] || die "version $old is not whole"

	# One version beside the new one: the one that works.
	write_state "$old" $old ""
	for f in $boot/meecho/* $s/*
	do
		case "${f##*/}" in
		$old|now)	;;
		*)	rm -rf $f || die "cannot remove $f"
		esac
	done
	rm -rf $s/.new
	mkdir $s/.new || die "cannot write to the disk"

	echo "Putting in version $v"
	"$@" $s/.new || die "version $v could not be copied" \
	    "`df -h $s | sed -n '$s/  */ /gp'`"
	n=$s/.new/$v
	[ "`sed -n 1p $n/release`" = $v ] && [ -x $n/bin/sh ] &&
	    [ -f $n/boot/kernel ] && [ -f $n/boot/boot.mba ] ||
		die "version $v is not whole"
	[ "`sed -n 2p $n/release`" = amd64 ] ||
		die "version $v is for another kind of computer"
	carry_etc $s/$old $n || die "your changes in /etc could not be copied"
	mv $n $s/$v && rmdir $s/.new || die "cannot write to the disk"

	# Directories, and links to them, that the root did not have.
	(cd $s/$v/skel && treecmp . $root/.) | while IFS= read -r f
	do
		f=${f#$root/./}
		[ -e "$root/$f" ] || [ -h "$root/$f" ] ||
			cp -RpP "$s/$v/skel/$f" "$root/$f"
	done

	cp -Rp $s/$v/boot $boot/meecho/$v || die "the kernel could not be copied"
	sync
	# From the disk, not from what is still in memory.
	close_boot
	open_boot
	treecmp $s/$v/boot $boot/meecho/$v >/dev/null ||
		die "the kernel on $bootdev is not what was written" \
		    "The disk may be failing."
	write_state "$v $old" $old $v
	close_boot
	say "Version $v is in, beside $old."
}

unpack()
{
	tar -xpzf "$file" -C $1 && sync
}

copy()
{
	cp -RpP $from/$v $1/ && sync
}

trap 'echo; die "interrupted; the system on the disk is as it was"' INT TERM

case "$1" in
"")
	open_boot -r
	close_boot
	now=`sysenv system`
	for v in $versions
	do
		about=
		[ $v != $now ] || about=", running"
		if [ $v = "$try" ] && [ $v != "$tried" ]
		then	about="$about, new: the next start tries it"
		elif [ $v = $good ] && [ -z "$try" ]
		then	about="$about, starts by itself"
		fi
		echo "$v$about"
	done
	;;
back)
	open_boot
	if [ -n "$try" ]
	then
		write_state $good $good ""
		say "Version $try will not be tried; $good stays."
	else
		other=
		for v in $versions
		do [ $v = $good ] || other=$v
		done
		[ -n "$other" ] || die "there is no version but $good"
		write_state "$versions" $other ""
		say "From the next start on, this is version $other again."
		echo "Your files stay; /etc is as it was when $good was put in."
	fi
	close_boot
	;;
started)
	now=`sysenv system` || exit 0
	if sysenv trial >/dev/null
	then
		(open_boot && write_state "$versions" $now "" && close_boot) &&
		    say "Version $now works, and starts by itself from now on." ||
		    say "WARNING: version $now works, but that was not written down:" \
			"the next start is the version before."
		sysctl -qw minix.mib.bootwd=0
	elif failed=`sysenv failed`
	then
		open_boot
		write_state $now $now ""
		close_boot
		say "WARNING: version $failed did not come up; this is $now again."
	fi
	;;
state)
	boot=$2
	write_state $3 $3 ""
	;;
install)
	from=$2
	root=$3
	bootdev=$4
	boot=$root/boot
	v=`ls $from`
	open_boot
	add $v $good copy
	;;
-*)
	echo "usage: meecho-update [file | https://... | back]" >&2
	exit 2
	;;
*)
	file=$1
	open_boot
	case "$file" in
	https://*)
		echo "Fetching $file"
		rm -f /system/.update.tgz
		ftp -V -o /system/.update.tgz "$file" ||
			die "could not fetch $file"
		file=/system/.update.tgz
		;;
	*://*)	die "only https:// can be trusted to bring the system" ;;
	esac
	[ -r "$file" ] || die "cannot read $file"
	gzip -t "$file" 2>/dev/null || die "$file is damaged, or not an update"
	v=`tar -tzf "$file" 2>/dev/null | sed -n 's,/*$,,;1p'`
	case "$v" in
	""|.*|now|*[!A-Za-z0-9._-]*)	die "$file is not an update" ;;
	esac
	add $v `sysenv system` unpack
	rm -f /system/.update.tgz
	echo "Restart to start it (reboot). If it does not come up, the start after"
	echo "that is this version again; \"meecho-update back\" returns to it later."
	;;
esac
exit 0
