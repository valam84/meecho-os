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
	elif SRC=$S OUT=$S timeout 12 sh "$HERE/run.sh" > "$S/out" 2>&1; then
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
radeon_mode.c@s/^	lock(rd, o, 1);/	;/@родной размер без замка
radeon_mode.c@s/^	lock(rd, o, 0);/	;/@замок не снят
radeon_mode.c@s/wr32(rd, SCL_SCALER_ENABLE + o, 0);/;/@масштабирование не выключено
radeon_mode.c@s/wr32(rd, SCL_TAP_CONTROL + o, 0);/;/@фильтр смешивает строки без растяжения
radeon_mode.c@s/wr32(rd, SCL_AUTOMATIC_MODE_CONTROL + o, 0);/;/@автоматический режим фильтра остался
radeon_mode.c@s/wr32(rd, SCL_F_SHARP_CONTROL + o, 0);/;/@резкость фильтра осталась
radeon_mode.c@s/^	SCL_BYPASS_CONTROL, SCL_TAP_CONTROL,/	SCL_BYPASS_CONTROL,/@фильтр прошивки не возвращён
radeon_mode.c@s/^	set_dmif(rd, h->crtc.*/	;/@буферы чтения не возвращены
radeon_mode.c@s/if (rd->crtc\[rd->cur ^ 1\].on)/if (0)/@буфер строк отнят у соседа
radeon_mode.c@s/wr32(rd, GRPH_PITCH + o, rd->pitch \/ 4)/wr32(rd, GRPH_PITCH + o, rd->pitch)/@шаг строки в байтах
radeon_mode.c@s/EXT_OVERSCAN_LEFT_RIGHT + o, 0/EXT_OVERSCAN_TOP_BOTTOM + o, 0/@поля прошивки остались
radeon_mode.c@s/^	VIEWPORT_START, VIEWPORT_SIZE, SCL/	VIEWPORT_START, SCL/@область показа не возвращена
radeon_mode.c@s/^	DMA_RB_CNTL, DMA_CNTL, IH/	IH/@DMA умершей службы не остановлено
radeon_mode.c@s/h->r\[FLIPCTL\]);/0);/@FLIP_CONTROL после родного размера
radeon_mode.c@s/c->hactive < rd->scr_width/0/@негодная ширина панели
radeon_mode.c@s/h->magic != MAGIC/0/@чужая запись в DS
radeon_show.c@s/^	radeon_flip(rd, frame_off(rd, back));/	radeon_flip(rd, frame_off(rd, s->front));/@показан старый кадр
radeon_show.c@s/int back = s->front ^ 1/int back = s->front/@рисует на показанном
radeon_show.c@s/^	area_join(&s->need\[1\], &s->next);/	;/@второй кадр отстал
radeon_show.c@s/^	a->n = 0;$/	;/@DMA и процессор копируют одно и то же
radeon_show.c@s/^	caught_up(rd, s);$/	;/@не ждёт DMA
radeon_show.c@s/^	radeon_area_all(&s->need\[s->front ^ 1\]);/	;/@после отказа DMA кадр неполон
radeon_show.c@s/x1 = (x1 + 1) & ~1u;/x1 \&= ~1u;/@нечётный край
radeon_show.c@s/^	area_join(&s->need\[s->front ^ 1\], a);/	;/@консоль не попала во второй кадр
radeon_show.c@s/if (s->flipping)$/if (0)/@консоль потеряна при смене кадра
radeon_show.c@s/s->front ^= 1;/;/@кадры перепутаны
radeon_dma.c@s/(uint64_t)(to ^ 1) \* rd->frame_size/(uint64_t)to * rd->frame_size/@DMA копирует кадр в себя
radeon_dma.c@s/^	    (uint64_t)y0 \* rd->pitch;/	    0;/@DMA не с той строки
END
wait
cat "$T"/r*
caught=$(cat "$T"/r* | grep -c '^caught')
echo "мутаций $n, поймано $caught"
[ "$caught" = "$n" ]
