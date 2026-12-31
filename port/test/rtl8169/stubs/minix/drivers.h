/* What rtl8169.c takes from the system, for the host. */
#ifndef STUB_DRIVERS_H
#define STUB_DRIVERS_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8_t;
typedef uint16_t u16_t;
typedef uint32_t u32_t;
typedef uint64_t u64_t;
typedef uint32_t port_t;
typedef unsigned long phys_bytes;
#define OK 0
#define SUSPEND (-998)
#define ENXIO 6
#define TRUE 1
#define FALSE 0
#define SELF 0
#define __unused __attribute__((__unused__))
#define AC_ALIGN64K 0
#define EP_SET 1
#define SPIN_UNTIL(c, us) do { int n_ = 1000; while (!(c) && n_-- > 0) ; } while (0)
int sys_inb(port_t p, u32_t *v); int sys_inw(port_t p, u32_t *v);
int sys_inl(port_t p, u32_t *v); int sys_outb(port_t p, u8_t v);
int sys_outw(port_t p, u16_t v); int sys_outl(port_t p, u32_t v);
int sys_irqsetpolicy(int irq, int policy, int *hook);
int sys_irqenable(int *hook);
void *alloc_contig(size_t size, int flags, phys_bytes *phys);
void *vm_map_phys(int who, void *phys, size_t size);
void micro_delay(int us);
unsigned sys_hz(void);
void panic(const char *fmt, ...);
void env_setargs(int argc, char **argv);
int env_parse(const char *k, const char *f, int i, long *v, long lo, long hi);
void env_panic(const char *k);
/* The registers: the model hears of every access. */
u32_t model_read(const void *p, int size);
void model_write(void *p, int size, u32_t v);
#define RE_RD8(p) model_read(p, 1)
#define RE_RD16(p) model_read(p, 2)
#define RE_RD32(p) model_read(p, 4)
#define RE_WR8(p, v) model_write(p, 1, v)
#define RE_WR16(p, v) model_write(p, 2, v)
#define RE_WR32(p, v) model_write(p, 4, v)
#endif
