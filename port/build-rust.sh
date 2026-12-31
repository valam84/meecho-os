#!/bin/bash
# Build minix/rust for MEECHO on x86_64 and put its programs where the
# ramdisk's Makefile looks for them.
set -euo pipefail
PORT=$(cd "$(dirname "$0")" && pwd)
OBJ=${OBJ:-$HOME/obj-amd64}/minix/rust
STRIP=${XTOOLS:-$HOME/xtools-x86_64}/bin/x86_64-elf64-minix-strip

if ! command -v cargo > /dev/null; then
	echo "no cargo: the system goes without the display server"
	exit 0
fi
cd "$PORT/../minix/rust"
export CARGO_TARGET_DIR=$OBJ/target
# Cargo does not know of the libc its programs are linked with.
if [ "${DESTDIR:-$HOME/dest-amd64}/usr/lib/libc.a" -nt \
    "$OBJ/displayd/displayd" ]; then
	rm -rf "$CARGO_TARGET_DIR"
fi
bash "$PORT/rust/cargo" build --release
for p in displayd windemo uidemo shell term edit; do
	mkdir -p "$OBJ/$p"
	"$STRIP" -o "$OBJ/$p/$p" \
	    "$OBJ/target/x86_64-unknown-meecho/release/$p"
done
