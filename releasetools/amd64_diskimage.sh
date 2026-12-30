#!/usr/bin/env bash
set -e

#
# A disk image a PC boots by itself, from a USB stick or in QEMU: a FAT
# partition with GRUB, the kernel and the boot archive.  It starts on UEFI
# machines (EFI/BOOT/BOOTX64.EFI, the name firmware looks for on removable
# media) and, through GRUB's boot sector, on BIOS ones.
#
# Run amd64_ramimage.sh first: the archive is the one it makes.  The kernel
# goes in as the ELF file, stripped; GRUB loads it by Multiboot 2, which is
# also how the kernel gets the screen the firmware left running.
#
#	amd64_diskimage.sh [output]	default: ${WORK_DIR}/meecho.img
#
# With ROOT_IMG, a file system image from "amd64_ramimage.sh -d", that becomes
# the second partition and the root: /dev/c0d0p1.  This is for a SATA disk (or
# a virtual one); a USB stick is not a disk the system can see yet.
#
# Environment: OBJ, WORK_DIR, BOOTARGS, ROOT_IMG, KERNEL_ELF, STRIP; GRUB_BIN and
# GRUB_LIB when GRUB is not installed in the usual places.  Needs GRUB 2
# (modules for x86_64-efi and i386-pc), mtools and python3; no root.
#

: ${OBJ=$HOME/obj-amd64}
: ${WORK_DIR=${OBJ}/work}
: ${STRIP=${EXTERNAL_TOOLCHAIN:-$HOME/xtools-x86_64}/bin/x86_64-elf64-minix-strip}
: ${ROOT_IMG=}
if [ -n "${ROOT_IMG}" ]
then	: ${BOOTARGS=rootdevname=c0d0p1 console=tty00}
else	: ${BOOTARGS=bootramdisk=1 console=tty00}
fi
: ${GRUB_BIN=/usr/bin}
: ${GRUB_LIB=/usr/lib/grub}

OUT=${1:-${WORK_DIR}/meecho.img}
KERNEL=${KERNEL_ELF:-${OBJ}/minix/kernel/kernel}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

${STRIP} -o "$T/kernel" "${KERNEL}"
cat > "$T/grub.cfg" <<END_CFG
set gfxmode=auto
set gfxpayload=auto
terminal_output console
set timeout=${GRUB_TIMEOUT:-3}
menuentry "MEECHO" {
	multiboot2 /boot/meecho/kernel ${BOOTARGS}
	module2 /boot/meecho/boot.mba
}
END_CFG
# A way in when the disk is what is wrong, or somebody else's.
PLAIN="bootramdisk=1 console=tty00"
[ "${BOOTARGS}" = "${PLAIN}" ] || cat >> "$T/grub.cfg" <<END_CFG
menuentry "MEECHO in memory only, disks left alone" {
	multiboot2 /boot/meecho/kernel ${PLAIN}
	module2 /boot/meecho/boot.mba
}
END_CFG

# What finds the rest: the partition with the kernel, whatever its name.
cat > "$T/early.cfg" <<END_CFG
search --no-floppy --file --set=root /boot/meecho/kernel
set prefix=(\$root)/boot/grub
configfile /boot/grub/grub.cfg
END_CFG

# Of GRUB's video drivers, only the firmware's own interfaces: "all_video" would
# also reprogram the few graphics cards GRUB knows, behind the firmware's back.
MODS="normal configfile search search_fs_file part_msdos part_gpt fat \
	multiboot2 echo video gfxterm font minicmd reboot halt"
${GRUB_BIN}/grub-mkimage -d "${GRUB_LIB}/x86_64-efi" -O x86_64-efi \
	-c "$T/early.cfg" -p /boot/grub -o "$T/bootx64.efi" \
	${MODS} efi_gop efi_uga
${GRUB_BIN}/grub-mkimage -d "${GRUB_LIB}/i386-pc" -O i386-pc \
	-c "$T/early.cfg" -p /boot/grub -o "$T/core.img" \
	${MODS} biosdisk vbe vga

# Sectors: 2048 before the partition, which is where GRUB's core goes.
START=2048
size=$(($(stat -c %s "$T/kernel" "${WORK_DIR}/boot.mba" "$T/bootx64.efi" |
	paste -sd+) + 8 * 1048576))
FATSECT=$(((size + 1048575) / 1048576 * 2048))
[ ${FATSECT} -ge 81920 ] || FATSECT=81920	# FAT32 wants 65525 clusters

rm -f "${OUT}"
dd if=/dev/zero of="${OUT}" bs=512 count=0 seek=$((START + FATSECT)) 2>/dev/null

ROOTSECT=0
if [ -n "${ROOT_IMG}" ]
then
	ROOTSECT=$(($(stat -c %s "${ROOT_IMG}") / 512))
	dd if="${ROOT_IMG}" of="${OUT}" bs=1M conv=sparse,notrunc oflag=seek_bytes \
	    seek=$(((START + FATSECT) * 512)) 2>/dev/null
	truncate -s $(((START + FATSECT + ROOTSECT) * 512)) "${OUT}"
fi

FS="${OUT}@@$((START * 512))"
mformat -i "${FS}" -F -c 1 -T ${FATSECT} -h 64 -s 32 -v MEECHO ::
mmd -i "${FS}" ::/EFI ::/EFI/BOOT ::/boot ::/boot/grub ::/boot/meecho
mcopy -i "${FS}" "$T/bootx64.efi" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "${FS}" "$T/grub.cfg" ::/boot/grub/grub.cfg
mcopy -i "${FS}" "$T/kernel" ::/boot/meecho/kernel
mcopy -i "${FS}" "${WORK_DIR}/boot.mba" ::/boot/meecho/boot.mba

# The partition table, and the BIOS side - by hand, because grub-install wants
# a block device and root: the boot sector learns where the core starts, and
# the core's first sector learns where the rest of it is.
python3 - "${OUT}" ${START} ${FATSECT} "${GRUB_LIB}/i386-pc/boot.img" "$T/core.img" \
	${ROOTSECT} <<'END_PY'
import struct, sys
out, start, count, boot, core, root = sys.argv[1:]
start, count, root = int(start), int(count), int(root)
boot = bytearray(open(boot, "rb").read())
core = bytearray(open(core, "rb").read())
core += bytes(-len(core) % 512)
if len(core) > (start - 1) * 512:
	sys.exit("GRUB's core does not fit before the partition")
struct.pack_into("<Q", boot, 0x5c, 1)		# kernel_sector
boot[0x66:0x68] = b"\x90\x90"			# trust the BIOS's drive
# The last block list entry of the first sector: start, length, segment.
struct.pack_into("<QHH", core, 512 - 12, 2, len(core) // 512 - 1, 0x820)
part = struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x0c, b"\xfe\xff\xff",
    start, count)			# active, FAT32 by sector number
if root:				# 0x81: MINIX
	part += struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x81,
	    b"\xfe\xff\xff", start + count, root)
with open(out, "r+b") as f:
	f.write(bytes(boot[:440]) + b"MEEC\0\0" + part.ljust(64, b"\0") +
	    b"\x55\xaa" + core)
END_PY

ls -l "${OUT}"
