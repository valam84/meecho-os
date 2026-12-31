#!/bin/bash
# Make the Rust sysroot for MEECHO on x86_64: the standard library that comes
# with the installed rustc (rustup's rust-src component), with the changes in
# port/rust/patches, compiled for x86_64-unknown-meecho.json.
#
#	bash port/rust/sysroot.sh
#
# The result is ~/meecho-rust/sysroot, or $MEECHO_RUST/sysroot; port/rust/cargo
# uses it.  Remade when rustc, a patch, rt.c or the target file is newer.
# Needs the cross toolchain and DESTDIR of port/build-amd64.sh, for libc.
set -euo pipefail
# The caller may be building something of its own somewhere else.
unset CARGO_TARGET_DIR

HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${MEECHO_RUST:-$HOME/meecho-rust}
XT=${XTOOLS:-$HOME/xtools-x86_64}
TARGET=x86_64-unknown-meecho
export PATH=$XT/bin:$PATH RUSTC_BOOTSTRAP=1

command -v rustc cargo >/dev/null || {
	echo "sysroot: no rustc; https://rustup.rs, any 1.100 or later" >&2
	exit 1
}
SRC=$(rustc --print sysroot)/lib/rustlib/src/rust/library
[ -d "$SRC" ] || rustup component add rust-src

stamp=$( { rustc -vV; cat "$HERE/sysroot.sh" "$HERE/$TARGET.json" \
    "$HERE/rt/rt.c" "$HERE"/patches/*.patch; } | sha256sum)
[ -f "$OUT/stamp" ] && [ "$(cat "$OUT/stamp")" = "$stamp" ] && exit 0

mkdir -p "$OUT"
rm -rf "$OUT/src" "$OUT/sysroot" "$OUT/build" "$OUT/stamp"
mkdir -p "$OUT/src" "$OUT/build/src"
cp -r "$SRC" "$OUT/src/library"
for p in "$HERE"/patches/*.patch; do
	patch -s -d "$OUT/src" -p1 < "$p"
done

# The library's own dependencies come from the copies beside it, not from the
# network; a patched one no longer has the checksum it came with.
for d in "$OUT"/src/library/vendor/*/; do
	sed -i 's/"files":{[^}]*}/"files":{}/' "$d/.cargo-checksum.json"
done

lib=$OUT/sysroot/lib/rustlib/$TARGET/lib
mkdir -p "$lib"
x86_64-elf64-minix-gcc -O2 -Wall -Wextra -c "$HERE/rt/rt.c" \
    -o "$OUT/build/rt.o"
x86_64-elf64-minix-ar rcs "$lib/libpthread.a" "$OUT/build/rt.o"
# Libraries NetBSD has and std names; what of them is wanted is in rt.c.
for l in rt execinfo gcc_s; do x86_64-elf64-minix-ar rcs "$lib/lib$l.a"; done

cat > "$OUT/build/Cargo.toml" <<-EOF
	[package]
	name = "empty"
	version = "0.0.0"
	edition = "2024"
	[lib]
	path = "src/lib.rs"
	[profile.release]
	panic = "abort"
EOF
echo '#![no_std]' > "$OUT/build/src/lib.rs"
cd "$OUT/build"
unset CARGO_TARGET_DIR		# the caller's (build-rust.sh), not ours
# Cargo's own way to say where the library's sources are.
__CARGO_TESTS_ONLY_SRC_ROOT=$OUT/src/library \
    cargo build --release --offline -Z json-target-spec \
    --config 'source.crates-io.replace-with="beside"' \
    --config "source.beside.directory='$OUT/src/library/vendor'" \
    -Z build-std=std,panic_abort --target "$HERE/$TARGET.json"
find target/$TARGET/release -name '*.rlib' ! -name 'libempty*' \
    -exec cp {} "$lib/" \;
echo "$stamp" > "$OUT/stamp"
echo "sysroot: $OUT/sysroot"
