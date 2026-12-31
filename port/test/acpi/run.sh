#!/bin/sh
# The acpi service's ec.c and power.c on the host, with ACPICA itself and a
# laptop's firmware (ec.asl) and embedded controller (ectest.c) made up.
#
#	run.sh			needs gcc and iasl (IASL=)
#	SRC=dir run.sh		another copy of the driver (mutate.sh)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ACPI=$HERE/../../../minix/drivers/power/acpi
SRC=${SRC:-$ACPI}
W=${W:-/tmp/acpi-stand}
mkdir -p "$W/lib"
export HERE ACPI W

"${IASL:-iasl}" -p "$W/ec" "$HERE/ec.asl" >/dev/null 2>&1
{ echo 'static unsigned char ec_aml[] __attribute__((aligned(16))) = {'
  od -An -v -tx1 "$W/ec.aml" | sed 's/ \(..\)/0x\1,/g'; echo '};'; } \
	>"$W/ec_aml.h"

CF="-O1 -g -w -fcommon -U_FORTIFY_SOURCE -std=gnu17 -DACPI_LIBRARY -D_LINUX -I$ACPI/include \
    -include $ACPI/include/platform/acglobal_lock.h"
if [ ! -f "$W/libacpica.a" ]; then
	find "$ACPI" -mindepth 2 -name '*.c' | xargs -P 4 -I{} sh -c \
	    "gcc $CF -c {} -o $W/lib/\$(basename {} .c).o"
	ar rcs "$W/libacpica.a" "$W"/lib/*.o
fi
gcc $CF -fsanitize=address,undefined -I"$W" -I"$SRC" -o "$W/ectest" \
    "$HERE/ectest.c" "$SRC/ec.c" "$SRC/power.c" "$W/libacpica.a"
export ASAN_OPTIONS=detect_leaks=0
"$W/ectest"
"$W/ectest" ecdt
