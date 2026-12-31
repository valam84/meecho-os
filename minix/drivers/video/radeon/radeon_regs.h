/*
 * Registers of the Radeon this service drives: family ARUBA, the graphics of
 * AMD's Trinity and Richland APUs (display controller DCE 6.1, Cayman's
 * engines).  Only what the service touches.
 *
 * Names and numbers are those of the Linux radeon driver (evergreen_reg.h,
 * evergreend.h, nid.h, r500_reg.h, r600d.h) and, for the CRTC totals and the
 * scaler, of amdgpu's dce_6_0_d.h.  Those files carry this notice:
 *
 * Copyright 2008-2016 Advanced Micro Devices, Inc.
 * Copyright 2008 Red Hat Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#ifndef _RADEON_REGS_H
#define _RADEON_REGS_H

/* The chip and its memory. */
#define D1VGA_CONTROL			0x0330
#define   DVGA_CONTROL_MODE_ENABLE	(1 << 0)
#define D2VGA_CONTROL			0x0338
#define SRBM_STATUS			0x0e50
#define VM_CONTEXT0_CNTL		0x1410
#define MC_VM_FB_LOCATION		0x2024	/* base, top: 16 MB units */
#define MC_VM_SYSTEM_APERTURE_LOW_ADDR	0x2034
#define MC_VM_SYSTEM_APERTURE_HIGH_ADDR	0x2038
#define MC_VM_MX_L1_TLB_CNTL		0x2064
#define FUS_MC_VM_FB_OFFSET		0x2068
#define HDP_MISC_CNTL			0x2f4c
#define   HDP_FLUSH_INVALIDATE_CACHE	(1 << 0)
#define RLC_CNTL			0x3f00
#define CONFIG_MEMSIZE			0x5428	/* in MB */
#define HDP_MEM_COHERENCY_FLUSH_CNTL	0x5480
#define GRBM_STATUS			0x8010
#define CP_ME_CNTL			0x86d8

/* The interrupt controller (IH). */
#define IH_RB_CNTL			0x3e00
#define   IH_RB_ENABLE			(1 << 0)
#define   IH_WPTR_OVERFLOW_ENABLE	(1 << 16)
#define   IH_WPTR_OVERFLOW_CLEAR	(1u << 31)
#define IH_RB_BASE			0x3e04
#define IH_RB_RPTR			0x3e08
#define IH_RB_WPTR			0x3e0c
#define   IH_WPTR_OVERFLOW		(1 << 0)
#define IH_CNTL				0x3e18
#define   ENABLE_INTR			(1 << 0)
#define   RPTR_REARM			(1 << 4)
#define   MC_WRREQ_CREDIT(x)		((x) << 15)
#define   MC_WR_CLEAN_CNT(x)		((x) << 20)
#define INTERRUPT_CNTL			0x5468
#define   IH_DUMMY_RD_OVERRIDE		(1 << 0)
#define   IH_REQ_NONSNOOP_EN		(1 << 3)
#define INTERRUPT_CNTL2			0x546c

/* The first asynchronous DMA engine. */
#define DMA_RB_CNTL			0xd000
#define   DMA_RB_ENABLE			(1 << 0)
#define DMA_RB_BASE			0xd004
#define DMA_RB_RPTR			0xd008
#define DMA_RB_WPTR			0xd00c
#define DMA_RB_RPTR_ADDR_HI		0xd01c
#define DMA_RB_RPTR_ADDR_LO		0xd020
#define DMA_IB_CNTL			0xd024
#define DMA_CNTL			0xd02c
#define   TRAP_ENABLE			(1 << 0)
#define   CTXEMPTY_INT_ENABLE		(1 << 28)
#define DMA_STATUS_REG			0xd034
#define   DMA_IDLE			(1 << 0)
#define DMA_SEM_INCOMPLETE_TIMER_CNTL	0xd044
#define DMA_SEM_WAIT_FAIL_TIMER_CNTL	0xd048

#define DMA_PACKET(cmd, n)	((uint32_t)(cmd) << 28 | ((n) & 0xfffff))
#define   DMA_PACKET_COPY		0x3
#define   DMA_PACKET_FENCE		0x6
#define   DMA_PACKET_CONSTANT_FILL	0xd
#define   DMA_PACKET_NOP		0xf
#define DMA_MAX_DWORDS			0xfffff

/*
 * One display controller; the offsets of the six are in radeon_probe.c.
 * Hot-plug sense is per connector, twelve bytes apart.
 */
#define DC_HPD1_INT_STATUS		0x601c
#define   DC_HPDx_SENSE			(1 << 1)
/* Of display controller n: how many buffers its reads from memory have. */
#define DMIF_BUFFER_CONTROL(n)		(0x0ca0 + 0x20 * (n))
#define   DMIF_BUFFERS_ALLOCATED	0xf
#define   DMIF_BUFFERS_COMPLETED	(1 << 4)
#define GRPH_ENABLE			0x6800
#define GRPH_CONTROL			0x6804
#define   GRPH_DEPTH(v)			((v) & 3)
#define   GRPH_DEPTH_32BPP		2
#define   GRPH_FORMAT(v)		((v) >> 8 & 7)
#define   GRPH_FORMAT_ARGB8888		0
#define   GRPH_ARRAY_MODE(v)		((v) >> 20 & 7)
#define   GRPH_ARRAY_LINEAR_ALIGNED	1
#define GRPH_SWAP_CONTROL		0x680c
#define GRPH_PRIMARY_SURFACE_ADDRESS	0x6810
#define GRPH_PITCH			0x6818	/* in pixels */
#define GRPH_PRIMARY_SURFACE_ADDRESS_HIGH 0x681c
#define GRPH_SURFACE_OFFSET_X		0x6824
#define GRPH_SURFACE_OFFSET_Y		0x6828
#define GRPH_X_START			0x682c
#define GRPH_Y_START			0x6830
#define GRPH_X_END			0x6834
#define GRPH_Y_END			0x6838
#define GRPH_UPDATE			0x6844
#define   GRPH_SURFACE_UPDATE_PENDING	(1 << 2)
#define   GRPH_UPDATE_LOCK		(1 << 16)
#define GRPH_FLIP_CONTROL		0x6848
#define DESKTOP_HEIGHT			0x6b04
#define DC_LB_MEMORY_SPLIT		0x6b0c
#define DC_LB_MEM_SIZE			0x6b10
#define   DC_LB_MEMORY_WHOLE		(2 << 20)	/* of the split */
#define PRIORITY_A_CNT			0x6b18
#define PRIORITY_B_CNT			0x6b1c
#define   PRIORITY_OFF			(1 << 16)
#define   PRIORITY_ALWAYS_ON		(1 << 20)
#define INT_MASK			0x6b40
#define   VBLANK_INT_MASK		(1 << 0)
#define VBLANK_STATUS			0x6bbc
#define   VBLANK_OCCURRED		(1 << 0)
#define   VBLANK_ACK			(1 << 4)
#define SCL_SCALER_ENABLE		0x6d08
#define SCL_TAP_CONTROL			0x6d0c
#define SCL_BYPASS_CONTROL		0x6d14
#define SCL_AUTOMATIC_MODE_CONTROL	0x6d1c
#define SCL_HORZ_FILTER_SCALE_RATIO	0x6d2c
#define SCL_VERT_FILTER_SCALE_RATIO	0x6d3c
#define SCL_UPDATE			0x6d44
#define   SCL_UPDATE_LOCK		(1 << 16)
#define SCL_F_SHARP_CONTROL		0x6d4c
#define VIEWPORT_START			0x6d70
#define VIEWPORT_SIZE			0x6d74	/* width << 16 | height */
#define EXT_OVERSCAN_LEFT_RIGHT		0x6d78
#define EXT_OVERSCAN_TOP_BOTTOM		0x6d7c
#define CRTC_H_TOTAL			0x6e00	/* less one */
#define CRTC_H_BLANK_START_END		0x6e04
#define CRTC_V_TOTAL			0x6e1c	/* less one */
#define CRTC_V_BLANK_START_END		0x6e34
#define CRTC_CONTROL			0x6e70
#define   CRTC_MASTER_EN		(1 << 0)
#define CRTC_BLANK_CONTROL		0x6e74
#define   CRTC_BLANK_DATA_EN		(1 << 8)
#define CRTC_STATUS_POSITION		0x6e90
#define CRTC_STATUS_FRAME_COUNT		0x6e98
#define   FRAME_COUNT_MASK		0xffffff

/* One digital output, at the same distances as the display controllers. */
#define DIG_BE_CNTL			0x7140
#define DIG_BE_EN_CNTL			0x7144
#define   DIG_BE_EN_CNTL_ENABLE		(1 << 0)

#endif /* _RADEON_REGS_H */
