/*
 * Стенд службы radeon: настоящие radeon_probe.c, radeon_flip.c, radeon_dma.c
 * и radeon_irq.c против модели карты.
 *
 * Модель знает то, на чём здесь ошибаются:
 *  - между процессором и видеопамятью стоит HDP: записанное видно карте
 *    только после сброса, а записанное картой видно процессору только после
 *    сброса с битом HDP_MISC_CNTL;
 *  - новый адрес кадра вступает в силу на границе кадра и только по записи
 *    младшей половины; до того стоит бит ожидания;
 *  - DMA исполняет пакеты с кольца, лежащего в видеопамяти;
 *  - прерывание на начало кадра приходит через кольцо IH;
 *  - любая запись мимо списка дозволенных регистров - отказ.
 * После каждой пробы все регистры должны быть как были, а кадр прошивки -
 * нетронут и на экране.
 *
 * Непонимание железа этот стенд не ловит: модель написана по тем же
 * исходникам Linux, что и служба.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "radeon.h"

#define W	320
#define H	200
#define PITCH	(W * 4)
#define VRAM	(4u << 20)
#define FB_BASE	0xf00000000ull
#define HOME	0x10000u		/* смещение кадра прошивки */
#define CRTC	0xc00			/* второй контроллер экрана */
#define BAR	0xc0000000ull
#define FRAME	16683			/* мкс, 59.94 Гц */

static uint32_t reg[0x20000 / 4], reg0[0x20000 / 4];
static uint8_t *cpu, *seen, *gpu;	/* вид процессора, он же на прошлом
					 * сбросе, память карты */
static uint64_t now;			/* мкс */
static uint64_t next_frame;
static uint32_t shown, latched;		/* смещения кадра */
static int pending, frozen, no_latch, irq, dma_dead;
static uint64_t dma_done;
static uint32_t dma_wptr;
static int fails, checks, lines, green, greens, flips;
static uint8_t *still;			/* показанный кадр в миг показа */
static char out[8192];

#define R(r)	reg[(r) / 4]

static void
bad(const char *fmt, ...)
{
	va_list ap;

	if (fails++ > 10)
		return;
	printf("  FAIL: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
}

static void
check(int ok, const char *what)
{
	checks++;
	if (!ok)
		bad("%s", what);
}

/* Кадр целый: все строки одинаковы, полоса одна.  Зелёная ли она. */
static int
whole(const uint8_t *f)
{
	const uint32_t *p = (const uint32_t *)f;
	int x, y, runs = 0, g = 0;

	for (y = 1; y < H; y++)
		if (memcmp(f, f + y * PITCH, PITCH) != 0)
			return -1;
	for (x = 0; x < W; x++) {
		if (p[x] == 0x40c060) {
			g = 1;
			runs += x == 0 || p[x - 1] != p[x];
		}
	}
	return runs > 1 ? -1 : g;
}

static void
frame_start(void)
{
	int g;

	if (shown != HOME && green && memcmp(still, gpu + shown, PITCH * H))
		bad("рисовали на показанном кадре");
	if (pending && !no_latch) {
		shown = latched;
		pending = 0;
		flips++;
	}
	if (!frozen)
		R(CRTC_STATUS_FRAME_COUNT + CRTC) =
		    (R(CRTC_STATUS_FRAME_COUNT + CRTC) + 1) & 0xffffff;
	memcpy(still, gpu + shown, PITCH * H);
	g = shown == HOME ? 0 : whole(still);
	if (g > 0) {
		green = 1;
		greens++;
	}
	if (green && g < 0)
		bad("на экране рваный кадр");
	if (shown == HOME)
		green = 0;

	if (R(INT_MASK + CRTC) & VBLANK_INT_MASK) {
		R(VBLANK_STATUS + CRTC) |= VBLANK_OCCURRED;
		if ((R(IH_RB_CNTL) & 1) && (R(IH_CNTL) & ENABLE_INTR)) {
			uint32_t w = R(IH_RB_WPTR), *e;
			uint64_t a = ((uint64_t)R(IH_RB_BASE) << 8) - FB_BASE;

			if (a > VRAM - 4096 ||
			    !(R(INTERRUPT_CNTL) & IH_REQ_NONSNOOP_EN) ||
			    (R(INTERRUPT_CNTL) & IH_DUMMY_RD_OVERRIDE)) {
				bad("IH настроен неверно");
				return;
			}
			e = (uint32_t *)(gpu + a + w);
			e[0] = 2;		/* второй контроллер */
			e[1] = 0;
			R(IH_RB_WPTR) = (w + 16) & 4095;
			irq = 1;
		}
	}
}

static uint8_t *
vram(uint64_t a, uint64_t n)
{
	a &= 0xffffffffffull;
	if (a < FB_BASE || a - FB_BASE + n > VRAM) {
		bad("DMA мимо видеопамяти: %llx", (unsigned long long)a);
		return NULL;
	}
	if (a - FB_BASE < HOME + PITCH * H && a - FB_BASE + n > HOME) {
		bad("DMA по кадру прошивки");
		return NULL;
	}
	return gpu + (a - FB_BASE);
}

static void
dma_go(void)
{
	uint32_t r = R(DMA_RB_RPTR) / 4, h, n, i, *ring, a[4], *d, *s;
	uint32_t size = 1u << (R(DMA_RB_CNTL) >> 1 & 31);

	ring = (uint32_t *)vram((uint64_t)R(DMA_RB_BASE) << 8, size * 4);
	if (ring == NULL)
		return;
	while (r != dma_wptr / 4) {
		h = ring[r];
		n = h & 0xfffff;
		for (i = 0; i < 4; i++)
			a[i] = ring[(r + 1 + i) % size];
		switch (h >> 28) {
		case DMA_PACKET_NOP:
			r = (r + 1) % size;
			continue;
		case DMA_PACKET_FENCE:
			d = (uint32_t *)vram(a[0] | (uint64_t)a[1] << 32, 4);
			if (d != NULL)
				*d = a[2];
			r = (r + 4) % size;
			continue;
		case DMA_PACKET_CONSTANT_FILL:
			d = (uint32_t *)vram(a[0] | (uint64_t)(a[2] >> 16)
			    << 32, n * 4ull);
			for (i = 0; d != NULL && i < n; i++)
				d[i] = a[1];
			r = (r + 4) % size;
			continue;
		case DMA_PACKET_COPY:
			d = (uint32_t *)vram(a[0] | (uint64_t)a[2] << 32,
			    n * 4ull);
			s = (uint32_t *)vram(a[1] | (uint64_t)a[3] << 32,
			    n * 4ull);
			if (d != NULL && s != NULL)
				memmove(d, s, n * 4ull);
			r = (r + 5) % size;
			continue;
		default:
			bad("DMA: неизвестный пакет %08x", h);
			return;
		}
	}
	R(DMA_RB_RPTR) = r * 4;
	R(DMA_STATUS_REG) |= DMA_IDLE;
}

uint64_t
radeon_now(void)
{
	now++;
	if (dma_done != 0 && now >= dma_done) {
		dma_done = 0;
		if (!dma_dead)
			dma_go();
	}
	while (now >= next_frame) {
		next_frame += FRAME;
		frame_start();
	}
	return now;
}

static void
flush(void)
{
	uint32_t *c = (uint32_t *)cpu, *s = (uint32_t *)seen,
	    *g = (uint32_t *)gpu;
	size_t i;

	for (i = 0; i < VRAM / 4; i++) {
		if (c[i] != s[i])
			g[i] = c[i];
		if (R(HDP_MISC_CNTL) & HDP_FLUSH_INVALIDATE_CACHE)
			c[i] = g[i];
		s[i] = c[i];
	}
}

uint32_t
rd32(const struct radeon *rd, uint32_t r)
{
	(void)rd;
	radeon_now();
	if (r == GRPH_UPDATE + CRTC)
		return R(r) | (pending ? GRPH_SURFACE_UPDATE_PENDING : 0);
	return R(r);
}

void
wr32(struct radeon *rd, uint32_t r, uint32_t v)
{
	static const uint32_t may[] = {
		HDP_MEM_COHERENCY_FLUSH_CNTL, HDP_MISC_CNTL,
		GRPH_PRIMARY_SURFACE_ADDRESS + CRTC,
		GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + CRTC,
		GRPH_FLIP_CONTROL + CRTC, INT_MASK + CRTC,
		VBLANK_STATUS + CRTC, IH_RB_CNTL, IH_RB_BASE, IH_RB_RPTR,
		IH_RB_WPTR, IH_CNTL, INTERRUPT_CNTL, INTERRUPT_CNTL2,
		DMA_RB_CNTL, DMA_RB_BASE, DMA_RB_RPTR, DMA_RB_WPTR,
		DMA_RB_RPTR_ADDR_HI, DMA_RB_RPTR_ADDR_LO, DMA_IB_CNTL,
		DMA_CNTL, DMA_SEM_INCOMPLETE_TIMER_CNTL,
		DMA_SEM_WAIT_FAIL_TIMER_CNTL
	};
	unsigned i;

	(void)rd;
	radeon_now();
	for (i = 0; i < sizeof(may) / sizeof(may[0]); i++)
		if (may[i] == r)
			break;
	if (i == sizeof(may) / sizeof(may[0])) {
		bad("запись в чужой регистр %05x", r);
		return;
	}
	if (r == HDP_MEM_COHERENCY_FLUSH_CNTL) {
		flush();
		return;
	}
	if (r == VBLANK_STATUS + CRTC) {
		if (v & VBLANK_ACK)
			R(r) &= ~VBLANK_OCCURRED;
		return;
	}
	R(r) = v;
	if (r == GRPH_PRIMARY_SURFACE_ADDRESS + CRTC) {
		uint64_t a = (uint64_t)R(GRPH_PRIMARY_SURFACE_ADDRESS_HIGH +
		    CRTC) << 32 | v;

		if (a < FB_BASE || a - FB_BASE + PITCH * H > VRAM)
			bad("экран мимо видеопамяти: %llx",
			    (unsigned long long)a);
		else {
			latched = (uint32_t)(a - FB_BASE);
			pending = 1;
		}
	}
	if (r == DMA_RB_WPTR && (R(DMA_RB_CNTL) & DMA_RB_ENABLE)) {
		dma_wptr = v;
		dma_done = now + 300;
		R(DMA_STATUS_REG) &= ~DMA_IDLE;
	}
}

volatile void *
radeon_map_vram(struct radeon *rd, uint32_t off, size_t size)
{
	if (off + (uint64_t)size > rd->vram_bar_size)
		return NULL;
	return cpu + off;
}

void
radeon_say(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	lines++;
	/* "radeon: " и перевод строки; 1080p - 120 знаков в строке. */
	if (n < 1 || line[n - 1] != '\n' || n - 1 + 8 > 119)
		bad("строка не для экрана, %d: %s", n, line);
	strncat(out, line, sizeof(out) - strlen(out) - 1);
	if (getenv("V") != NULL)
		printf("radeon: %s", line);
}

static struct radeon
fresh(void)
{
	struct radeon rd;
	uint32_t i;

	memset(reg, 0, sizeof(reg));
	R(MC_VM_FB_LOCATION) = 0x0f1f0f00;
	R(CONFIG_MEMSIZE) = VRAM >> 20;
	R(CRTC_CONTROL + CRTC) = 1;
	R(CRTC_H_TOTAL + CRTC) = 399;
	R(CRTC_V_TOTAL + CRTC) = 224;
	R(CRTC_V_BLANK_START_END + CRTC) = 10 << 16 | (10 + H);
	R(GRPH_ENABLE + CRTC) = 1;
	R(GRPH_CONTROL + CRTC) = GRPH_DEPTH_32BPP;
	R(GRPH_PITCH + CRTC) = W;
	R(GRPH_X_END + CRTC) = W;
	R(GRPH_Y_END + CRTC) = H;
	R(VIEWPORT_SIZE + CRTC) = W << 16 | H;
	R(GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + CRTC) = FB_BASE >> 32;
	R(GRPH_PRIMARY_SURFACE_ADDRESS + CRTC) = (uint32_t)FB_BASE + HOME;
	R(GRPH_FLIP_CONTROL + CRTC) = 1;
	R(CRTC_STATUS_FRAME_COUNT + CRTC) = 0xfffff0;	/* перейдёт через 0 */
	R(DMA_STATUS_REG) = DMA_IDLE;
	R(DMA_CNTL) = TRAP_ENABLE;
	R(INTERRUPT_CNTL) = IH_DUMMY_RD_OVERRIDE;
	R(DIG_BE_EN_CNTL + 0xc00) = 1;
	R(DIG_BE_CNTL + 0xc00) = 0x200;
	R(DC_HPD1_INT_STATUS + 12) = DC_HPDx_SENSE;
	memcpy(reg0, reg, sizeof(reg));

	for (i = 0; i < VRAM; i++)
		gpu[i] = (uint8_t)(i * 7 + (i >> 9));
	/* Начало BIOS карты: заголовок ATOM и строка. */
	memcpy(gpu, "\x55\xaa", 2);
	memcpy(gpu + 0x48, "\x00\x02", 2);
	memcpy(gpu + 0x204, "ATOM", 4);
	memcpy(gpu + 0x210, "\x00\x03", 2);
	strcpy((char *)gpu + 0x300, "\r\nstand BIOS\r\n");
	memcpy(cpu, gpu, VRAM);
	memcpy(seen, gpu, VRAM);

	pending = frozen = no_latch = irq = dma_dead = green = greens = flips = 0;
	dma_done = 0;
	shown = HOME;
	next_frame = now + 5000;
	lines = 0;
	out[0] = '\0';

	memset(&rd, 0, sizeof(rd));
	rd.vram_bar = BAR;
	rd.vram_bar_size = VRAM;
	rd.scr_addr = BAR + HOME;
	rd.scr_width = W;
	rd.scr_height = H;
	rd.scr_pitch = PITCH;
	rd.scr_bpp = 32;
	return rd;
}

/* Всё как было до пробы, кроме счётчиков карты и остатков выключенных колец. */
static void
restored(const char *what)
{
	static const uint32_t keep[] = {
		GRPH_PRIMARY_SURFACE_ADDRESS + CRTC,
		GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + CRTC,
		GRPH_FLIP_CONTROL + CRTC, INT_MASK + CRTC, HDP_MISC_CNTL,
		INTERRUPT_CNTL, INTERRUPT_CNTL2, IH_CNTL, DMA_CNTL
	};
	uint64_t t = now + 2 * FRAME;
	unsigned i;

	while (radeon_now() < t)
		;
	checks++;
	for (i = 0; i < sizeof(keep) / sizeof(keep[0]); i++)
		if (reg[keep[i] / 4] != reg0[keep[i] / 4])
			bad("%s: регистр %05x остался %x, был %x", what,
			    keep[i], reg[keep[i] / 4], reg0[keep[i] / 4]);
	if ((R(DMA_RB_CNTL) & 1) || (R(IH_RB_CNTL) & 1))
		bad("%s: кольцо осталось включённым", what);
	if (shown != HOME && !no_latch)
		bad("%s: на экране не кадр прошивки", what);
	for (i = 0; i < HOME + PITCH * H; i++)
		if (i > 0x400 && cpu[i] != (uint8_t)(i * 7 + (i >> 9))) {
			bad("%s: испорчен байт прошивки %x", what, i);
			break;
		}
}

static void
refused(const char *name, void (*breakit)(struct radeon *), const char *why)
{
	struct radeon rd = fresh();

	breakit(&rd);
	memcpy(reg0, reg, sizeof(reg));
	radeon_look(&rd);
	radeon_flip_test(&rd, 1);
	radeon_dma_test(&rd);
	checks++;
	if (strstr(out, why) == NULL || strstr(out, "FLIP: not tried") == NULL
	    || strstr(out, "DMA: not tried") == NULL)
		bad("%s: сказано не то: %s", name, out);
	if (memcmp(reg, reg0, GRPH_ENABLE) != 0 ||
	    shown != HOME || pending)
		bad("%s: карту тронули", name);
}

static void tiled(struct radeon *rd) { (void)rd;
	R(GRPH_CONTROL + CRTC) |= 4 << 20; }
static void deep(struct radeon *rd) { (void)rd;
	R(GRPH_CONTROL + CRTC) |= 1 << 8; }
static void locked(struct radeon *rd) { (void)rd;
	R(GRPH_UPDATE + CRTC) = GRPH_UPDATE_LOCK; }
static void stands(struct radeon *rd) { (void)rd; frozen = 1; }
static void nobody(struct radeon *rd) { rd->scr_addr += 4096; }
static void small(struct radeon *rd) { rd->vram_bar_size = 1 << 20; }
static void pitch(struct radeon *rd) { rd->scr_pitch += 64; }

int
main(void)
{
	struct radeon rd;
	uint64_t t;
	unsigned n = 0, i;

	cpu = malloc(VRAM);
	seen = malloc(VRAM);
	gpu = malloc(VRAM);
	still = malloc(PITCH * H);

	/* Отчёт: только чтение, верные числа, один экран. */
	rd = fresh();
	check(radeon_look(&rd) == 0, "карта опознана");
	radeon_report(&rd);
	check(memcmp(reg + 0x100, reg0 + 0x100, 0x5000) == 0,
	    "отчёт ничего не записал");
	check(rd.cur == 1, "экран найден по адресу кадра загрузчика");
	check(rd.mhz > 59900 && rd.mhz < 59980, "частота кадров");
	check(strstr(out, "\"stand BIOS\"") != NULL, "строка BIOS карты");
	check(strstr(out, "400x225 with blanking, 200 lines") != NULL,
	    "размеры кадра");
	check(strstr(out, "output 1: on") != NULL, "выход");
	check(lines <= 20, "отчёт помещается на экран");

	/* Показ кадров. */
	radeon_flip_test(&rd, 2);
	check(strstr(out, "FLIP: 119 frames shown, 0 not in step") != NULL,
	    "кадры показаны без пропусков");
	check(flips >= 120, "карта показала каждый");
	check(greens >= 118, "и на каждом была целая полоса");
	restored("показ");

	/* DMA. */
	radeon_dma_test(&rd);
	check(strstr(out, "DMA: right") != NULL, "заливка и копирование");
	restored("DMA");

	/* Прерывания. */
	radeon_irq_start(&rd, 1);
	t = now + 1000000;
	i = 0;
	while (radeon_now() < t)
		if (irq) {
			irq = 0;
			i++;
			n += radeon_irq_take(&rd);
		}
	radeon_irq_stop(&rd);
	check(n >= 59 && n <= 60 && i == n, "прерывание на каждый кадр");
	/* Задержался на пять кадров - ни один не потерян. */
	radeon_irq_start(&rd, 1);
	for (t = now + 5 * FRAME; radeon_now() < t; )
		;
	check(radeon_irq_take(&rd) == 5, "накопленные кадры");
	radeon_irq_stop(&rd);
	restored("прерывания");
	check(strstr(out, "FAILED") == NULL, "отказов не было");

	/* Экраны, которых трогать нельзя. */
	refused("плитка", tiled, "tiled");
	refused("не 32 бита", deep, "32-bit");
	refused("замок", locked, "locked");
	refused("стоит", stands, "stands still");
	refused("чужой кадр", nobody, "no screen shows");
	refused("нет места", small, "no room");
	refused("другой шаг строки", pitch, "size is not");

	/* Карта не слушается: сказать об этом и вернуть всё на место. */
	rd = fresh();
	radeon_look(&rd);
	no_latch = 1;
	radeon_flip_test(&rd, 1);
	check(strstr(out, "FLIP: FAILED: the screen did not") != NULL,
	    "адрес не принят - отказ назван");
	restored("отказ показа");
	rd = fresh();
	radeon_look(&rd);
	dma_dead = 1;
	radeon_dma_test(&rd);
	check(strstr(out, "DMA: FAILED: the fill did not end") != NULL,
	    "DMA молчит - отказ назван");
	restored("отказ DMA");

	/* Регистров нет вовсе. */
	rd = fresh();
	memset(reg, 0xff, sizeof(reg));
	check(radeon_look(&rd) != 0, "молчащая карта - отказ");

	printf("radeon: проверок %d, отказов %d\n", checks, fails);
	return fails != 0;
}
