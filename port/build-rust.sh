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

# IronRDP has a separate lockfile and needs crates.io for the first build.
# Installing the program never starts a listener.
if [ "${MEECHO_RDP:-no}" = yes ]; then
	(
		cd rdp
		export CARGO_TARGET_DIR=$OBJ/rdp-target
		bash "$PORT/rust/cargo" build --release --locked
		mkdir -p "$OBJ/rdp"
		"$STRIP" -o "$OBJ/rdp/rdp" \
		    "$CARGO_TARGET_DIR/x86_64-unknown-meecho/release/rdp"
	)
else
	rm -f "$OBJ/rdp/rdp"
fi

# The file manager is a workspace of its own: unlike the rest it is made of
# crates, which come over the network the first time.  Without them the
# system goes without it.
cd files
export CARGO_TARGET_DIR=$OBJ/files-target
if [ "${DESTDIR:-$HOME/dest-amd64}/usr/lib/libc.a" -nt \
    "$OBJ/files/files" ]; then
	rm -rf "$CARGO_TARGET_DIR"
fi
if ! bash "$PORT/rust/cargo" fetch --locked; then
	echo "no crates: the system goes without the file manager"
	rm -f "$OBJ/files/files"
	exit 0
fi
bash "$PORT/rust/cargo" build --release --locked --offline
mkdir -p "$OBJ/files"
"$STRIP" -o "$OBJ/files/files" \
    "$OBJ/files-target/x86_64-unknown-meecho/release/files"
