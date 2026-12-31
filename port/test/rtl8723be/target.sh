#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Build and inspect the actual MEECHO service using an amd64 build tree.
set -eu
cd "$(dirname "$0")/../../.."
export LC_ALL=C MACHINE=amd64 SRCDIR="$PWD"
make=$HOME/tools-amd64/bin/nbmake-amd64
dir=minix/drivers/net/rtl8723be
var() {
	"$make" -C "$dir" -V "\${$1}"
}

[ "$(var MACHINE_GNU_PLATFORM)" = x86_64-elf64-minix ]
# Check the default and opt-in paths without installing a boot image.
unset MKRTL8723BE
default=$("$make" -C minix/drivers/net -V '${SUBDIR}')
optin=$("$make" -C minix/drivers/net MKRTL8723BE=yes -V '${SUBDIR}')
case " $default " in *" rtl8723be "*) exit 1 ;; esac
case " $optin " in *" rtl8723be "*) ;; *) exit 1 ;; esac

bash port/build-dirs.sh "$dir"
dest=$(var DESTDIR)
obj=$(var .OBJDIR)
exe=$dest/service/rtl8723be
[ -x "$exe" ]
cmp "$dir/rtl8723be.conf" "$dest/etc/system.conf.d/rtl8723be"
headers=$("$(var READELF)" -hl "$exe")
echo "$headers" | grep -E 'Class: +ELF64'
echo "$headers" | grep -E 'Type: +EXEC'
echo "$headers" | grep -E 'Machine: +Advanced Micro Devices X86-64'
echo "$headers" | grep -E 'Entry point address: +0x[1-9a-f]'
if echo "$headers" | grep -E 'INTERP|DYNAMIC'; then
	echo "Unexpected dynamic linking" >&2
	exit 1
fi
undefined=$("$(var NM)" -u "$obj/rtl8723be")
if [ -n "$undefined" ]; then
	echo "$undefined" >&2
	exit 1
fi
echo "MEECHO amd64 static service and privilege file verified in $dest"
