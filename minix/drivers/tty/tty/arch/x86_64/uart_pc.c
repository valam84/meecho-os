/*
 * The console's UART on a PC: COM1, where it has been since 1981.
 *
 * There is nothing to ask.  Ports 0x3f8-0x3ff and line 4 are fixed by the
 * PC's own history, the kernel prints there too (kernel/arch/x86_64/serial.c),
 * and it has set the line to 115200 8n1 by now.  What has to be found out is
 * whether the part exists at all: most machines sold today have no serial
 * port, and reading one that is not there gives all ones.
 */

#include <minix/drivers.h>
#include <sys/termios.h>

#include "tty.h"
#include "uart.h"

#define COM1_BASE	0x3f8
#define COM1_IRQ	4

#define COM_MCR		4	/* modem control */
#define COM_SCR		7	/* scratch, no effect on the line */

#define MCR_DTR		0x01
#define MCR_RTS		0x02
#define MCR_OUT2	0x08	/* a PC gates the interrupt line with this */

int
uart_attach(struct uart *u, unsigned *speed)
{
	u32_t v1 = 0, v2 = 0;

	/* A register that keeps what is written to it is a register. */
	if (sys_outb(COM1_BASE + COM_SCR, 0x5a) != OK ||
	    sys_inb(COM1_BASE + COM_SCR, &v1) != OK ||
	    sys_outb(COM1_BASE + COM_SCR, 0xa5) != OK ||
	    sys_inb(COM1_BASE + COM_SCR, &v2) != OK ||
	    (v1 & 0xff) != 0x5a || (v2 & 0xff) != 0xa5) {
		printf("TTY: no serial port\n");
		return FALSE;
	}

	if (sys_outb(COM1_BASE + COM_MCR,
	    MCR_DTR | MCR_RTS | MCR_OUT2) != OK)
		return FALSE;

	u->ops = &ns8250_ops;
	u->regs = COM1_BASE;
	u->irq = COM1_IRQ;
	*speed = B115200;

	return TRUE;
}
