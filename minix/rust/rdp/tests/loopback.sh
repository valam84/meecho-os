#!/bin/sh
# Only a loopback listener on an ephemeral port. No installed CA or credentials.
set -eu
cd "$(dirname "$0")/.."
umask 077
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
export RDP_FIXTURES="$dir" MEECHO_RDP_CA="$dir/ca.pem"
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=Test-CA \
    -keyout "$dir/ca.key" -out "$dir/ca.pem" 2>"$dir/ca.log"
openssl req -new -newkey rsa:2048 -nodes -subj /CN=localhost \
    -keyout "$dir/test.key" -out "$dir/test.csr" 2>"$dir/key.log"
printf '%s\n' 'subjectAltName=IP:127.0.0.1' 'extendedKeyUsage=serverAuth' >"$dir/extensions"
openssl x509 -req -in "$dir/test.csr" -CA "$dir/ca.pem" -CAkey "$dir/ca.key" \
    -CAcreateserial -days 1 -extfile "$dir/extensions" -out "$dir/test.pem"
{ echo tester; openssl rand -hex 24; } > "$dir/account"
cargo test --locked server::tests::round_trip -- --ignored --exact
