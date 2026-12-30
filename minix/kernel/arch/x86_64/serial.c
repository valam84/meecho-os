/*
 * The first serial port, as the kernel's console: polled, output only, and
 * silent on a machine that has none.
 */

#include "kernel/kernel.h"

#include "kernel/fbcon.h"
#include "arch_proto.h"
#include "direct_utils.h"

#define COM1		0x3f8
#define COM_DATA	(COM1 + 0)
#define COM_IER		(COM1 + 1)
#define COM_DLL		(COM1 + 0)
#define COM_DLM		(COM1 + 1)
#define COM_FCR		(COM1 + 2)
#define COM_LCR		(COM1 + 3)
#define   LCR_8N1	0x03
#define   LCR_DLAB	0x80
#define COM_MCR		(COM1 + 4)
#define   MCR_DTR_RTS	0x03
#define   MCR_OUT2	0x08
#define COM_LSR		(COM1 + 5)
#define   LSR_THRE	0x20
#define COM_SCR		(COM1 + 7)

#define COM_DIVISOR	1		/* 115200 */

static int present;

void
serial_init(void)
{
	/* Where there is no port, a read gives ones, whatever was written. */
	outb(COM_SCR, 0x5a);
	if (inb(COM_SCR) != 0x5a)
		return;
	outb(COM_SCR, 0xa5);
	if (inb(COM_SCR) != 0xa5)
		return;

	outb(COM_IER, 0);
	outb(COM_LCR, LCR_DLAB | LCR_8N1);
	outb(COM_DLL, COM_DIVISOR & 0xff);
	outb(COM_DLM, COM_DIVISOR >> 8);
	outb(COM_LCR, LCR_8N1);
	outb(COM_FCR, 0x07);		/* FIFOs on, and empty */
	outb(COM_MCR, MCR_DTR_RTS | MCR_OUT2);

	present = 1;
}

static void
uart_putc(char c)
{
	int i;

	if (!present)
		return;

	/* A character takes 87 us; a port that takes longer is gone. */
	for (i = 0; i < 100000 && !(inb(COM_LSR) & LSR_THRE); i++)
		arch_pause();
	outb(COM_DATA, (unsigned char)c);
}

/* Both consoles; each does nothing on a machine that lacks it. */
void
ser_putc(char c)
{
	uart_putc(c);
	fbcon_putc(c);
}

void
direct_cls(void)
{
}

void
direct_print_char(char c)
{
	if (c == '\n')
		uart_putc('\r');
	ser_putc(c);
}

void
direct_print(const char *str)
{
	while (*str != '\0')
		direct_print_char(*str++);
}

int
direct_read_char(unsigned char *ch)
{
	return 0;
}
