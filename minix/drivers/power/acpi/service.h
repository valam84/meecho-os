#ifndef _ACPI_SERVICE_H
#define _ACPI_SERVICE_H

/*
 * The parts of the acpi service.  ec.c and power.c know the firmware through
 * ACPICA and the machine only through the functions of "the machine" below,
 * so that port/test/acpi can run both of them on the host, against ACPICA's
 * own interpreter and an embedded controller made up there.
 */

#include <stdint.h>

/* osminixxf.c */
extern int acpi_verbose;
int sci_interrupt(uint64_t interrupts);
void sci_look(void);
void work_run(void);
int work_left(void);

/* The machine: machine.c; the stand has its own. */
uint8_t port_in(uint16_t port);
void port_out(uint16_t port, uint8_t val);
void delay_us(unsigned us);
uint64_t now_ms(void);
int amd_temperature(int *degrees);	/* 0, or -1: no such sensor */
void publish(const char *text);
void power_off(const char *why);
int going_down(void);			/* programs.c */
void hold_programs(unsigned ms);	/* 0: let them go */
void say(const char *fmt, ...) __attribute__((__format__(__printf__, 1, 2)));

/* ec.c: the embedded controller */
void ec_early(void);		/* the one that the ECDT names */
void ec_find(void);		/* the one in the namespace */
void ec_queries(void);		/* what it wants to tell */

/* power.c: batteries, the mains, temperatures, the lid and the button */
void power_init(int lid_sleeps);
void power_tick(void);		/* once in POWER_TICK_MS */
void power_news(void);		/* after events */

#define POWER_TICK_MS	2000

#endif /* _ACPI_SERVICE_H */
