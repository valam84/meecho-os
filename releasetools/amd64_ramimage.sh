#!/usr/bin/env bash
set -e

#
# Assemble a bootable x86_64 RAM image - a flat kernel and a boot archive with
# the twelve boot images - and, with -r, run it in QEMU.
#
# The counterpart of evbarm64_ramimage.sh, whose header explains the parts:
# the root is the small ramdisk linked into the memory driver, and the boot
# images travel as one module (<machine/bootarchive.h>).  The kernel is
# flattened because QEMU's -kernel speaks Multiboot 1 and refuses 64-bit ELF
# files under it; the header in head.S carries the addresses instead.  GRUB
# takes the ELF file as it is, by Multiboot 2.
#
# Both boot arguments are required: bootramdisk=1 keeps the ramdisk as the
# root, console=tty00 makes the serial line the console.
#
# Environment: OBJ (the build's object directory), CROSS_TOOLS (its nbmake
# and nbmkbootarchive), OBJCOPY, WORK_DIR, BOOTARGS, KERNEL_ELF, QEMU,
# QEMU_CPU, QEMU_MEM, QEMU_TIMEOUT, QEMU_EXTRA.
#

: ${OBJ=$HOME/obj-amd64}
: ${CROSS_TOOLS=$HOME/tools-amd64/bin}
: ${OBJCOPY=${EXTERNAL_TOOLCHAIN:-$HOME/xtools-x86_64}/bin/x86_64-elf64-minix-objcopy}
: ${WORK_DIR=${OBJ}/work}
: ${BOOTARGS=bootramdisk=1 console=tty00}
: ${QEMU=qemu-system-x86_64}
: ${QEMU_CPU=max}
: ${QEMU_MEM=512}
# The kernel idles for ever when it is done; a scripted run wants a limit.
: ${QEMU_TIMEOUT=}
: ${QEMU_EXTRA=}

NBMAKE=${CROSS_TOOLS}/nbmake-amd64
KERNEL=${KERNEL_ELF:-${OBJ}/minix/kernel/kernel}

usage()
{
	echo "usage: $0 [-b] [-r]" >&2
	echo "	-b  build the ramdisk image and the memory driver first" >&2
	echo "	-r  run QEMU on the result" >&2
	exit 1
}

do_build=0
do_run=0
while getopts "br" c
do
	case "$c" in
	b)	do_build=1 ;;
	r)	do_run=1 ;;
	*)	usage ;;
	esac
done

if [ ! -f minix/kernel/table.c ]
then
	echo "Please invoke me from the root source dir." >&2
	exit 1
fi

if [ ${do_build} -eq 1 ]
then
	for d in ramdisk memory
	do
		${NBMAKE} -C minix/drivers/storage/$d obj
		${NBMAKE} -C minix/drivers/storage/$d dependall
	done
fi

# Where each boot image is built.
image_path()
{
	case "$1" in
	memory)	echo minix/drivers/storage/memory/memory ;;
	tty)	echo minix/drivers/tty/tty/tty ;;
	pfs|mfs) echo minix/fs/$1/$1 ;;
	init)	echo sbin/init/init ;;
	*)	echo minix/servers/$1/$1 ;;
	esac
}

# Their list is the kernel's own, read out of the table it checks the archive
# against: the entries with an endpoint number.
mods=""
for name in $(sed -n \
	's/^[ 	]*{[A-Za-z0-9_]*_PROC_NR,[ 	]*"\([A-Za-z0-9_]*\)".*/\1/p' \
	minix/kernel/table.c)
do
	file=${OBJ}/$(image_path "${name}")
	if [ ! -f "${file}" ]
	then
		echo "$0: missing boot image ${file}" >&2
		exit 1
	fi
	mods="${mods} ${name}=${file}"
done

mkdir -p "${WORK_DIR}"
${OBJCOPY} -O binary "${KERNEL}" "${WORK_DIR}/kernel.bin"
${CROSS_TOOLS}/nbmkbootarchive -o "${WORK_DIR}/boot.mba" ${mods}
ls -l "${WORK_DIR}/kernel.bin" "${WORK_DIR}/boot.mba"

if [ ${do_run} -eq 1 ]
then
	${QEMU_TIMEOUT:+timeout ${QEMU_TIMEOUT}} ${QEMU} \
	    -cpu ${QEMU_CPU} -m ${QEMU_MEM} -net none -no-reboot \
	    -display none -serial stdio ${QEMU_EXTRA} \
	    -kernel "${WORK_DIR}/kernel.bin" -initrd "${WORK_DIR}/boot.mba" \
	    -append "${BOOTARGS}"
fi
