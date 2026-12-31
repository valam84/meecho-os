/*
 * Стенд служб radeon и radeon_fb: настоящие radeon_probe.c, radeon_flip.c,
 * radeon_dma.c, radeon_irq.c, radeon_mode.c и radeon_show.c против модели
 * карты.
 *
 * Модель знает то, на чём здесь ошибаются:
 *  - между процессором и видеопамятью стоит HDP: записанное видно карте
 *    только после сброса, а записанное картой видно процессору только после
 *    сброса с битом HDP_MISC_CNTL;
 *  - новый адрес кадра вступает в силу на границе кадра и только по записи
 *    младшей половины; до того стоит бит ожидания;
 *  - DMA исполняет пакеты с кольца, лежащего в видеопамяти;
 *  - прерывание на начало кадра приходит через кольцо IH;
 *  - размер кадра, область показа и масштабирование берутся с границы кадра,
 *    и под замком (GRPH_UPDATE, SCL_UPDATE) - прежние: экран видит либо
 *    настройку прошивки, либо родную, целиком;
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

/* Панель крупнее кадра прошивки: родной размер и показ (radeon_fb). */
#define NW	640
#define NH	400
#define NP	(NW * 4)
static const uint16_t view[] = {
	GRPH_X_START, GRPH_Y_START, GRPH_X_END, GRPH_Y_END, GRPH_PITCH,
	GRPH_SURFACE_OFFSET_X, GRPH_SURFACE_OFFSET_Y, DESKTOP_HEIGHT,
	VIEWPORT_START, VIEWPORT_SIZE, SCL_SCALER_ENABLE,
	EXT_OVERSCAN_LEFT_RIGHT, EXT_OVERSCAN_TOP_BOTTOM, PRIORITY_A_CNT,
	PRIORITY_B_CNT, SCL_TAP_CONTROL, SCL_AUTOMATIC_MODE_CONTROL,
	SCL_F_SHARP_CONTROL, SCL_BYPASS_CONTROL, DC_LB_MEMORY_SPLIT
};
#define NVIEW	(sizeof(view) / sizeof(view[0]))
/* Без растяжения фильтр обязан быть снят весь: с одним SCL_SCALER_ENABLE = 0
 * панель ноутбука показала нечёткую и двойную картинку. */
static uint32_t native[NVIEW] = {
	0, 0, NW, NH, NW, 0, 0, NH, 0, NW << 16 | NH, 0, 0, 0,
	0x11 | PRIORITY_ALWAYS_ON, 0x22 | PRIORITY_ALWAYS_ON,
	0, 0, 0, 0, 0
};
static uint32_t used[NVIEW];		/* с чем идёт этот кадр */
static int panel, is_native, natives, guard;
static uint8_t *native_still;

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

/* Настройка, взятая на границе кадра, и что с ней видно. */
static void
panel_frame(void)
{
	unsigned i, home = 0, nat = 0;

	if (is_native && guard && memcmp(native_still, gpu + shown, NP * NH))
		bad("рисовали на показанном кадре");
	if ((R(GRPH_UPDATE + CRTC) & GRPH_UPDATE_LOCK) ||
	    (R(SCL_UPDATE + CRTC) & SCL_UPDATE_LOCK))
		return;
	if (pending && !no_latch) {
		shown = latched;
		pending = 0;
		flips++;
	}
	for (i = 0; i < NVIEW; i++) {
		used[i] = R(view[i] + CRTC);
		home += used[i] == reg0[(view[i] + CRTC) / 4];
		nat += used[i] == native[i];
	}
	if (!(home == NVIEW && shown == HOME) &&
	    !(nat == NVIEW && shown != HOME) && !no_latch)
		bad("на экране смесь настроек: %u от прошивки, %u родных, "
		    "кадр %x", home, nat, shown);
	is_native = nat == NVIEW;
	if (is_native) {
		natives++;
		memcpy(native_still, gpu + shown, NP * NH);
	}
}

static void
frame_start(void)
{
	int g;

	if (panel) {
		panel_frame();
		R(CRTC_STATUS_FRAME_COUNT + CRTC)++;
		goto interrupt;
	}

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

interrupt:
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
	uint8_t *c = cpu, *s = seen, *g = gpu;
	uint32_t *cw, *sw, *gw;
	size_t i, j, page = 4096;
	int inval = R(HDP_MISC_CNTL) & HDP_FLUSH_INVALIDATE_CACHE;

	for (i = 0; i < VRAM; i += page) {
		if (memcmp(c + i, s + i, page) != 0) {
			cw = (uint32_t *)(c + i);
			sw = (uint32_t *)(s + i);
			gw = (uint32_t *)(g + i);
			for (j = 0; j < page / 4; j++)
				if (cw[j] != sw[j])
					gw[j] = cw[j];
			memcpy(s + i, c + i, page);
		}
		if (inval && memcmp(c + i, g + i, page) != 0) {
			memcpy(c + i, g + i, page);
			memcpy(s + i, g + i, page);
		}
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
		DMA_SEM_WAIT_FAIL_TIMER_CNTL, DMIF_BUFFER_CONTROL(CRTC / 0xc00)
	};
	unsigned i, ok = r == GRPH_UPDATE + CRTC || r == SCL_UPDATE + CRTC;

	(void)rd;
	radeon_now();
	for (i = 0; i < NVIEW; i++)
		ok |= r == (uint32_t)view[i] + CRTC;
	if (panel && ok) {
		if (r != GRPH_UPDATE + CRTC && r != SCL_UPDATE + CRTC &&
		    (!(R(GRPH_UPDATE + CRTC) & GRPH_UPDATE_LOCK) ||
		    !(R(SCL_UPDATE + CRTC) & SCL_UPDATE_LOCK)))
			bad("регистр %05x записан без замка", r);
		R(r) = v & ~(r == GRPH_UPDATE + CRTC ?
		    GRPH_SURFACE_UPDATE_PENDING : 0);
		return;
	}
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

		if (a < FB_BASE || a - FB_BASE + (panel ?
		    R(GRPH_PITCH + CRTC) * 4 * R(GRPH_Y_END + CRTC) :
		    PITCH * H) > VRAM)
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
	R(CRTC_H_BLANK_START_END + CRTC) = 20 << 16 | (20 + W);
	panel = is_native = natives = guard = 0;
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

/* Кадр прошивки 320x200, растянутый картой на панель 640x400. */
static struct radeon
stretched(void)
{
	struct radeon rd = fresh();

	R(CRTC_H_TOTAL + CRTC) = 799;
	R(CRTC_V_TOTAL + CRTC) = 449;
	R(CRTC_H_BLANK_START_END + CRTC) = 20 << 16 | (20 + NW);
	R(CRTC_V_BLANK_START_END + CRTC) = 10 << 16 | (10 + NH);
	R(SCL_SCALER_ENABLE + CRTC) = 1;
	R(SCL_TAP_CONTROL + CRTC) = 0x303;
	R(SCL_AUTOMATIC_MODE_CONTROL + CRTC) = 0x11;
	R(SCL_F_SHARP_CONTROL + CRTC) = 0x1212;
	R(SCL_BYPASS_CONTROL + CRTC) = 1;
	R(DMIF_BUFFER_CONTROL(CRTC / 0xc00)) = 1 | DMIF_BUFFERS_COMPLETED;
	R(DESKTOP_HEIGHT + CRTC) = H;
	R(EXT_OVERSCAN_LEFT_RIGHT + CRTC) = 4 << 16 | 4;
	R(EXT_OVERSCAN_TOP_BOTTOM + CRTC) = 2 << 16 | 2;
	R(PRIORITY_A_CNT + CRTC) = 0x11;
	R(PRIORITY_B_CNT + CRTC) = 0x22;
	R(DMA_CNTL) = TRAP_ENABLE;
	memcpy(reg0, reg, sizeof(reg));
	panel = 1;
	return rd;
}

static void
frames(unsigned n)
{
	uint64_t t = now + n * FRAME;

	while (radeon_now() < t)
		;
}

static void
at_home(const char *what)
{
	unsigned i;

	frames(2);
	for (i = 0; i < NVIEW; i++)
		if (used[i] != reg0[(view[i] + CRTC) / 4])
			bad("%s: на экране не настройка прошивки (%05x)", what,
			    view[i]);
	restored(what);
}

static uint32_t src[NW * NH];

static int
screen_is(const uint32_t *p)
{
	return memcmp(gpu + shown, p, NP * NH) == 0;
}

static void
paint(uint32_t x0, uint32_t y0, uint32_t w, uint32_t h, uint32_t v)
{
	uint32_t x, y;

	for (y = y0; y < y0 + h && y < NH; y++)
		for (x = x0; x < x0 + w && x < NW; x++)
			src[y * NW + x] = v + x * 7 + y;
}

static struct radeon_show show;
static struct radeon_home home;
static uint64_t by_cpu;

static struct radeon rd;		/* radeon_dma.c помнит адрес */

static void
begun(int dma)
{
	rd = stretched();

	radeon_look(&rd);
	radeon_want_native(&rd);
	check(radeon_room(&rd) == NULL, "место для родных кадров");
	check(rd.width == NW && rd.height == NH && rd.pitch == NP,
	    "родной размер взят у развёртки");
	radeon_keep(&rd, &home);
	paint(0, 0, NW, NH, 0x100000);
	radeon_show_init(&rd, &show, (uint8_t *)src);
	radeon_native(&rd, rd.room + RADEON_RING);
	check(radeon_flip_wait(&rd, 200000) == 0, "родной кадр принят");
	frames(1);
	check(is_native && screen_is(src), "и он на экране");
	if (dma)
		check(radeon_dma_start(&rd) == 0, "DMA запущено"),
		    show.dma = 1;
}

/* 200 кадров разного размера: каждый целиком и по порядку. */
static void
shows(int dma)
{
	static uint32_t sent[2][NW * NH];
	struct radeon_area a;
	uint64_t seq = 0, seen_seq = 0;
	unsigned i, s, waits = 0, r;

	begun(dma);

	guard = 1;
	srand(7);
	while (seq < 200) {
		if (show.queued) {
			/* Как в службе: ждать, пока src не освободится. */
			check(radeon_present(&rd, &show, &a, 999) == -1,
			    "третий кадр не взят");
			waits++;
		}
		while (show.queued) {
			radeon_now();
			r = radeon_progress(&rd, &show);
			if (r & RADEON_SHOWN) {
				check(show.seq == ++seen_seq, "по порядку");
				if (!screen_is(sent[seen_seq & 1]))
					bad("на экране не кадр %u",
					    (unsigned)seen_seq);
			}
		}
		seq++;
		a.n = 0;
		if (seq % 13 == 0) {
			paint(0, 0, NW, NH, seq << 16);
			radeon_area_all(&a);
		} else for (s = 1 + rand() % (seq % 7 ? 3 : 40); s > 0; s--) {
			int x = rand() % (NW + 40) - 20,
			    y = rand() % (NH + 40) - 20;
			unsigned w = rand() % (seq % 5 ? 60 : NW),
			    h = rand() % (seq % 5 ? 60 : NH);

			paint(x < 0 ? 0 : x, y < 0 ? 0 : y, x < 0 ?
			    (x + (int)w > 0 ? x + w : 0) : w, y < 0 ?
			    (y + (int)h > 0 ? y + h : 0) : h, seq << 16 | s);
			radeon_area_add(&rd, &a, x, y, w, h);
		}
		memcpy(sent[seq & 1], src, sizeof(src));
		check(radeon_present(&rd, &show, &a, seq) == 0, "кадр взят");
	}
	for (i = 0; i < 4 * FRAME; i++) {
		radeon_now();
		if (radeon_progress(&rd, &show) & RADEON_SHOWN)
			if (!screen_is(sent[++seen_seq & 1]))
				bad("на экране не кадр %u", (unsigned)seen_seq);
	}
	check(seen_seq == 200 && show.seq == 200, "показаны все");
	check(waits > 190, "рисующий идёт со скоростью экрана");
	if (!dma)
		by_cpu = show.pixels;
	else
		check(show.pixels < by_cpu * 3 / 4, "процессор копирует меньше");
	check(dma ? show.dmas > 10 : show.dmas == 0, "DMA при большой разнице");
	guard = 0;

	/* Консоль: прямо на экран, и после смены кадра - тоже. */
	radeon_show_rest(&rd, &show);
	paint(5, 100, 301, 16, 0x777777);
	a.n = 0;
	radeon_area_add(&rd, &a, 0, 100, NW, 16);
	radeon_direct(&rd, &show, &a);
	check(screen_is(src), "консоль видна сразу");
	a.n = 0;
	check(radeon_present(&rd, &show, &a, 201) == 0, "пустой кадр");
	paint(9, 200, 30, 16, 0x555555);
	radeon_area_add(&rd, &a, 9, 200, 30, 16);
	radeon_direct(&rd, &show, &a);
	frames(1);
	radeon_progress(&rd, &show);
	check(screen_is(src), "и во время смены кадра");
	radeon_restore(&rd, &home);
	at_home(dma ? "показ через DMA" : "показ процессором");
}

static void
native_tests(void)
{
	struct radeon_area a;
	unsigned i;

	shows(0);
	shows(1);

	/* Служба умерла посреди показа: следующая вернёт экран. */
	begun(1);
	radeon_irq_start(&rd, 1);
	radeon_area_all(&a);
	radeon_present(&rd, &show, &a, 1);
	check(radeon_restore(&rd, &home) == 0, "возврат после смерти");
	at_home("возврат после смерти");
	home.magic = 0;
	check(radeon_restore(&rd, &home) != 0, "чужая запись не возвращается");

	/* DMA замолчало: кадры идут дальше, их копирует процессор. */
	begun(1);
	dma_dead = 1;
	for (i = 1; i < 6; i++) {
		/* Первый целиком, дальше понемногу: чего не скопировало DMA,
		 * то должен вспомнить процессор. */
		a.n = 0;
		if (i == 1)
			radeon_area_all(&a);
		else
			radeon_area_add(&rd, &a, 40 * i, 8, 8, 8);
		paint(i == 1 ? 0 : 40 * i, i == 1 ? 0 : 8, i == 1 ? NW : 8,
		    i == 1 ? NH : 8, i << 16);
		check(radeon_present(&rd, &show, &a, i) == 0, "кадр взят");
		frames(2);
		radeon_progress(&rd, &show);
		check(screen_is(src), "кадр цел и без DMA");
	}
	check(!show.dma && strstr(out, "the processor copies") != NULL,
	    "отказ DMA назван");
	radeon_restore(&rd, &home);
	at_home("отказ DMA при показе");

	/* Адрес не принят: возврат. */
	rd = stretched();
	radeon_look(&rd);
	radeon_want_native(&rd);
	radeon_room(&rd);
	radeon_keep(&rd, &home);
	no_latch = 1;
	radeon_show_init(&rd, &show, (uint8_t *)src);
	radeon_native(&rd, rd.room + RADEON_RING);
	check(radeon_flip_wait(&rd, 200000) != 0, "отказ замечен");
	radeon_restore(&rd, &home);
	no_latch = 0;
	at_home("родной кадр не принят");

	/* Весь буфер строк, по просьбе, и назад. */
	begun(0);
	native[NVIEW - 1] = DC_LB_MEMORY_WHOLE;
	/* Кадр между двумя замками - родной, но ещё с прежним буфером. */
	no_latch = 1;
	radeon_native_buffers(&rd);
	no_latch = 0;
	frames(2);
	check(is_native, "буфер строк отдан весь");
	check((R(DMIF_BUFFER_CONTROL(CRTC / 0xc00)) & 0xf) == 2,
	    "буферов чтения два");
	radeon_restore(&rd, &home);
	at_home("буфер строк возвращён");
	native[NVIEW - 1] = 0;
	check((R(DMIF_BUFFER_CONTROL(CRTC / 0xc00)) & 0xf) == 1,
	    "и буферы чтения");
	begun(0);
	R(CRTC_CONTROL) |= CRTC_MASTER_EN;
	radeon_look(&rd);
	i = R(DC_LB_MEMORY_SPLIT + CRTC);
	radeon_native_buffers(&rd);
	check(R(DC_LB_MEMORY_SPLIT + CRTC) == i, "чужая половина не тронута");

	/* Панель уже показывает кадр прошивки без растяжения. */
	rd = fresh();
	radeon_look(&rd);
	radeon_want_native(&rd);
	check(rd.width == W && rd.height == H && rd.pitch == PITCH,
	    "растягивать нечего");
	/* И бессмысленная развёртка. */
	rd = stretched();
	R(CRTC_H_BLANK_START_END + CRTC) = 0x2000;
	radeon_look(&rd);
	radeon_want_native(&rd);
	check(rd.width == W && rd.height == H, "негодная ширина отвергнута");
	R(CRTC_H_BLANK_START_END + CRTC) = 20 << 16 | (20 + W / 2);
	radeon_look(&rd);
	radeon_want_native(&rd);
	check(rd.width == W && rd.height == H, "панель уже кадра отвергнута");
}

int
main(void)
{
	uint64_t t;
	unsigned n = 0, i;

	cpu = malloc(VRAM);
	seen = malloc(VRAM);
	gpu = malloc(VRAM);
	still = malloc(PITCH * H);
	native_still = malloc(NP * NH);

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

	native_tests();

	/* Регистров нет вовсе. */
	rd = fresh();
	memset(reg, 0xff, sizeof(reg));
	check(radeon_look(&rd) != 0, "молчащая карта - отказ");

	printf("radeon: проверок %d, отказов %d\n", checks, fails);
	return fails != 0;
}
