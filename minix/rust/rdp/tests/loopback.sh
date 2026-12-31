#!/bin/sh
# Only a loopback listener on an ephemeral port. No installed CA or credentials.
set -eu
cd "$(dirname "$0")/.."
umask 077
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
export RDP_FIXTURES="$dir" MEECHO_RDP_CA="$dir/ca.pem"
sh tests/fixtures.sh "$dir"
cargo test --locked server::tests::round_trip -- --ignored --exact
