#!/bin/sh
# Мутации службы radeon: правдоподобная ошибка в копии её файлов, которую
# стенд (run.sh) обязан поймать.  Непойманная - дыра в стенде.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$(cd "$HERE/../../../minix/drivers/video/radeon" && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT

one()
{
	n=$1 file=$2 expr=$3 what=$4 S=$T/s$1
	mkdir "$S"; cp "$SRC"/*.c "$SRC"/*.h "$S"
	sed -i "$expr" "$S/$file"
	if cmp -s "$SRC/$file" "$S/$file"; then
		echo "NOT APPLIED  $what"
	elif SRC=$S OUT=$S timeout 20 sh "$HERE/run.sh" > "$S/out" 2>&1; then
		echo "MISSED       $what"
	elif grep -q 'error:' "$S/out"; then
		echo "NO BUILD     $what"
	else
		echo "caught       $what: $(grep -m1 FAIL: "$S/out" ||
		    echo не кончается)"
	fi
}

n=0
while IFS='@' read -r file expr what; do
	n=$((n + 1))
	one $n "$file" "$expr" "$what" > "$T/r$n" &
	[ $((n % $(nproc))) != 0 ] || wait
done <<'END'
radeon_flip.c@s/^	radeon_hdp_flush(rd);/	;/@кадр показан без сброса HDP
radeon_flip.c@s/b ^= 1;/;/@рисует на показанном кадре
radeon_flip.c@s/(uint32_t)(a >> 32)/0/@старшая половина адреса потеряна
radeon_flip.c@s/^	radeon_flip(rd, home);/	;/@кадр прошивки не возвращён
radeon_flip.c@s/FLIP_CONTROL + o, old_flip/FLIP_CONTROL + o, 0/@FLIP_CONTROL не возвращён
radeon_flip.c@s/off\[i\] = rd->room + RADEON_RING/off[i] = rd->room/@адрес кадра не тот, где рисуют
radeon_flip.c@s/if (e > end)/if (0)/@место для кадров поверх кадра прошивки
radeon_flip.c@s/if (c->update & GRPH_UPDATE_LOCK)/if (0)/@замок прошивки не замечен
radeon_flip.c@s/> GRPH_ARRAY_LINEAR_ALIGNED/> 7/@плитка принята за строки
radeon_flip.c@s/& GRPH_SURFACE_UPDATE_PENDING)/\& 0)/@не ждёт начала кадра
radeon_flip.c@s/if (end + need > limit)/if (0)/@места в видеопамяти не проверено
radeon_probe.c@s/rd->scr_addr - rd->vram_bar ==/rd->scr_addr !=/@экран выбран наугад
radeon_probe.c@s/(n - start) & FRAME_COUNT_MASK/n - start/@счётчик кадров через ноль
radeon_dma.c@s/put(d, ((uint32_t)(dst >> 32) \& 0xff) << 16)/put(d, (uint32_t)(dst >> 32))/@старшая часть адреса заливки не на месте
radeon_dma.c@s/	radeon_hdp_flush(rd);$/	;/@кольцо DMA не сброшено в память
radeon_dma.c@s/n = dwords < DMA_MAX_DWORDS/n = 0 \&\& dwords < DMA_MAX_DWORDS/@размер пакета
radeon_dma.c@s/misc | HDP_FLUSH_INVALIDATE_CACHE/misc/@прочитано старое после DMA
radeon_dma.c@s/wr32(rd, DMA_RB_CNTL, RING_LOG2 << 1);/;/@DMA осталось включённым
radeon_dma.c@s/frame_size \/ 4 - 1/frame_size \/ 4/@DMA за концом
radeon_irq.c@s/^	    IH_REQ_NONSNOOP_EN);/	    0);/@кольцо IH в видеопамяти без бита
radeon_irq.c@s/wr32(rd, INT_MASK + o, old_mask);/;/@прерывание кадра не выключено
radeon_irq.c@s/^		radeon_hdp_flush(rd);/		;/@кольцо IH прочитано из кэша
radeon_irq.c@s/rd->cur + 1/rd->cur/@не тот экран в записи IH
radeon_irq.c@s/wr32(rd, INTERRUPT_CNTL, old_int);/;/@INTERRUPT_CNTL не возвращён
END
wait
cat "$T"/r*
caught=$(cat "$T"/r* | grep -c '^caught')
echo "мутаций $n, поймано $caught"
[ "$caught" = "$n" ]
