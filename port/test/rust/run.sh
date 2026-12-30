#!/bin/bash
# Rust's standard library on MEECHO/x86_64 in QEMU: stdtest, and what the libc
# crate believes against the system's headers (port/rust/abicheck.py).
set -euo pipefail
cd "$(dirname "$0")/stdtest"
TOP=$(cd ../../../.. && pwd)
bash "$TOP/port/rust/cargo" build --release
python3 "$TOP/port/rust/abicheck.py"
python3 "$TOP/port/test/x86_64/qemu-run.py" \
    -f target/x86_64-unknown-meecho/release/stdtest \
    -c 'STDTEST=yes ./stdtest "a b"'
