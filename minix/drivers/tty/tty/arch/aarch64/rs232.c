/*
 * The serial line tty drives, and how it finds it.
 *
 * This is the console: there is no video console on this port, so everything
 * a user types and sees goes through here. The structure - the circular input
 * and output buffers, the ostate bits, the entry points tty installs - is the
 * one arch/earm/rs232.c uses, because that is the contract tty.c expects and
 * it has been debugged.
 *
 *
 * Which UART it is, and how it is found, is the machine's business:
 * uart_attach() of uart_fdt.c asks the device tree, that of
 * arch/x86_64/uart_pc.c knows where a PC has its COM1.  Both ports share the
 * rest of this file.  Either way tty00 is the console, and tty01..tty03 are
 * lines without a device, which tty reports as ENXIO.
 *
 *
 * What is not programmed
 * ----------------------
 * The baud rate. The loader configured this port, the kernel has been
 * printing on it since boot, and the divisor depends on the UART reference
 * clock - a board fact this driver has no way to learn. Changing the rate
 * underneath the kernel would garble everything already in flight. So the
 * rate the loader set is what termios reports and what the line keeps;
 * see the kernel's dw8250.c for the same decision on the other side.
 */

#include <minix/drivers.h>
#include <minix/ds.h>
#include <sys/termios.h>
#include <assert.h>
#include <stdlib.h>

#include "tty.h"
#include "uart.h"

/* Input buffer high and low water marks, as on ARM. */
#define RS_IBUFSIZE	1024
#define RS_OBUFSIZE	1024
#define RS_IHIGHWATER	(3 * RS_IBUFSIZE / 4)
#define RS_ILOWWATER	(1 * RS_IBUFSIZE / 4)
#define RS_OLOWWATER	(1 * RS_OBUFSIZE / 4)

/* The rate to report when the device tree names none. */
#define DFLT_BAUD	B115200

/*
 * How many times round the interrupt handler before giving up on a line that
 * will not go quiet. A UART asserting a cause this driver does not clear
 * would otherwise hang the whole tty server, and a hung tty on this port is a
 * machine with no console at all.
 */
#define INTR_ROUNDS	32

/* buflen() and bufend() come from tty.h. */

typedef struct rs232 {
	tty_t *tty;			/* associated TTY structure */

	int icount;			/* bytes in the input buffer */
	char *ihead;			/* next free spot */
	char *itail;			/* first byte to give to TTY */
	char idevready;			/* ready to receive */

	unsigned char ostate;		/* combination of the flags below */
#define ODONE		0x01		/* output completed */
#define ORAW		0x02		/* raw mode, xoff disabled */
#define OQUEUED		0x20		/* output buffer not empty */
#define OSWREADY	0x40		/* other end has not sent xoff */
#define ODEVREADY	0x80		/* device ready to send */

	unsigned char oxoff;		/* char that stops output */
	char inhibited;			/* output inhibited? */
	char drain;			/* drain output, then reconfigure */
	int ocount;			/* bytes in the output buffer */
	char *ohead;
	char *otail;

	struct uart uart;		/* the part, and where it is */

	int irq_hook_id;
	int irq_hook_kernel_id;

	char ibuf[RS_IBUFSIZE];
	char obuf[RS_OBUFSIZE];
} rs232_t;

static rs232_t rs_lines[NR_RS_LINES];

static int rs_write(tty_t *tp, int try);
static void rs_echo(tty_t *tp, int c);
static int rs_ioctl(tty_t *tp, int try);
static void rs_config(rs232_t *rs);
static int rs_read(tty_t *tp, int try);
static int rs_icancel(tty_t *tp, int try);
static int rs_ocancel(tty_t *tp, int try);
static void rs_ostart(rs232_t *rs);
static int rs_break_on(tty_t *tp, int try);
static int rs_break_off(tty_t *tp, int try);
static int rs_close(tty_t *tp, int try);
static int rs_open(tty_t *tp, int try);
static void rs232_handler(rs232_t *rs);
static void write_chars(rs232_t *rs);
static void read_chars(rs232_t *rs);

/*
 * There are no modem control lines on these ports - neither QEMU's PL011 nor
 * the CB2's header has any connected - so the device is always ready to send
 * and never hangs up. ARM tracks CTS and DCD here; there is nothing to track.
 */
static void
istart(rs232_t *rs)
{
	rs->idevready = TRUE;
}

static void
istop(rs232_t *rs)
{
	rs->idevready = FALSE;
}

/*===========================================================================*
 *				rs_config				     *
 *===========================================================================*/
static void
rs_config(rs232_t *rs)
{
/* Set line parameters from the tty's termios. */
	tty_t *tp = rs->tty;

	/* Speed zero means hang up, and here that means stay down. */
	rs->uart.ops->config(&rs->uart, tp->tty_termios.c_ospeed != B0);
}

/*===========================================================================*
 *				rs_init					     *
 *===========================================================================*/
void
rs_init(tty_t *tp)
{
/* Initialize one line. */
	rs232_t *rs;
	int line;
	char l[10];
	unsigned speed = 0;

	line = tp - &tty_table[NR_CONS];

	/*
	 * If the kernel is using this line for its own printing, leave it
	 * alone: two drivers on one FIFO produce interleaved nonsense, and
	 * the kernel cannot be asked to stop.
	 */
	if (env_get_param(SERVARNAME, l, sizeof(l) - 1) == OK &&
	    atoi(l) == line) {
		printf("TTY: rs232 line %d not initialized (used by kernel)\n",
		    line);
		return;
	}

	/*
	 * Only the console has a device: see the file comment. The other
	 * lines stay inactive, and tty reports them as ENXIO.
	 */
	if (line != 0)
		return;

	rs = tp->tty_priv = &rs_lines[line];
	rs->tty = tp;
	rs->ihead = rs->itail = rs->ibuf;
	rs->ohead = rs->otail = rs->obuf;
	rs->icount = rs->ocount = 0;

	if (!uart_attach(&rs->uart, &speed)) {
		tp->tty_priv = NULL;
		return;
	}

	/*
	 * The rate the loader chose is the rate we keep, and the rate termios
	 * reports. See the file comment.
	 */
	tp->tty_termios.c_ospeed = tp->tty_termios.c_ispeed =
	    (speed != 0) ? speed : DFLT_BAUD;

	/*
	 * Hook id line + 1, because a hook id of zero is indistinguishable
	 * from "no hook" in the notification bitmap. ARM does the same and
	 * says so.
	 */
	rs->irq_hook_kernel_id = rs->irq_hook_id = line + 1;

	if (rs->uart.irq < 0) {
		/*
		 * A console with no usable interrupt still prints; it just
		 * cannot be typed on. Saying so beats a silent half-console.
		 */
		printf("RS232: no interrupt line; input off\n");
	} else if (sys_irqsetpolicy(rs->uart.irq, 0,
	    &rs->irq_hook_kernel_id) != OK) {
		printf("RS232: couldn't obtain hook for irq %d\n",
		    rs->uart.irq);
	} else {
		if (sys_irqenable(&rs->irq_hook_kernel_id) != OK)
			printf("RS232: couldn't enable irq %d\n",
			    rs->uart.irq);
		rs_irq_set |= (1 << rs->irq_hook_id);
	}

	rs->ostate = ODEVREADY | OSWREADY;

	rs->uart.ops->init(&rs->uart);

	tp->tty_devread = rs_read;
	tp->tty_devwrite = rs_write;
	tp->tty_echo = rs_echo;
	tp->tty_icancel = rs_icancel;
	tp->tty_ocancel = rs_ocancel;
	tp->tty_ioctl = rs_ioctl;
	tp->tty_break_on = rs_break_on;
	tp->tty_break_off = rs_break_off;
	tp->tty_open = rs_open;
	tp->tty_close = rs_close;

	istart(rs);
}

/*===========================================================================*
 *				rs_write				     *
 *===========================================================================*/
static int
rs_write(register tty_t *tp, int try)
{
	rs232_t *rs = tp->tty_priv;
	int r, count, ocount;

	if (rs->inhibited != tp->tty_inhibited) {
		rs->ostate |= OSWREADY;
		if (tp->tty_inhibited)
			rs->ostate &= ~OSWREADY;
		rs->inhibited = tp->tty_inhibited;
	}

	if (rs->drain) {
		if (rs->ocount > 0)
			return 0;
		rs->drain = FALSE;
		rs_config(rs);
	}

	/*
	 * select(2) asks with no write pending: is there room?  Going on to
	 * the loop, which looks at the bytes to write, said "no" for ever,
	 * and ssh(1) on a console waited for that before every line.
	 */
	if (try)
		return !tp->tty_inhibited && rs->ocount < buflen(rs->obuf);

	for (;;) {
		ocount = buflen(rs->obuf) - rs->ocount;
		count = bufend(rs->obuf) - rs->ohead;
		if (count > ocount) count = ocount;
		if (count > tp->tty_outleft) count = tp->tty_outleft;
		if (count == 0 || tp->tty_inhibited)
			break;

		if (tp->tty_outcaller == KERNEL) {
			/* Printing on the kernel's behalf. */
			memcpy(rs->ohead,
			    (char *)tp->tty_outgrant + tp->tty_outcum, count);
		} else {
			if ((r = sys_safecopyfrom(tp->tty_outcaller,
			    tp->tty_outgrant, tp->tty_outcum,
			    (vir_bytes)rs->ohead, count)) != OK)
				return 0;
		}

		out_process(tp, rs->obuf, rs->ohead, bufend(rs->obuf), &count,
		    &ocount);
		if (count == 0)
			break;

		tp->tty_reprint = TRUE;

		/* What the line is about to send, for the screen (console.c). */
		cons_mirror(tp, rs->obuf, rs->ohead, bufend(rs->obuf), ocount);

		rs->ocount += ocount;
		rs_ostart(rs);
		if ((rs->ohead += ocount) >= bufend(rs->obuf))
			rs->ohead -= buflen(rs->obuf);
		tp->tty_outcum += count;
		if ((tp->tty_outleft -= count) == 0) {
			if (tp->tty_outcaller != KERNEL)
				chardriver_reply_task(tp->tty_outcaller,
				    tp->tty_outid, tp->tty_outcum);
			tp->tty_outcum = 0;
			tp->tty_outcaller = NONE;
		}
	}

	if (tp->tty_outleft > 0 && tp->tty_termios.c_ospeed == B0) {
		/* The line has hung up. */
		if (tp->tty_outcaller != KERNEL)
			chardriver_reply_task(tp->tty_outcaller, tp->tty_outid,
			    EIO);
		tp->tty_outleft = tp->tty_outcum = 0;
		tp->tty_outcaller = NONE;
	}

	return 1;
}

/*===========================================================================*
 *				rs_echo					     *
 *===========================================================================*/
static void
rs_echo(tty_t *tp, int character)
{
	rs232_t *rs = tp->tty_priv;
	int count, ocount;

	ocount = buflen(rs->obuf) - rs->ocount;
	if (ocount == 0)
		return;			/* output buffer full */
	count = 1;
	*rs->ohead = character;

	out_process(tp, rs->obuf, rs->ohead, bufend(rs->obuf), &count, &ocount);
	if (count == 0)
		return;

	cons_mirror(tp, rs->obuf, rs->ohead, bufend(rs->obuf), ocount);

	rs->ocount += ocount;
	rs_ostart(rs);
	if ((rs->ohead += ocount) >= bufend(rs->obuf))
		rs->ohead -= buflen(rs->obuf);
}

/*===========================================================================*
 *				rs_ioctl				     *
 *===========================================================================*/
static int
rs_ioctl(tty_t *tp, int UNUSED(dummy))
{
/* Reconfigure the line, once whatever is queued has gone out. */
	rs232_t *rs = tp->tty_priv;

	rs->drain = TRUE;

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_read					     *
 *===========================================================================*/
static int
rs_read(tty_t *tp, int try)
{
/* Process characters from the circular input buffer. */
	rs232_t *rs = tp->tty_priv;
	int icount, count;

	/*
	 * No carrier detect on this port, so there is no hangup to report -
	 * the CLOCAL branch ARM has here would never fire.
	 */
	if (try)
		return(rs->icount > 0);

	while ((count = rs->icount) > 0) {
		icount = bufend(rs->ibuf) - rs->itail;
		if (count > icount) count = icount;

		if ((count = in_process(tp, rs->itail, count)) == 0)
			break;
		rs->icount -= count;
		if (!rs->idevready && rs->icount < RS_ILOWWATER)
			istart(rs);
		if ((rs->itail += count) == bufend(rs->ibuf))
			rs->itail = rs->ibuf;
	}

	return 0;
}

/*===========================================================================*
 *				rs_icancel				     *
 *===========================================================================*/
static int
rs_icancel(tty_t *tp, int UNUSED(dummy))
{
	rs232_t *rs = tp->tty_priv;

	rs->icount = 0;
	rs->itail = rs->ihead;
	istart(rs);

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_ocancel				     *
 *===========================================================================*/
static int
rs_ocancel(tty_t *tp, int UNUSED(dummy))
{
	rs232_t *rs = tp->tty_priv;

	rs->ostate &= ~(ODONE | OQUEUED);
	rs->ocount = 0;
	rs->otail = rs->ohead;

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_ostart				     *
 *===========================================================================*/
static void
rs_ostart(rs232_t *rs)
{
/* Something is waiting in the output buffer. */
	rs->ostate |= OQUEUED;
	if (rs->uart.ops->txready(&rs->uart))
		write_chars(rs);
}

/*===========================================================================*
 *				rs_break_on				     *
 *===========================================================================*/
static int
rs_break_on(tty_t *tp, int UNUSED(dummy))
{
	rs232_t *rs = tp->tty_priv;

	rs->uart.ops->brk(&rs->uart, TRUE);

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_break_off				     *
 *===========================================================================*/
static int
rs_break_off(tty_t *tp, int UNUSED(dummy))
{
	rs232_t *rs = tp->tty_priv;

	rs->uart.ops->brk(&rs->uart, FALSE);

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_open					     *
 *===========================================================================*/
static int
rs_open(tty_t *tp, int UNUSED(dummy))
{
/* No carrier to wait for: the line is always up. */
	tp->tty_termios.c_cflag |= CLOCAL;

	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_close				     *
 *===========================================================================*/
static int
rs_close(tty_t *tp, int UNUSED(dummy))
{
/* Nothing to drop - there is no DTR line here. */
	return 0;	/* dummy */
}

/*===========================================================================*
 *				rs_interrupt				     *
 *===========================================================================*/
void
rs_interrupt(message *m)
{
	unsigned long irq_set;
	int line;
	rs232_t *rs;

	irq_set = m->m_notify.interrupts;
	for (line = 0, rs = rs_lines; line < NR_RS_LINES; line++, rs++) {
		if (rs->uart.ops == NULL)
			continue;
		if (irq_set & (1 << rs->irq_hook_id)) {
			rs232_handler(rs);
			if (sys_irqenable(&rs->irq_hook_kernel_id) != OK)
				panic("unable to re-enable interrupts");
		}
	}
}

/*===========================================================================*
 *				rs232_handler				     *
 *===========================================================================*/
static void
rs232_handler(rs232_t *rs)
{
	unsigned ev;
	int round;

	/*
	 * An 8250 reports one cause at a time and asserts the line again for
	 * the next, so this is a loop where a PL011 would need a single pass;
	 * the bound is there because a cause this driver fails to clear would
	 * otherwise be an infinite one.
	 */
	for (round = 0; round < INTR_ROUNDS; round++) {
		if ((ev = rs->uart.ops->intr(&rs->uart)) == 0)
			return;

		if (ev & UART_EV_RX)
			read_chars(rs);

		if (ev & UART_EV_TX)
			write_chars(rs);
	}
}

/*===========================================================================*
 *				read_chars				     *
 *===========================================================================*/
static void
read_chars(rs232_t *rs)
{
	unsigned char c;

	while (rs->uart.ops->rxready(&rs->uart)) {
		c = (unsigned char)rs->uart.ops->rxchar(&rs->uart);

		if (!(rs->ostate & ORAW)) {
			if (c == rs->oxoff) {
				rs->ostate &= ~OSWREADY;
			} else if (!(rs->ostate & OSWREADY)) {
				rs->ostate |= OSWREADY;
			}
		}

		if (rs->icount == buflen(rs->ibuf)) {
			/* No room; drain the FIFO anyway. */
			continue;
		}

		if (++rs->icount == RS_IHIGHWATER && rs->idevready)
			istop(rs);

		*rs->ihead = c;
		if (++rs->ihead == bufend(rs->ibuf))
			rs->ihead = rs->ibuf;

		if (rs->icount == 1)
			rs->tty->tty_events = 1;
	}
}

/*===========================================================================*
 *				write_chars				     *
 *===========================================================================*/
static void
write_chars(rs232_t *rs)
{
/*
 * Push as much as the transmit FIFO will take, and tell tty when the buffer
 * runs dry. The transmit interrupt is only unmasked while there is something
 * left to send: both parts assert it whenever the FIFO is below its level, so
 * leaving it on with nothing to write is an interrupt storm.
 */
	if (rs->ostate < (ODEVREADY | OQUEUED | OSWREADY))
		return;

	while (rs->ocount > 0 && rs->uart.ops->txready(&rs->uart)) {
		rs->uart.ops->txchar(&rs->uart, (unsigned char)*rs->otail);
		if (++rs->otail == bufend(rs->obuf))
			rs->otail = rs->obuf;

		if (--rs->ocount == 0) {
			/* Output done: turn ODONE on and OQUEUED off. */
			rs->ostate ^= (ODONE | OQUEUED);
			rs->tty->tty_events = 1;
			rs->uart.ops->txintr(&rs->uart, FALSE);
			return;
		}

		if (rs->ocount == RS_OLOWWATER)
			rs->tty->tty_events = 1;
	}

	/* Still something to send: ask to be told when there is room. */
	if (rs->ocount > 0)
		rs->uart.ops->txintr(&rs->uart, TRUE);
}
