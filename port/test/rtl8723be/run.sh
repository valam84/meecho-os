#!/bin/sh
set -eu
cd "$(dirname "$0")"
src=../../../minix/drivers/net
out=${OUT:-$(mktemp -d)}
mkdir -p "$out"
${CC:-cc} -std=gnu11 -Wall -Wextra -Werror -O1 -g -fno-omit-frame-pointer \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$src/rtl8723be" -I"$src/wcn" model.c "$src/rtl8723be/device.c" \
    "$src/rtl8723be/radio.c" "$src/rtl8723be/station.c" "$src/rtl8723be/ccmp.c" \
    "$src/wcn/wcn_mlme.c" "$src/wcn/wcn_wpa.c" -lcrypto -o "$out/model"
"$out/model" "$@"
