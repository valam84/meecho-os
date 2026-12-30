#!/bin/bash
# Populate DESTDIR with the directory tree and the headers, the two build
# steps of "distribution" that come before any library. Run after
# build-minix.sh <machine> tools.
#
#	MACHINE=amd64 bash tree-includes.sh	default: evbarm64-el
set -uo pipefail
PORT=$(cd "$(dirname "$0")" && pwd)
SRCDIR=${SRCDIR:-$(cd "$PORT/.." && pwd)}

M=${M:-$SRCDIR}
MACHINE=${MACHINE:-evbarm64-el}
MAKE=$HOME/tools-${MACHINE%%-*}/bin/nbmake-$MACHINE
JOBS=${JOBS:-24}
LOG=$HOME/build-includes.log
cd "$M"
# a subshell, so that "exit 1" ends the build and not this script
(
	echo "=== do-distrib-dirs"
	# Without object directories generated files land in the tree.  With -k
	# and no check: with an external toolchain usr.sbin asks for
	# mdsetimage, which this tree does not have.
	$MAKE -k -j$JOBS obj
	$MAKE -j$JOBS do-distrib-dirs || exit 1
	echo "=== includes"
	$MAKE -j$JOBS includes || exit 1
	echo "=== done"
) > "$LOG" 2>&1
rc=$?
echo "rc=$rc"
grep -n -m1 -B5 -A15 -E "error:|ERROR:|\*\*\* |Error code" "$LOG" || true
tail -5 "$LOG"
exit $rc
