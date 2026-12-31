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
# With INSTALL=1 the image can also put the system on a PC's own disk: the menu
# gets "Install MEECHO on this computer", which starts the system in memory with
# /sbin/meecho-install on the screen.  What that installs is loaded with it, as a
# second module: a file system with this version of the system and the boot loader
# for the disk (amd64_systemproto.py says how it is laid out).  The system is the
# root that "amd64_ramimage.sh -d -n" describes in ${WORK_DIR}/proto.root.  Beside
# the image comes the same version as a file for meecho-update(8), named like
# the image and ending in "-update.tgz".
#
# Environment: OBJ, WORK_DIR, BOOTARGS, ROOT_IMG, INSTALL, VERSION (of the
# system, for INSTALL; the time by default), GRUB_TIMEOUT, GRUB_DEFAULT
# (which entry, from 0), KERNEL_ELF, STRIP; GRUB_BIN and
# GRUB_LIB when GRUB is not installed in the usual places.  Needs GRUB 2
# (modules for x86_64-efi and i386-pc), mtools and python3; no root.
#

: ${OBJ=$HOME/obj-amd64}
: ${WORK_DIR=${OBJ}/work}
: ${STRIP=${EXTERNAL_TOOLCHAIN:-$HOME/xtools-x86_64}/bin/x86_64-elf64-minix-strip}
: ${ROOT_IMG=}
: ${INSTALL=}
: ${VERSION=$(date -u +%Y.%m.%d-%H%M)}
: ${CROSS_TOOLS=$HOME/tools-amd64/bin}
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
set default=${GRUB_DEFAULT:-0}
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

[ -z "${INSTALL}" ] || cat >> "$T/grub.cfg" <<END_CFG
menuentry "Install MEECHO on this computer" {
	multiboot2 /boot/meecho/kernel ${PLAIN} install=1
	module2 /boot/meecho/boot.mba
	echo "Loading what is to be installed..."
	module2 /boot/meecho/install.img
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

# The boot sector and GRUB's core for a BIOS, tied to each other by hand, because
# grub-install wants a block device and root: the boot sector learns where the
# core starts, and the core's first sector learns where the rest of it is.
#	bios_loader core sector most-sectors boot-out core-out
bios_loader()
{
	python3 - "${GRUB_LIB}/i386-pc/boot.img" "$@" <<'END_PY'
import struct, sys
boot, core, start, most, boot_out, core_out = sys.argv[1:]
start = int(start)
boot = bytearray(open(boot, "rb").read())
core = bytearray(open(core, "rb").read())
core += bytes(-len(core) % 512)
if len(core) > int(most) * 512:
	sys.exit("GRUB's core does not fit before the partition")
struct.pack_into("<Q", boot, 0x5c, start)	# kernel_sector
boot[0x66:0x68] = b"\x90\x90"			# trust the BIOS's drive
# The last block list entry of the first sector: start, length, segment.
struct.pack_into("<QHH", core, 512 - 12, start + 1, len(core) // 512 - 1,
    0x820)
open(boot_out, "wb").write(boot[:440])
open(core_out, "wb").write(core)
END_PY
}

# What the menu entry above installs.  The sectors, the partition numbers and
# the size of the EFI partition are those of minix/usr.sbin/parttab, and what
# lies in /boot is taken apart by meecho-install.
if [ -n "${INSTALL}" ]
then
	case "${VERSION}" in
	*[!A-Za-z0-9._-]*|.*|now|'')
		echo "$0: VERSION is letters, digits, dots and dashes" >&2
		exit 1 ;;
	esac
	# GRUB's own test and what writes down that a version was tried.
	DISKMODS="${MODS} minix3 loadenv test sleep"
	mkdir "$T/loader"
	# The partition is a number and the disk is not named: GRUB takes the
	# one it was started from, whatever else is plugged in.
	${GRUB_BIN}/grub-mkimage -d "${GRUB_LIB}/x86_64-efi" -O x86_64-efi \
		-p '(,gpt3)/grub' -o "$T/disk.efi" ${DISKMODS} efi_gop efi_uga
	${GRUB_BIN}/grub-mkimage -d "${GRUB_LIB}/i386-pc" -O i386-pc \
		-p '(,gpt3)/grub' -o "$T/disk.core" ${DISKMODS} biosdisk vbe vga
	bios_loader "$T/disk.core" 2048 2048 "$T/loader/boot.img" \
		"$T/loader/core.img"

	# The second name is for firmware - HP's laptops are known for it -
	# that starts a built-in disk by the name Windows uses or not at all.
	# The whole disk is ours, so there is no Windows to stand in for.
	ESP="$T/loader/esp.img"
	truncate -s 64M "${ESP}"
	mformat -i "${ESP}" -F -c 1 -T 131072 -h 255 -s 63 -H 4096 -v MEECHO ::
	mmd -i "${ESP}" ::/EFI ::/EFI/BOOT ::/EFI/Microsoft \
		::/EFI/Microsoft/Boot
	mcopy -i "${ESP}" "$T/disk.efi" ::/EFI/BOOT/BOOTX64.EFI
	mcopy -i "${ESP}" "$T/disk.efi" ::/EFI/Microsoft/Boot/bootmgfw.efi

	# The menu of an installed system.  It is written once, by meecho-install;
	# an update only changes the file "state" (minix/commands/meecho-update):
	#	versions	what is there, the newest first
	#	good		what starts by itself
	#	try		a new version that has not shown yet that it works
	#	tried		the version that GRUB has started to see whether it does
	# A new version is started by itself once.  When it comes up it makes itself
	# the good one; when it does not, the next start is the good one's again.
	# The entries' names begin with a letter, for GRUB takes 1.0 for a number.
	# How a version is started, the version says: start.cfg, with $v, $rootid
	# and $how from here.  It sets $loaded if all went well: "source" itself
	# never fails, and after a failure GRUB would sit in its menu.
	cat > "$T/loader/grub.cfg" <<END_CFG
set gfxmode=auto
set gfxpayload=auto
terminal_output console
set timeout=${GRUB_TIMEOUT:-3}
set rootid=@ROOTID@
load_env -f \$prefix/state versions good try tried
set default=v\$good
if [ -n "\$try" -a "\$try" != "\$tried" ]; then
	set default=v\$try
fi
for v in \$versions; do
	menuentry "MEECHO \$v" --id v\$v \$v {
		set v=\$2
		set how=
		if [ "\$v" = "\$try" -a "\$v" != "\$tried" ]; then
			set tried=\$v
			if save_env -f \$prefix/state tried; then
				set how="trial=1 bootwd=300"
			else
				echo "The new version was not started: this could not be written down."
				sleep 5
				set v=\$good
			fi
		elif [ "\$v" = "\$good" -a -n "\$try" -a "\$try" = "\$tried" ]; then
			set how="failed=\$try"
		fi
		set loaded=
		source /meecho/\$v/start.cfg
		if [ -z "\$loaded" -a "\$v" = "\$tried" ]; then
			echo "This version cannot be started. Restarting with \$good."
			sleep 5
			reboot
		fi
	}
done
menuentry "MEECHO in memory only, disks left alone" {
	multiboot2 /meecho/\$good/kernel ${PLAIN}
	module2 /meecho/\$good/boot.mba
}
END_CFG
	mkdir "$T/boot"
	cp "$T/kernel" "${WORK_DIR}/boot.mba" "$T/boot"
	cat > "$T/boot/start.cfg" <<END_CFG
if multiboot2 /meecho/\$v/kernel rootid=\$rootid system=\$v console=tty00 \$how; then
	if module2 /meecho/\$v/boot.mba; then set loaded=yes; fi
fi
END_CFG
	# The empty end of the EFI file system need not be loaded, or written.
	python3 - "${ESP}" <<'END_PY'
import sys
esp = open(sys.argv[1], "rb").read().rstrip(b"\0")
open(sys.argv[1], "wb").write(esp + bytes(-len(esp) % 512))
END_PY
	UPDATE=${OUT%.img}-update.tgz
	python3 "$(dirname "$0")/amd64_systemproto.py" "${VERSION}" \
		"${WORK_DIR}/proto.root" "$T" "${UPDATE}" > "$T/proto.install"
	${CROSS_TOOLS}/nbmkfs.mfs -4 -B 4096 -J 0 "$T/install.img" \
		"$T/proto.install"
	ls -l "${UPDATE}"
fi

# Sectors: 2048 before the partition, which is where GRUB's core goes.
START=2048
size=$(($(stat -c %s "$T/kernel" "${WORK_DIR}/boot.mba" "$T/bootx64.efi" \
	${INSTALL:+"$T/install.img"} |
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
[ -z "${INSTALL}" ] ||
	mcopy -i "${FS}" "$T/install.img" ::/boot/meecho/install.img

# The partition table, and the BIOS side.
bios_loader "$T/core.img" 1 $((START - 1)) "$T/mbr.img" "$T/core.bios"
python3 - "${OUT}" ${START} ${FATSECT} "$T/mbr.img" "$T/core.bios" \
	${ROOTSECT} <<'END_PY'
import struct, sys
out, start, count, boot, core, root = sys.argv[1:]
start, count, root = int(start), int(count), int(root)
part = struct.pack("<B3sB3sII", 0x80, b"\xfe\xff\xff", 0x0c, b"\xfe\xff\xff",
    start, count)			# active, FAT32 by sector number
if root:				# 0x81: MINIX
	part += struct.pack("<B3sB3sII", 0, b"\xfe\xff\xff", 0x81,
	    b"\xfe\xff\xff", start + count, root)
with open(out, "r+b") as f:
	f.write(open(boot, "rb").read() + b"MEEC\0\0" + part.ljust(64, b"\0") +
	    b"\x55\xaa" + open(core, "rb").read())
END_PY

ls -l "${OUT}"
