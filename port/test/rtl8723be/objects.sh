#!/bin/sh
# Compile against the tree's amd64, MINIX and OpenSSL headers on an x86_64
# host without a MINIX sysroot. This does not link a target executable.
set -eu
cd "$(dirname "$0")/../../.."
src=$PWD/minix/drivers/net
ssl=$PWD/crypto/external/apache2/openssl
out=$(mktemp -d)
inc=$out/inc
mkdir -p "$inc/amd64" "$inc/x86" "$out/ssl"
ln -s amd64 "$inc/machine"
ln -s "$PWD"/sys/arch/amd64/include/*.h "$inc/amd64/"
ln -sf "$PWD"/minix/include/arch/x86_64/include/*.h "$inc/amd64/"
ln -s "$PWD"/sys/arch/x86/include/*.h "$inc/x86/"
ln -s "$PWD/sys/sys/fcntl.h" "$inc/"
# Generate missing .h.in headers out of tree. The project's configuration.h
# (no pthreads on MINIX) takes precedence over the generated one.
(
	cd "$out/ssl"
	perl "$ssl/dist/Configure" linux-x86_64 no-shared
	make -j4 build_generated
) > "$out/headers.log" 2>&1 || { tail "$out/headers.log"; exit 1; }
cc=${CC:-gcc}
for f in "$src"/rtl8723be/*.c "$src"/wcn/wcn_mlme.c "$src"/wcn/wcn_wpa.c; do
	"$cc" -std=gnu99 -O2 -ffreestanding -fno-builtin -nostdinc \
	    -D__minix=1 -D_MINIX_SYSTEM=1 -D__NetBSD__ -I"$inc" \
	    -Iminix/include -Iinclude -Isys -I"$ssl/include" \
	    -I"$out/ssl/include" -I"$ssl/dist/include" -I"$src/wcn" \
	    -isystem "$("$cc" -print-file-name=include)" \
	    -Wall -Wextra -Werror -Wstrict-prototypes -Wmissing-prototypes \
	    -Wpointer-arith -Wshadow -Wcast-qual -Wwrite-strings \
	    -Wold-style-definition -Wformat=2 -c "$f" \
	    -o "$out/$(basename "$f" .c).o"
done
echo "x86_64 objects in $out"
