#!/usr/bin/env bash
set -e

#
# Assemble a bootable evbarm64 RAM image: a flat kernel and a boot archive
# holding the twelve boot images, ready for "qemu-system-aarch64 -kernel
# ... -initrd ...".
#
# This is the aarch64 counterpart of x86_ramimage.sh, but it is not built the
# same way, because the two "root in RAM" setups are not the same thing:
#
#   x86_ramimage.sh extracts the whole minix-base set into a work directory
#   and turns that into the image, so the root it boots carries the real
#   /etc/rc and the real userland.  It also has a boot loader to hand the
#   kernel its modules.
#
#   Here the root is the small ramdisk built by
#   minix/drivers/storage/ramdisk, linked into the memory driver, and there
#   is no boot loader: the firmware hands over one flat image and one initrd
#   range, so the twelve boot images travel in a boot archive of our own
#   (<machine/bootarchive.h>, mkbootarchive(8)) which the kernel unpacks in
#   pre_init().
#
# Both boot arguments below are required, and both fail quietly if left out:
#
#   bootramdisk=1   tells /etc/rc that the root it was handed is the root it
#                   keeps.  Without it the script looks for a disk it has no
#                   driver for.
#   console=tty00   points /dev/console at the serial line.  Without it the
#                   console is minor 0, which is the video console this
#                   machine does not have, and open() answers ENXIO.
#
# Do NOT add hz= without changing DEFAULT_HZ in <machine/archconst.h> to
# match: the boot argument is read by the kernel, but the fallback beside it
# is also read by sys_hz() in libsys, and the two disagreeing is silent.
#
# Environment, all overridable:
#
#   OBJ                 object directory of the build (required in practice;
#                       the default follows the in-tree build.sh layout)
#   DESTDIR, CROSS_TOOLS as for the other release scripts
#   EXTERNAL_TOOLCHAIN  where the aarch64-elf64-minix- toolchain lives, if
#                       the build used one; OBJCOPY overrides it outright
#   BOOTARGS            kernel command line
#   QEMU, QEMU_CPU, QEMU_MEM, QEMU_TIMEOUT
#

#
# Source settings if present
#
: ${SETTINGS_MINIX=.settings}
if [ -f "${SETTINGS_MINIX}" ]
then
	echo "Sourcing settings from ${SETTINGS_MINIX}"
	cat ${SETTINGS_MINIX} | sed "s,^,CONTENT ,g"
	. ${SETTINGS_MINIX}
fi

: ${ARCH=evbarm64-el}
: ${TOOLCHAIN_TRIPLET=aarch64-elf64-minix-}
: ${BUILDSH=build.sh}

# Chosen once the options are read, unless given: the root is the ramdisk
# ("bootramdisk=1"), or with -d the disk ("rootdevname=c0d0").
: ${BOOTARGS=}
# The disk image -d makes, and its size.  Its contents are the whole
# userland the tree installed into DESTDIR, which is some sixty
# megabytes of static binaries, plus room to write in.
: ${DISK_MB=512}

: ${QEMU=qemu-system-aarch64}
: ${QEMU_CPU=cortex-a72}
: ${QEMU_MEM=512}
# How many cores the machine has. The kernel finds them in the device tree
# and starts them itself; four is what the target board has.
: ${QEMU_SMP=1}
# Empty means "run until the user quits".  The kernel parks on wfi when it is
# done, so QEMU never exits by itself; a scripted run wants a timeout here.
: ${QEMU_TIMEOUT=}

usage()
{
	cat >&2 <<EOF
usage: $0 [-b] [-d] [-n] [-r] [-2] [-3]
	-b  build the ramdisk image and the memory driver first
	-d  make a disk image from the ramdisk's contents and boot with the
	    root on it, over virtio-blk, instead of on the ramdisk (implies -r)
	-n  assemble everything asked for, but do not run QEMU.  This is how
	    a release is built: -d makes the disk image, -n keeps it from
	    being booted right away.
	-r  run QEMU on the result
	-2  enter at EL2, where U-Boot leaves a kernel on a real board
	    (implies -r)
	-3  give the machine a GICv3 instead of the default GICv2, which is
	    what the target board has (implies -r)

The two run flags combine, and all four combinations are worth checking: the
entry level and the GIC version are independent, and each has code of its own
- the drop from EL2 in head.S enables the GICv3 system registers for EL1, so
a mistake there shows up in one combination only.
EOF
	exit 1
}

do_build=0
do_run=0
disk=0
el2=0
gicv3=0
no_run=0
while getopts "bdnr23h" c
do
	case "$c" in
	b)	do_build=1 ;;
	d)	do_run=1; disk=1 ;;
	n)	no_run=1 ;;
	r)	do_run=1 ;;
	2)	do_run=1; el2=1 ;;
	3)	do_run=1; gicv3=1 ;;
	*)	usage ;;
	esac
done

# -n is read after the loop on purpose: it has to override the flags that
# imply a run, whatever order they were given in.
if [ ${no_run} -eq 1 ]
then
	do_run=0
fi

if [ ! -f ${BUILDSH} ]
then
	echo "Please invoke me from the root source dir, where ${BUILDSH} is."
	exit 1
fi

# set up the same directory variables the other release scripts use
. releasetools/image.defaults

: ${NBMAKE=${CROSS_TOOLS}/nbmake-${ARCH}}
: ${MKBOOTARCHIVE=${CROSS_TOOLS}/nbmkbootarchive}

#
# objcopy is not one of the tools NetBSD's build installs under CROSS_TOOLS
# when the build uses an external toolchain, which this port does, so look
# for it where that toolchain is before falling back to the in-tree prefix
# and then to $PATH.
#
if [ -z "${OBJCOPY:-}" ]
then
	if [ -n "${EXTERNAL_TOOLCHAIN:-}" ]
	then
		OBJCOPY=${EXTERNAL_TOOLCHAIN}/bin/${TOOLCHAIN_TRIPLET}objcopy
	elif [ -x "${CROSS_PREFIX}objcopy" ]
	then
		OBJCOPY=${CROSS_PREFIX}objcopy
	else
		OBJCOPY=${TOOLCHAIN_TRIPLET}objcopy
	fi
fi

# KERNEL_ELF: a kernel built elsewhere - a variant with KTRACE or without
# IPCFLOW, built in an object directory of its own (port/kbuild-variant.sh)
# so that the kernel the shared one holds stays the one everybody boots.
KERNEL=${KERNEL_ELF:-${OBJ}/minix/kernel/kernel}
# BOOT_IMAGES: the same for boot images - "name=file ...", e.g.
# "pm=/home/minix/obj-x/minix/servers/pm/pm" - a server built in an object
# directory of its own, booted without replacing the shared one.
: ${BOOT_IMAGES=}
KERNEL_BIN=${WORK_DIR}/kernel.bin
ARCHIVE=${WORK_DIR}/boot.mba

#
# Where each boot image is built.  The names come from the kernel, not from
# here: see boot_images() below.
#
image_path()
{
	case "$1" in
	ds)	echo minix/servers/ds/ds ;;
	rs)	echo minix/servers/rs/rs ;;
	pm)	echo minix/servers/pm/pm ;;
	sched)	echo minix/servers/sched/sched ;;
	vfs)	echo minix/servers/vfs/vfs ;;
	memory)	echo minix/drivers/storage/memory/memory ;;
	tty)	echo minix/drivers/tty/tty/tty ;;
	mib)	echo minix/servers/mib/mib ;;
	vm)	echo minix/servers/vm/vm ;;
	pfs)	echo minix/fs/pfs/pfs ;;
	mfs)	echo minix/fs/mfs/mfs ;;
	init)	echo sbin/init/init ;;
	*)	return 1 ;;
	esac
}

#
# The list of boot images is the kernel's, read out of the table the kernel
# checks the archive against.  Its first entries are the kernel's own tasks,
# which are not loaded from anywhere; the loadable ones are exactly those
# with an endpoint number, so the _PROC_NR suffix is the test.
#
# Reading it here rather than repeating it means a thirteenth boot image
# fails this script with a name, instead of failing the boot with a count.
#
boot_images()
{
	sed -n 's/^[ 	]*{[A-Za-z0-9_]*_PROC_NR,[ 	]*"\([A-Za-z0-9_]*\)".*/\1/p' \
		minix/kernel/table.c
}

if [ ${do_build} -eq 1 ]
then
	echo "Building the ramdisk image and the memory driver..."
	${NBMAKE} -C minix/drivers/storage/ramdisk dependall
	${NBMAKE} -C minix/drivers/storage/memory dependall
fi

mkdir -p ${WORK_DIR}

echo "Converting the kernel to a flat image..."
# QEMU and U-Boot hand a device tree to a flat image with an arm64 header,
# and nothing at all to an ELF, so the kernel travels flat.  head.S carries
# the header and declares the load offset.
if [ ! -f "${KERNEL}" ]
then
	echo "$0: no kernel at ${KERNEL}" >&2
	echo "Build it with: ${NBMAKE} -C minix/kernel dependall" >&2
	exit 1
fi
${OBJCOPY} -O binary "${KERNEL}" "${KERNEL_BIN}"

# KERNEL_TEXT_OFFSET: rewrite text_offset in the image header, so that QEMU
# loads the very same image somewhere other than where it is linked (QEMU
# places it at the base of RAM plus that field). This is how the kernel's
# self-relocation (head.S) is exercised without a Qualcomm loader; a value
# that is not a multiple of 4 KiB should stop the kernel silently.
if [ -n "${KERNEL_TEXT_OFFSET:-}" ]
then
	python3 -c 'import struct, sys
with open(sys.argv[1], "r+b") as f:
	f.seek(8); f.write(struct.pack("<Q", int(sys.argv[2], 0)))' \
	    "${KERNEL_BIN}" "${KERNEL_TEXT_OFFSET}" || exit 1
	echo "kernel.bin: text_offset ${KERNEL_TEXT_OFFSET}"
fi

echo "Collecting the boot images..."
mods=""
for name in $(boot_images)
do
	rel=$(image_path "${name}") || {
		echo "$0: minix/kernel/table.c wants a boot image called" \
			"\"${name}\", and image_path() does not know where" \
			"it is built" >&2
		exit 1
	}
	file=${OBJ}/${rel}
	for o in ${BOOT_IMAGES}
	do
		if [ "${o%%=*}" = "${name}" ]
		then
			file=${o#*=}
		fi
	done
	if [ ! -f "${file}" ]
	then
		echo "$0: missing boot image ${file}" >&2
		echo "Build it with: ${NBMAKE} -C $(dirname ${rel}) dependall" >&2
		exit 1
	fi
	# name=file, so the archive carries the name the kernel looks up
	# rather than whatever the file happens to be called.
	mods="${mods} ${name}=${file}"
done

echo "Writing the boot archive..."
${MKBOOTARCHIVE} -o "${ARCHIVE}" ${mods}

#
# The disk.  Its contents are the ramdisk's, read from the proto the ramdisk
# build generated, with one substitution: /etc/rc.  The ramdisk's rc is the
# script that starts the disk driver and mounts the disk over /, and it
# ends by handing over to the /etc/rc it finds there - which on an
# installed system is the NetBSD rc infrastructure, and here, until that
# userland is in the image, is releasetools/rc.disk.
#
# Whole-disk, no partition table: the file system starts at byte 0 and the
# root device is c0d0 itself.
#
DISK=${WORK_DIR}/disk.img
if [ ${disk} -eq 1 ]
then
	RAMDISK_OBJ=${OBJ}/minix/drivers/storage/ramdisk
	: ${MKFSMFS=${CROSS_TOOLS}/nbmkfs.mfs}

	if [ ! -f "${RAMDISK_OBJ}/proto.gen" ]
	then
		echo "$0: no ${RAMDISK_OBJ}/proto.gen; build the ramdisk" \
			"first (-b)" >&2
		exit 1
	fi

	# An existing image is kept, so that what a run wrote is there for
	# the next one - that is what a disk is for - unless the ramdisk it
	# was made from has been rebuilt since, or DISK_FRESH is set.
	if [ -f "${DISK}" ] && [ -z "${DISK_FRESH:-}" ] &&
	   [ ! "${RAMDISK_OBJ}/image" -nt "${DISK}" ]
	then
		echo "Keeping the disk image ${DISK} (DISK_FRESH=1 remakes it)"
	else
	echo "Writing the disk image (${DISK_MB} MB)..."
	# Its /etc/rc is a file beside this one, shared with x86_64.
	# The disk root is not the ramdisk.  The ramdisk holds what it takes
	# to reach a root; the disk has room, so it gets everything the tree
	# installed into DESTDIR on top of the ramdisk's device nodes, /etc
	# and boot servers.  evbarm64_rootproto.py merges the two.
	python3 releasetools/evbarm64_rootproto.py \
		"${RAMDISK_OBJ}/proto.gen" "${RAMDISK_OBJ}" "${DESTDIR}" \
		> "${WORK_DIR}/proto.full"
	sed "s|^\([ 	]*rc ---755 0 0 \).*|\1${PWD}/releasetools/rc.disk|" \
		"${WORK_DIR}/proto.full" > "${WORK_DIR}/proto.disk"
	# mkfs.mfs sizes a file system to the device it is given, so the
	# device has to exist at its full size first; seeking past the end
	# makes it sparse, so the image costs what is written to it.
	rm -f "${DISK}"
	dd if=/dev/zero of="${DISK}" bs=1M count=0 seek=${DISK_MB} 2>/dev/null
	# The proto names its files by absolute path, so the working
	# directory does not matter.
	# The disk is V4: 64-bit sizes and times, variable-length directory
	# entries.  The ramdisk stays V3 - it is the boot image, and its
	# format is not what this is about.  MKFS_VERSION=-3 makes a V3
	# disk instead, which is how the two are compared.
	(${MKFSMFS} ${MKFS_VERSION:--4} -B 4096 \
		-b $((${DISK_MB} * 1024 * 1024 / 4096)) \
		"${DISK}" "${WORK_DIR}/proto.disk")
	fi
	BOOTARGS=${BOOTARGS:-"rootdevname=c0d0 console=tty00"}
else
	BOOTARGS=${BOOTARGS:-"bootramdisk=1 console=tty00"}
fi

virt=virt
if [ ${el2} -eq 1 ]
then
	virt="${virt},virtualization=on"
fi
if [ ${gicv3} -eq 1 ]
then
	virt="${virt},gic-version=3"
fi

cmd="${QEMU} -M ${virt} -cpu ${QEMU_CPU} -m ${QEMU_MEM} -smp ${QEMU_SMP}"
cmd="${cmd} -display none -serial stdio"
# User-mode networking on the machine's virtio-mmio transport: the guest is
# 10.0.2.15, the gateway 10.0.2.2, the DNS forwarder 10.0.2.3.  Nothing is
# forwarded inward; this is for the system to reach out.  A machine whose
# system has no network driver just sees one more transport it ignores.
# QEMU_HOSTFWD: пробросить TCP-порт хоста внутрь, чтобы входить по ssh
# снаружи - через сетевой драйвер и стек, а не через loopback внутри гостя.
# Проверка ssh через 127.0.0.1 ни драйвера, ни пути пакета через lwip не
# касается вовсе, и однажды это сбило с толку.
#
# Правил можно перечислить несколько через запятую, и у каждого свой порт
# гостя: "2222" - хостовый 2222 на 22 гостя, "2222,2223:2223" - ещё и
# хостовый 2223 на 2223 гостя. Нескольких сразу требует сравнение двух
# слушателей в одной загрузке: один и тот же вопрос, заданный слушателю,
# который уже обслужил соединение, и свежему, - и без второго порта его
# не задать.
if [ -n "${QEMU_HOSTFWD:-}" ]
then	fwd=""
	for rule in `echo "${QEMU_HOSTFWD}" | tr ',' ' '`
	do	case "${rule}" in
		*:*)	hostport=${rule%%:*}; guestport=${rule##*:} ;;
		*)	hostport=${rule}; guestport=22 ;;
		esac
		fwd="${fwd},hostfwd=tcp::${hostport}-:${guestport}"
	done
	cmd="${cmd} -netdev user,id=net0${fwd}"
else	cmd="${cmd} -netdev user,id=net0"
fi
cmd="${cmd} -device virtio-net-device,netdev=net0"
# The host's randomness, offered to the guest as virtio-rng: the random
# service seeds its pool from it (drivers/system/random/virtio_rng.c).
# Without it an idle virtual machine never collects enough interrupt
# timings to seed at all, and nothing that needs a seed - TLS first -
# can be tried here.
cmd="${cmd} -device virtio-rng-device"
cmd="${cmd} -kernel ${KERNEL_BIN} -initrd ${ARCHIVE}"
if [ ${disk} -eq 1 ]
then
	# A virtio-blk device on the machine's virtio-mmio transport, which is
	# what the device tree describes; the PCI variant would need a PCI
	# server this system does not have.
	# discard=unmap: a discard from the guest punches a hole in the
	# image, the way it frees a block on flash.  Without it QEMU answers
	# the request with success and does nothing, and there would be no
	# way to tell from the host whether the request went through.
	cmd="${cmd} -drive if=none,id=hd0,file=${DISK},format=raw,discard=unmap"
	cmd="${cmd} -device virtio-blk-device,drive=hd0"
fi
# Anything else this run needs on the QEMU command line.  The use it was
# added for is -icount: under "-icount shift=0" the virtual clock advances
# one nanosecond per guest instruction, so CNTVCT_EL0 - which is what the
# kernel counts cycles with - becomes an instruction counter, and the
# kernel's own accounting turns into instruction counts.  That is only true
# on one core, so pair it with QEMU_SMP=1.
if [ -n "${QEMU_EXTRA:-}" ]
then
	cmd="${cmd} ${QEMU_EXTRA}"
fi
cmd="${cmd} -append \"${BOOTARGS}\""
if [ -n "${QEMU_TIMEOUT}" ]
then
	cmd="timeout ${QEMU_TIMEOUT} ${cmd}"
fi

echo ""
echo "RAM image in ${WORK_DIR}:"
ls -l "${KERNEL_BIN}" "${ARCHIVE}"
if [ ${disk} -eq 1 ]
then
	ls -l "${DISK}"
fi
echo ""
echo "To boot it:"
echo "${cmd}"
echo ""
echo "virtualization=on enters at EL2, where U-Boot leaves a kernel on a real"
echo "board; gic-version=3 gives the interrupt controller the target board"
echo "has.  Both are independent, and all four combinations want checking."
echo ""

if [ ${do_run} -eq 1 ]
then
	eval "${cmd}"
fi
