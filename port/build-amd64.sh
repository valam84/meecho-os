#!/bin/bash
# Build MEECHO for x86_64, an ordinary PC, from a clean tree in one command.
#
#	bash port/build-amd64.sh [stage ...]
#
#	xtools	the cross toolchain (its header says which source packages)
#	tools	the NetBSD host tools
#	libc	headers, the C run-time, libc
#	dirs	everything in port/build-list-amd64.txt
#	rust	the display server and the rest of minix/rust; without a Rust
#		toolchain the system is made without them
#	tests	minix/tests, for port/test/x86_64/qemu-suite.py
#	image	the kernel, the ramdisk, kernel.bin and boot.mba
#
# Without arguments: all of them, in this order.  Every stage may be repeated.
# The result runs with "bash releasetools/amd64_ramimage.sh -r"; a disk a PC
# starts from is releasetools/amd64_diskimage.sh.
set -uo pipefail

PORT=$(cd "$(dirname "$0")" && pwd)
export SRCDIR=${SRCDIR:-$(cd "$PORT/.." && pwd)}
export MACHINE=amd64 JOBS=${JOBS:-$(nproc)}
MAKE=$HOME/tools-amd64/bin/nbmake-amd64

[ $# -eq 0 ] && set -- xtools tools libc dirs rust tests image

die() { echo "!!! $*" >&2; exit 1; }

cd "$SRCDIR" || exit 1
for stage; do
	echo "=== $stage"
	case "$stage" in
	xtools)	[ -x "$HOME/xtools-x86_64/bin/x86_64-elf64-minix-gcc" ] ||
		    XARCH=x86_64 bash "$PORT/build-xtools.sh" all ;;
	tools)	bash "$PORT/build-minix.sh" amd64 tools ;;
	libc)	bash "$PORT/tree-includes.sh" &&
		    XARCH=x86_64 bash "$PORT/build-xtools.sh" headers &&
		    bash "$PORT/tree-libs.sh" ;;
	dirs)	bash "$PORT/build-dirs.sh" \
		    $(grep -v '^#' "$PORT/build-list-amd64.txt") ;;
	rust)	bash "$PORT/build-rust.sh" ;;
	tests)	"$MAKE" -C minix/tests obj &&
		    "$MAKE" -C minix/tests -j"$JOBS" LDSTATIC=-static dependall ;;
	image)	"$MAKE" -C minix/kernel obj &&
		    "$MAKE" -C minix/kernel -j"$JOBS" dependall &&
		    bash releasetools/amd64_ramimage.sh -b ;;
	*)	die "no stage $stage" ;;
	esac > "/tmp/meecho-amd64-$stage.log" 2>&1 || {
		grep -E "^FAIL|error:|undefined ref|don't know how" \
		    "/tmp/meecho-amd64-$stage.log" | head -8
		die "$stage failed, see /tmp/meecho-amd64-$stage.log"
	}
done
