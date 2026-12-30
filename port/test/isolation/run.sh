#!/bin/sh
# Прогнать хостовой стенд двух проверок изоляции: do_munmap() у VM и
# do_vsafecopy() у ядра.
#
#	run.sh			код из рабочего дерева
#	REV=<коммит> run.sh	тот же стенд против кода из коммита
#
# Функции берутся из исходников дословно (от заголовка до закрывающей скобки
# в первом столбце), а то, что они зовут, подставляет стенд.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=${TREE:-$(cd "$HERE/../../.." && pwd)}
CC=${CC:-cc}
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

src() {		# src <файл>
	if [ -n "$REV" ]; then git -C "$TREE" show "$REV:$1"
	else cat "$TREE/$1"; fi
}
func() {	# func <файл> <начало строки заголовка>
	src "$1" | awk -v h="$2" 'index($0, h) == 1 { on = 1 }
	    on { print } on && /^}/ { exit }'
}

{
	func minix/servers/vm/mem_directphys.c 'int phys_mapped_by('
	func minix/servers/vm/mmap.c 'int do_munmap('
	func minix/kernel/system/do_safecopy.c 'int do_vsafecopy('
} > "$OUT/extracted.h"
grep -q '^int do_munmap' "$OUT/extracted.h"
grep -q '^int do_vsafecopy' "$OUT/extracted.h"

$CC -std=gnu99 -Wall -O1 -g -Wno-uninitialized -Wno-maybe-uninitialized \
	-Wno-unused-but-set-variable -Wno-unused-variable -Wno-address \
	-I "$OUT" "$HERE/isotest.c" -o "$OUT/isotest"
"$OUT/isotest"
