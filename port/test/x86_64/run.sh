#!/bin/bash
# Build the libc and libmthread checks for x86_64 and run them on this host
# under umode (see umode.c), no kernel needed.  After build-minix.sh,
# tree-includes.sh and tree-libs.sh with libc and minix/lib/libmthread.
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
T=$HERE/..
CC=$HOME/xtools-x86_64/bin/x86_64-elf64-minix-gcc
W=${W:-$HOME/umode-x86_64}
mkdir -p "$W"
gcc -O2 -Wall -o "$W/umode" "$HERE/umode.c" || exit 1

fail=0
check() {	# name, source, libraries, arguments
	if $CC -O2 -fno-builtin -static -o "$W/$1" "$2" $3 &&
	    "$W/umode" "$W/$1" $4 > "$W/$1.out" 2>&1; then
		echo "ok   $1: $(tail -1 "$W/$1.out")"
	else
		echo "FAIL $1"; tail -5 "$W/$1.out"; fail=1
	fi
}
check strtest "$T/libc/strtest.c" "" ""
check ldtest "$T/libc/ldtest.c" "" ""
check ctxtest "$HERE/ctxtest.c" "-mno-red-zone" ""
check tlstest "$T/tls/tlstest.c" "-lmthread" threads
exit $fail
