/*
 * What the firmware left behind: which display controller shows the loader's
 * frame, from where, how often.  Not one register is written here.
 */
#include <string.h>

#include "radeon.h"

static const uint32_t crtc_off[RADEON_CRTCS] = {
	0, 0xc00, 0x9800, 0xa400, 0xb000, 0xbc00
};

static void
look_crtc(struct radeon *rd, int i)
{
	struct radeon_crtc *c = &rd->crtc[i];
	uint32_t o = crtc_off[i], v;

	memset(c, 0, sizeof(*c));
	c->off = o;
	c->on = rd32(rd, CRTC_CONTROL + o) & CRTC_MASTER_EN;
	if (!c->on)
		return;
	c->htotal = (rd32(rd, CRTC_H_TOTAL + o) & 0x3fff) + 1;
	c->vtotal = (rd32(rd, CRTC_V_TOTAL + o) & 0x3fff) + 1;
	v = rd32(rd, CRTC_H_BLANK_START_END + o);
	c->hactive = (v & 0x3fff) - (v >> 16 & 0x3fff);
	v = rd32(rd, CRTC_V_BLANK_START_END + o);
	c->vactive = (v & 0x3fff) - (v >> 16 & 0x3fff);
	c->grph = rd32(rd, GRPH_ENABLE + o) & 1;
	c->ctl = rd32(rd, GRPH_CONTROL + o);
	c->swap = rd32(rd, GRPH_SWAP_CONTROL + o);
	c->scaler = rd32(rd, SCL_SCALER_ENABLE + o) & 1;
	c->view = rd32(rd, VIEWPORT_SIZE + o);
	c->update = rd32(rd, GRPH_UPDATE + o);
	c->pitch = rd32(rd, GRPH_PITCH + o);
	c->xend = rd32(rd, GRPH_X_END + o);
	c->yend = rd32(rd, GRPH_Y_END + o);
	c->surf = (uint64_t)(rd32(rd, GRPH_PRIMARY_SURFACE_ADDRESS_HIGH + o) &
	    0xff) << 32 | (rd32(rd, GRPH_PRIMARY_SURFACE_ADDRESS + o) & ~0xffu);
}

/*
 * How many frames a controller shows in 1000 seconds: the time between two
 * changes of its frame counter, half a second apart.  Zero if it stands.
 */
static uint32_t
frame_rate(struct radeon *rd, const struct radeon_crtc *c)
{
	uint64_t t, first = 0, limit = radeon_now() + 700000;
	uint32_t n, was, start = 0;

	was = rd32(rd, CRTC_STATUS_FRAME_COUNT + c->off) & FRAME_COUNT_MASK;
	while ((t = radeon_now()) < limit) {
		n = rd32(rd, CRTC_STATUS_FRAME_COUNT + c->off) &
		    FRAME_COUNT_MASK;
		if (n == was)
			continue;
		was = n;
		if (first == 0) {
			first = t;
			start = n;
		} else if (t - first >= 500000)
			return (uint32_t)(((n - start) & FRAME_COUNT_MASK) *
			    1000000000ull / (t - first));
	}
	return 0;
}

/* Fill in *rd.  Nonzero if the registers are not there to be read. */
int
radeon_look(struct radeon *rd)
{
	uint32_t v;
	int i;

	v = rd32(rd, MC_VM_FB_LOCATION);
	if (v == 0xffffffff || rd32(rd, CONFIG_MEMSIZE) == 0xffffffff)
		return -1;
	rd->vram_start = (uint64_t)(v & 0xffff) << 24;
	rd->vram_size = (uint64_t)rd32(rd, CONFIG_MEMSIZE) << 20;

	rd->cur = -1;
	for (i = 0; i < RADEON_CRTCS; i++) {
		look_crtc(rd, i);
		if (rd->cur < 0 && rd->crtc[i].on && rd->scr_addr != 0 &&
		    rd->scr_addr - rd->vram_bar ==
		    rd->crtc[i].surf - rd->vram_start)
			rd->cur = i;
	}
	rd->width = rd->scr_width;
	rd->height = rd->scr_height;
	rd->pitch = rd->scr_pitch;
	rd->mhz = rd->cur < 0 ? 0 : frame_rate(rd, &rd->crtc[rd->cur]);
	return 0;
}

/*
 * The video BIOS, if the firmware left a copy where graphics of a processor
 * have it: at the start of video memory.  Turning screens on will need it.
 */
static void
report_bios(struct radeon *rd)
{
	const volatile uint8_t *b;
	char name[64];
	unsigned hdr, msg, i, n = 0;

	if ((b = radeon_map_vram(rd, 0, 65536)) == NULL)
		return;
	hdr = b[0x48] | b[0x49] << 8;
	if (b[0] != 0x55 || b[1] != 0xaa || hdr < 0x4a || hdr > 65536 - 64 ||
	    b[hdr + 4] != 'A' || b[hdr + 5] != 'T' || b[hdr + 6] != 'O' ||
	    b[hdr + 7] != 'M') {
		radeon_say("video BIOS: not at the start of video memory "
		    "(%02x %02x %02x %02x)\n", b[0], b[1], b[2], b[3]);
		return;
	}
	msg = b[hdr + 0x10] | b[hdr + 0x11] << 8;
	for (i = msg; i < 65536 && n < sizeof(name) - 1; i++) {
		if (b[i] >= ' ' && b[i] < 0x7f)
			name[n++] = (char)b[i];
		else if (b[i] == 0 || n > 0)
			break;
	}
	name[n] = '\0';
	radeon_say("video BIOS: at the start of video memory, \"%s\"\n", name);
}

void
radeon_report(struct radeon *rd)
{
	const struct radeon_crtc *c;
	uint32_t v, dig;
	int i;

	v = rd32(rd, MC_VM_FB_LOCATION);
	radeon_say("memory %u MB, GPU sees it at %010llx..%010llx, "
	    "offset %x\n", (unsigned)(rd->vram_size >> 20),
	    (unsigned long long)rd->vram_start,
	    (unsigned long long)(v >> 16) << 24 | 0xffffff,
	    rd32(rd, FUS_MC_VM_FB_OFFSET));
	radeon_say("aperture %x..%x tlb %x vm0 %x hdp %x\n",
	    rd32(rd, MC_VM_SYSTEM_APERTURE_LOW_ADDR),
	    rd32(rd, MC_VM_SYSTEM_APERTURE_HIGH_ADDR),
	    rd32(rd, MC_VM_MX_L1_TLB_CNTL), rd32(rd, VM_CONTEXT0_CNTL),
	    rd32(rd, HDP_MISC_CNTL));
	radeon_say("engines: grbm %08x srbm %08x cp %x rlc %x dma %x/%x "
	    "ih %x/%x int %x\n", rd32(rd, GRBM_STATUS), rd32(rd, SRBM_STATUS),
	    rd32(rd, CP_ME_CNTL), rd32(rd, RLC_CNTL), rd32(rd, DMA_RB_CNTL),
	    rd32(rd, DMA_STATUS_REG), rd32(rd, IH_RB_CNTL), rd32(rd, IH_CNTL),
	    rd32(rd, INTERRUPT_CNTL));

	for (i = 0; i < RADEON_CRTCS; i++) {
		c = &rd->crtc[i];
		if (c->on) {
			radeon_say("screen %d: %ux%u with blanking, %u lines "
			    "shown%s%s\n", i, c->htotal, c->vtotal, c->vactive,
			    rd32(rd, CRTC_BLANK_CONTROL + c->off) &
			    CRTC_BLANK_DATA_EN ? ", blanked" : "",
			    i == rd->cur ? ", the boot loader's" : "");
			radeon_say("  frame %ux%u pitch %u at %010llx, "
			    "enable %u control %08x swap %x\n", c->xend,
			    c->yend, c->pitch, (unsigned long long)c->surf,
			    c->grph, c->ctl, c->swap);
			radeon_say("  view %ux%u scaler %u update %x flip %x "
			    "irq %x/%x over %x/%x\n", c->view >> 16, c->view & 0xffff,
			    c->scaler, c->update,
			    rd32(rd, GRPH_FLIP_CONTROL + c->off),
			    rd32(rd, INT_MASK + c->off),
			    rd32(rd, VBLANK_STATUS + c->off),
			    rd32(rd, EXT_OVERSCAN_LEFT_RIGHT + c->off),
			    rd32(rd, EXT_OVERSCAN_TOP_BOTTOM + c->off));
			radeon_say("  panel %ux%u, buffer %x priority %x/%x\n",
			    c->hactive, c->vactive,
			    rd32(rd, DC_LB_MEMORY_SPLIT + c->off),
			    rd32(rd, PRIORITY_A_CNT + c->off),
			    rd32(rd, PRIORITY_B_CNT + c->off));
		}
		dig = rd32(rd, DIG_BE_CNTL + crtc_off[i]);
		v = rd32(rd, DC_HPD1_INT_STATUS + 12 * i);
		if ((rd32(rd, DIG_BE_EN_CNTL + crtc_off[i]) &
		    DIG_BE_EN_CNTL_ENABLE) || (v & DC_HPDx_SENSE))
			radeon_say("output %d: %s, mode %u from %02x, %s\n", i,
			    rd32(rd, DIG_BE_EN_CNTL + crtc_off[i]) &
			    DIG_BE_EN_CNTL_ENABLE ? "on" : "off",
			    dig >> 16 & 7, dig >> 8 & 0x3f,
			    v & DC_HPDx_SENSE ? "plugged in" : "no plug");
	}
	radeon_say("vga %x %x\n", rd32(rd, D1VGA_CONTROL),
	    rd32(rd, D2VGA_CONTROL));
	report_bios(rd);
	if (rd->cur < 0)
		radeon_say("no screen shows the boot loader's frame\n");
	else
		radeon_say("RATE: %u.%03u frames a second\n", rd->mhz / 1000,
		    rd->mhz % 1000);
}
