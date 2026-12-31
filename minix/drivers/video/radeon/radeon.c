/*
 * The Radeon of AMD's Trinity and Richland APUs (family ARUBA; the first
 * machine is an HP Pavilion 15 with a Radeon HD 8610G).
 *
 * This service tries the card out: it is started, answers and leaves.  The one
 * that drives the screen is ../radeon_fb, made of the same files.
 *
 *	minix-service -f up /service/radeon -args "flip=6 dma=1 irq=1"
 *
 * Without arguments it only reads: what the firmware left running.  With
 *
 *   flip=S	S seconds of drawing on the shown frame, then S seconds of
 *		showing one frame after another as the screen starts anew
 *   dma=1	fill and copy video memory with the GPU's DMA engine
 *   irq=1	a second of interrupts at the start of every frame
 *
 * it writes as few registers as that takes and puts them back.  It never
 * touches the mode, clocks, voltages, or the video BIOS, and uses only video
 * memory that no screen shows.  The fb service goes on drawing the console on
 * the firmware's frame all the while, and that frame is shown again at the
 * end - so nothing depends on this service, and any answer but "right" leaves
 * the machine as it was before.
 *
 * All three answered "right" on the first machine (2026-12-30; the numbers are
 * in port/test/radeon/HARDWARE.md).  Nothing starts it: a person does, with
 * gputest(sh).
 *
 * -f: a service that leaves is otherwise started again.
 */
#include <minix/drivers.h>
#include <minix/param.h>
#include <minix/sysutil.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "radeon.h"

static struct radeon gpu;
static int irq;

static int
radeon_init(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
	int r;

	if ((r = radeon_open(&gpu, &irq)) != OK)
		return r;
	if (radeon_look(&gpu) != 0) {
		radeon_say("the registers do not answer\n");
		return EIO;
	}
	return OK;
}

/* A second of frames, counted by the interrupts they make. */
static void
irq_test(void)
{
	message m;
	const char *why;
	int hook, r, status;
	unsigned n = 0, frames = 0;

	if ((why = radeon_room(&gpu)) != NULL) {
		radeon_say("IRQ: not tried: %s\n", why);
		return;
	}
	if (rd32(&gpu, IH_RB_CNTL) & IH_RB_ENABLE) {
		radeon_say("IRQ: not tried: the firmware is using them\n");
		return;
	}
	hook = 0;
	if ((r = sys_irqsetpolicy(irq, 0, &hook)) != OK ||
	    (r = sys_irqenable(&hook)) != OK) {
		radeon_say("IRQ: not tried: line %d refused, %d\n", irq, r);
		return;
	}
	radeon_bus_master(TRUE);
	radeon_irq_start(&gpu, irq >= 32);
	sys_setalarm(sys_hz(), 0);
	for (;;) {
		if (sef_receive_status(ANY, &m, &status) != OK)
			break;
		if (!is_ipc_notify(status))
			continue;
		if (_ENDPOINT_P(m.m_source) == CLOCK)
			break;
		if (_ENDPOINT_P(m.m_source) != HARDWARE)
			continue;
		n++;
		frames += radeon_irq_take(&gpu);
		/* A line that never falls would starve everybody. */
		if (n > 10000)
			break;
		sys_irqenable(&hook);
	}
	r = rd32(&gpu, IH_RB_WPTR);
	radeon_irq_stop(&gpu);
	sys_irqdisable(&hook);
	sys_irqrmpolicy(&hook);
	radeon_bus_master(FALSE);

	/* One a frame, give or take the ends of the second. */
	why = frames + 2 >= gpu.mhz / 1000 && frames <= gpu.mhz / 1000 + 2 &&
	    n + 2 >= frames && n <= frames + 2 ? "right" : "FAILED";
	radeon_say("IRQ: %s; line %d, %u interrupts and %u frames in a second, "
	    "wptr %x\n", why, irq, n, frames, r);
}

/* Let the console catch up: a test that stops the machine must not take the
 * lines before it along. */
static void
breathe(void)
{
	tickdelay(sys_hz() / 2);
}

int
main(int argc, char *argv[])
{
	long flip = 0, dma = 0, intr = 0;

	env_setargs(argc, argv);
	(void)env_parse("flip", "d", 0, &flip, 0, 60);
	(void)env_parse("dma", "d", 0, &dma, 0, 1);
	(void)env_parse("irq", "d", 0, &intr, 0, 1);

	sef_setcb_init_fresh(radeon_init);
	sef_startup();

	radeon_report(&gpu);
	breathe();
	if (flip > 0) {
		radeon_flip_test(&gpu, (unsigned)flip);
		breathe();
	}
	if (dma) {
		radeon_dma_test(&gpu);
		breathe();
	}
	if (intr)
		irq_test();

	radeon_close();
	radeon_say("done\n");
	return 0;
}
