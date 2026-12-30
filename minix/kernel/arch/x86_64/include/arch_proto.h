#ifndef _X86_64_PROTO_H
#define _X86_64_PROTO_H

#include <machine/vm.h>
#include "archconst.h"

#ifndef __ASSEMBLY__

#include <minix/portio.h>
#include "cpufunc.h"

/* The TSS: in long mode, nothing but a table of stack pointers. */
struct tss_s {
	u32_t reserved0;
	u64_t rsp[3];
	u64_t reserved1;
	u64_t ist[7];
	u64_t reserved2;
	u16_t reserved3;
	u16_t iobase;
} __attribute__((packed));

/*
 * What the entry code finds through GS before it has a register or a stack
 * to spare.  The offsets are in archconst.h.
 */
struct cpu_area {
	struct cpu_area *self;
	u64_t kstack;		/* top of this CPU's kernel stack */
	u64_t frame_end;	/* end of p_reg of the process running here */
	u64_t user_sp;		/* scratch for the first instructions */
	struct tss_s *tss;
	u32_t cpu;
};

/* Physical memory in the upper half: valid for RAM and mapped devices. */
#define phys2vir(pa)	((vir_bytes)((phys_bytes)(pa) + KERNEL_VA_OFFSET))
phys_bytes vir2phys(void *);

/* head.S, vectors.S, usercopy.S */
extern char boot_stack[], boot_stack_top[];
extern char k_stacks_start[], k_stacks_end[];
extern char trap_stubs[];
void syscall_entry(void);
void __copy_msg_from_user_end(void);
void __copy_msg_to_user_end(void);
void __user_copy_msg_pointer_failure(void);

/* The kernel stack of a CPU sits above its guard; see archconst.h. */
#define get_k_stack_top(cpu)	\
	((void *)(k_stacks_start + 2 * ((cpu) + 1) * K_STACK_SIZE))

/* pre_init.c */
__dead void pre_init(u32_t magic, phys_bytes info);

/* pg_utils.c */
void pg_add_ram(phys_bytes base, phys_bytes size);
int pg_is_ram(phys_bytes pa);
void add_memmap(kinfo_t *cbi, u64_t addr, u64_t len);
void cut_memmap(kinfo_t *cbi, phys_bytes start, phys_bytes end);
void print_memmap(kinfo_t *cbi);
phys_bytes pg_alloc_page(kinfo_t *cbi);
phys_bytes pg_roundup(phys_bytes b);
phys_bytes pg_rounddown(phys_bytes b);
void pg_mapkernel(kinfo_t *cbi);
void pg_share_kernel(phys_bytes root);
void pg_clear(void);
phys_bytes pg_load(void);
void pg_map(phys_bytes phys, vir_bytes vaddr, vir_bytes vaddr_end,
	kinfo_t *cbi);
void pg_ap_load(void);
void pg_info(reg_t *root, u64_t **root_v);

/* protect.c */
void prot_cpu_init(unsigned cpu);
extern char ist_stacks[CONFIG_MAX_CPUS][NR_IST][K_STACK_SIZE];

/* exception.c */
void kernel_stacktrace(vir_bytes fp);

/* memory.c */
void __switch_address_space(struct proc *p, struct proc **__ptproc);
#define switch_address_space(proc)	\
	__switch_address_space(proc, get_cpulocal_var_ptr(ptproc))
int vm_lookup_desc(const struct proc *proc, vir_bytes virtual,
	phys_bytes *physical, u64_t *desc);

int arch_port_copy(struct proc *caller, struct proc *pr, vir_bytes buf,
	size_t count, int size, u16_t port, int input);

/* arch_system.c */
#define CPU_VENDOR_INTEL	0x1	/* in struct cpu_info; mib reads it */
#define CPU_VENDOR_AMD		0x2
#define CPU_VENDOR_UNKNOWN	0xff
extern int cpu_smap;		/* the core has SMAP and it is on */
extern int cpu_nx;		/* page tables may carry the NX bit */
#define user_access_begin()	do { if (cpu_smap) stac(); } while (0)
#define user_access_end()	do { if (cpu_smap) clac(); } while (0)
void set_fsbase(struct proc *p, reg_t base);
void set_gsbase(struct proc *p, reg_t base);

/* arch_clock.c */
void context_stop_idle(void);
u64_t tsc_freq(void);
int ap_timer_int_handler(void);

/* i8259.c */
void pic_dispatch(int irq);

/* acpi.c */
void acpi_init(phys_bytes rsdp);
void acpi_poweroff(void);
extern u32_t acpi_cpus[];	/* local APIC ids of the usable CPUs */
extern unsigned acpi_ncpus;

/* lapic.c */
phys_bytes lapic_window(phys_bytes *pa, vir_bytes *va);
void lapic_init(void);
void lapic_ap_init(void);
int lapic_usable(void);
u32_t lapic_id(void);
void lapic_ipi(u32_t id, u32_t what);
void lapic_timer_calibrate(void);
void lapic_timer_once(u64_t tsc_ticks);
void lapic_timer_stop(void);
#define ICR_INIT	0x4500		/* asserted */
#define ICR_STARTUP	0x4600		/* | page to start at */
#define ICR_FIXED	0x4000		/* | vector */
void lapic_mask(int irq);
void lapic_unmask(int irq);
void lapic_ack(void);
void lapic_dispatch(int irq);

/* fbcon_mb.c: the frame buffer of the kernel's console (kernel/fbcon.h) */
void fbcon_init(const kinfo_t *cbi);
phys_bytes fbcon_window(phys_bytes *pa, vir_bytes *va);
void fbcon_move(void);

/* arch_smp.c */
void ap_low_ram(phys_bytes from, phys_bytes to);
extern char ap_start16[], ap_start16_end[];
extern volatile int ap_claim;

/* serial.c */
void serial_init(void);

__dead void reset(void);

/* functions defined in architecture-independent kernel source. */
#include "kernel/proto.h"

#endif /* __ASSEMBLY__ */

#endif /* _X86_64_PROTO_H */
