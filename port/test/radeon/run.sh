#!/bin/sh
# Хостовый стенд службы radeon: что он проверяет - в начале model.c.
#	sh run.sh		V=1 - ещё и вывод службы
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=${SRC:-$HERE/../../../minix/drivers/video/radeon}
OUT=${OUT:-$(mktemp -d)}
${CC:-gcc} -O2 -g -Wall -Wextra -DRADEON_STAND -I"$SRC" -o "$OUT/radeontest" \
    "$HERE/model.c" "$SRC"/radeon_probe.c "$SRC"/radeon_flip.c \
    "$SRC"/radeon_dma.c "$SRC"/radeon_irq.c
exec "$OUT/radeontest"
