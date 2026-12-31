#!/bin/bash
# Import the logic of the file manager into external/mit: what of rustyfiles
# and rarchive (both MIT) minix/rust/files is built from.  The checkouts are
# given; what is taken is their HEAD.  The README.meecho beside each dist
# says which commit it was.  MEECHO's changes are commits after the import.
set -euo pipefail
[ $# -eq 2 ] || { echo "usage: $0 rustyfiles rarchive" >&2; exit 1; }
RF=$1 RA=$2
TO=$(cd "$(dirname "$0")/.." && pwd)/external/mit

take() {	# repository, where to, what
	local repo=$1 to=$2
	shift 2
	rm -rf "$to" && mkdir -p "$to"
	git -C "$repo" archive --format=tar HEAD -- "$@" | tar -x -C "$to"
}
core=$(for m in entry sort sortkeys format rename namefilter \
    freedesktop_trash textload tr transfer; do
	echo "crates/rf-core/src/$m.rs"
done)
# shellcheck disable=SC2086
take "$RF" "$TO/rustyfiles/dist" LICENSE $core \
    crates/rf-archive/Cargo.toml crates/rf-archive/src \
    crates/rf-linux/src/ops.rs
take "$RA" "$TO/rarchive/dist" LICENSE README.md Cargo.toml src
git -C "$RF" log -1 --format='rustyfiles %H'
git -C "$RA" log -1 --format='rarchive %H'
