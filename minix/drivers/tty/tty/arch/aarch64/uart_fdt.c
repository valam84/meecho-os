/*
 * Which UART the console is, and how it is found: the device tree says.
 *
 * There is no table of boards here. The two machines this port runs on have
 * different parts on their consoles - a PL011 on QEMU's virt, a DesignWare
 * 8250 on the RK3566 of the BIGTREETECH CB2 - and the register layouts differ
 * enough to be separate files (pl011.c, ns8250.c) behind the small table in
 * uart.h. Which of them a machine wants, and at which address, comes from the
 * device tree, the way every other driver on this port asks: RS grants the
 * registers and the interrupt of nodes named in system.conf, and the driver
 * walks the same tree to find them (PORTING-LOG.md, stage 7.2).
 *
 * The node it looks for is the one /chosen/stdout-path names, resolved
 * through /aliases - the same three passes the kernel's console does in
 * minix/kernel/arch/aarch64/serial.c, and for the same reason: a board has
 * several UARTs and only one of them is wired to a connector. The CB2 has
 * ten, and the first in the tree is not the console. Taking the first UART
 * found would print into a header nobody has a cable on.
 *
 * That makes tty00 the console and leaves tty01..tty03 without devices. A
 * board's other ports are reachable the same way once something wants them -
 * a second entry in /aliases, or a boot argument naming a node - but nothing
 * does yet, and a line with no device is a line tty reports as ENXIO rather
 * than one that silently reads a port that is not there.
 */

#include <minix/drivers.h>
#include <minix/fdt.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <sys/termios.h>
#include <stdlib.h>
#include <string.h>

#include "tty.h"
#include "uart.h"

/*===========================================================================*
 *			finding the console in the tree			     *
 *===========================================================================*/
/* Long enough for the paths that occur: "/serial@fe660000" and the like. */
#define CONSOLE_PATH_MAX	96

struct ser_scan {
	/* Passes one and two: what /chosen says, resolved through /aliases. */
	char path[CONSOLE_PATH_MAX];

	/* The speed after the ':' of stdout-path, or zero. */
	unsigned speed;

	/* Pass three: the node to match, and what was found on it. */
	const char *want;
	const struct uart_ops *ops;
	struct uart *u;
	int irq;
	int found;
};

/*
 * Copy src into dst, stopping at NUL or at stop. Truncation is not an error
 * worth reporting: a path this long is a tree we would not understand anyway,
 * and the match in pass three simply fails.
 */
static void
copy_token(char *dst, size_t size, const char *src, char stop)
{
	size_t i;

	for (i = 0; i + 1 < size && src[i] != '\0' && src[i] != stop; i++)
		dst[i] = src[i];
	dst[i] = '\0';
}

/* The part of a device tree path after the final slash: its node name. */
static const char *
last_component(const char *path)
{
	const char *p, *last = path;

	for (p = path; *p != '\0'; p++)
		if (*p == '/')
			last = p + 1;

	return last;
}

/*
 * Pass one: /chosen/stdout-path names the console, optionally followed by
 * ':' and the line settings - "serial2:1500000n8" on the CB2. The settings
 * are not applied, only reported: see the file comment.
 */
static int
scan_chosen(void *cookie, int depth, const char *name,
	const struct fdt_node *node)
{
	struct ser_scan *s = cookie;
	const char *p;
	unsigned len;

	if (depth != 1 || strcmp(name, "chosen") != 0)
		return 0;

	if ((p = fdt_getprop(node, "stdout-path", &len)) == NULL)
		p = fdt_getprop(node, "linux,stdout-path", &len);
	if (p == NULL || len == 0)
		return 1;

	copy_token(s->path, sizeof(s->path), p, ':');

	/* The digits after the colon, if there are any, are the speed. */
	while (*p != '\0' && *p != ':')
		p++;
	if (*p == ':')
		for (p++; *p >= '0' && *p <= '9'; p++)
			s->speed = s->speed * 10 + (unsigned)(*p - '0');

	return 1;
}

/*
 * Pass two: turn an alias into a path. QEMU writes stdout-path as a path
 * already ("/pl011@9000000") and skips this; the CB2 writes "serial2", which
 * /aliases resolves to "/serial@fe660000".
 */
static int
scan_alias(void *cookie, int depth, const char *name,
	const struct fdt_node *node)
{
	struct ser_scan *s = cookie;
	const char *p;
	unsigned len;

	if (depth != 1 || strcmp(name, "aliases") != 0)
		return 0;

	if ((p = fdt_getprop(node, s->path, &len)) != NULL && len > 0)
		copy_token(s->path, sizeof(s->path), p, '\0');

	return 1;
}

/* Is this node a UART one of the files beside this one drives? */
static const struct uart_ops *
uart_ops_for(const struct fdt_node *node)
{
	if (fdt_node_is_compatible(node, "arm,pl011"))
		return &pl011_ops;
	if (fdt_node_is_compatible(node, "snps,dw-apb-uart") ||
	    fdt_node_is_compatible(node, "ns16550a") ||
	    fdt_node_is_compatible(node, "ns16550"))
		return &ns8250_ops;
	return NULL;
}

/*
 * Pass three: take the node /chosen named, and no other. Without a name - a
 * tree with no /chosen, which QEMU's virt does have but a hand-built blob
 * might not - any UART is better than none.
 */
static int
scan_uart(void *cookie, int depth, const char *name,
	const struct fdt_node *node)
{
	struct ser_scan *s = cookie;
	const struct uart_ops *ops;

	if (depth == 0)
		return 0;

	if (s->want != NULL && strcmp(name, s->want) != 0)
		return 0;

	if ((ops = uart_ops_for(node)) != NULL &&
	    ops->probe(node, s->u) == OK) {
		s->ops = ops;
		s->irq = fdt_node_gic_irq(node, 0);
		s->found = 1;
	}

	/*
	 * With a name, stop either way: the tree named this node as the
	 * console, so if it is not a UART this code knows, there is nothing
	 * better further down.
	 */
	return s->want != NULL || s->found;
}

/*
 * Fill in *u from the device tree. Returns FALSE when this machine has
 * no console UART this driver knows, which is a machine tty runs on without a
 * serial line rather than one it refuses to start on.
 */
static int
find_console(struct uart *u, unsigned *speed)
{
	struct ser_scan s;
	void *dtb;

	memset(&s, 0, sizeof(s));
	s.u = u;

	if ((dtb = fdt_fetch()) == NULL)
		return FALSE;

	(void)fdt_walk(dtb, scan_chosen, &s);

	/*
	 * A path starting with '/' is the node itself; anything else is an
	 * alias, and /aliases turns it into a path.
	 */
	if (s.path[0] != '\0' && s.path[0] != '/')
		(void)fdt_walk(dtb, scan_alias, &s);

	if (s.path[0] == '/')
		s.want = last_component(s.path);

	(void)fdt_walk(dtb, scan_uart, &s);

	free(dtb);

	if (!s.found)
		return FALSE;

	u->ops = s.ops;
	u->irq = s.irq;
	*speed = s.speed;

	return TRUE;
}

/*
 * Find the console's UART and make its registers reachable.  FALSE when this
 * machine has none.
 */
int
uart_attach(struct uart *u, unsigned *speed)
{
	struct minix_mem_range mr;
	void *v;

	if (!find_console(u, speed)) {
		printf("TTY: no serial console in the device tree\n");
		return FALSE;
	}

	/*
	 * Ask for access to the registers, then map them: this driver found
	 * its own device, so it is the one that knows which range to ask for.
	 */
	mr.mr_base = u->phys;
	mr.mr_limit = u->phys + u->size;
	if (sys_privctl(SELF, SYS_PRIV_ADD_MEM, &mr) != OK)
		panic("TTY: no permission for the UART registers");

	v = vm_map_phys(SELF, (void *)u->phys, u->size);
	if (v == MAP_FAILED)
		panic("TTY: unable to map the UART registers");
	u->regs = (vir_bytes)v;

	return TRUE;
}
