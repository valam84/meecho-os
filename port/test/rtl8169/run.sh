#!/bin/sh
#
# Build and run the rtl8169 host stand (rtltest.c): the driver's own file
# against a model of the card.
#
#   sh run.sh          the checks, quiet
#   sh run.sh -v       every check
#
# SRC is the driver's directory; mutate.sh points it at a mutated copy.
set -e
HERE=${HERE:-$(cd "$(dirname "$0")" && pwd)}
SRC=${SRC:-$HERE/../../../minix/drivers/net/rtl8169}
OBJ=${OBJ:-${TMPDIR:-/tmp}/rtl8169test}
mkdir -p "$OBJ"
${CC:-gcc} -std=gnu99 -O1 -g -Wall -Wno-unused-parameter \
    -Wno-unused-function -I"$HERE/stubs" -I"$SRC" \
    -DDRIVER="\"$SRC/rtl8169.c\"" "$HERE/rtltest.c" -o "$OBJ/rtltest"
timeout 60 "$OBJ/rtltest" "$@"
