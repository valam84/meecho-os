/*
 * What ec.c and power.c want of the machine and of the system.
 */
#include <minix/drivers.h>
#include <minix/ds.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <machine/pci.h>
#include <stdarg.h>

#include "service.h"

uint8_t
port_in(uint16_t port)
{
	u32_t v = 0xff;

	sys_inb(port, &v);
	return (uint8_t)v;
}

void
port_out(uint16_t port, uint8_t val)
{
	sys_outb(port, val);
}

void
delay_us(unsigned us)
{
	micro_delay(us);
}

uint64_t
now_ms(void)
{
	return (uint64_t)getticks() * 1000 / sys_hz();
}

/*
 * AMD's own thermometer, families 10h to 16h: a register of the processor's
 * northbridge, device 24, function 3.  The firmware's thermal zones are often
 * empty where this one works.  (The BIOS and Kernel Developer's Guides, D18F3
 * xA4: bits 31:21 are eighths of a degree; from family 15h on, with bits 17:16
 * both set, the scale begins at -49.)  Later families have it elsewhere.
 */
int
amd_temperature(int *degrees)
{
	static int devind = -2, shifts;
	u16_t vid, did;
	u32_t v;

	if (devind == -2) {
		devind = -1;
		pci_init();
		if (pci_find_dev(0, 24, 3, &devind) != 1)
			devind = -1;
		else {
			pci_ids(devind, &vid, &did);
			if (vid != 0x1022)
				devind = -1;
			else switch (did) {
			case 0x1203: case 0x1303: case 0x1703:	/* 10h-12h,14h*/
				break;
			case 0x1603: case 0x1403: case 0x141d:	/* 15h */
			case 0x1533: case 0x1583:		/* 16h */
				shifts = 1;
				break;
			default:
				devind = -1;
			}
		}
	}
	if (devind == -1)
		return -1;
	v = pci_attr_r32(devind, 0xa4);
	*degrees = (int)(v >> 21) / 8;
	if (shifts && ((v >> 16) & 3) == 3)
		*degrees -= 49;
	return 0;
}

/* Read by procfs, for /proc/power. */
void
publish(const char *text)
{
	int r;

	if ((r = ds_publish_str("power.status", __UNCONST(text),
	    DSF_OVERWRITE)) != OK)
		printf("acpi: no one is told (%d)\n", r);
}

/* init shuts the system down: the programs, then the file systems. */
void
power_off(const char *why)
{
	int r;

	printf("acpi: %s, shutting down\n", why);
	if ((r = sys_kill(INIT_PROC_NR, SIGUSR1)) != OK)
		printf("acpi: init does not hear (%d)\n", r);
}

/* No program runs for so long, unless it is told again. */
void
hold_programs(unsigned ms)
{
	int r;

	if ((r = sys_holdusers((clock_t)ms * sys_hz() / 1000)) != OK)
		printf("acpi: the programs do not stop (%d)\n", r);
}

void
say(const char *fmt, ...)
{
	va_list ap;

	printf("acpi: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}
