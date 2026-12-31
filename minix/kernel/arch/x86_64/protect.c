/*
 * Descriptor tables, and the first process.
 *
 * In 64-bit mode segments do nothing, but the processor still insists on
 * having them: a selector says what privilege code runs at, and the task
 * state segment holds the stack an interrupt switches to.  That, the
 * interrupt table and the SYSCALL registers are all there is of protected
 * mode here; the protection is in the page tables.
 */

#include "kernel/kernel.h"

#include <assert.h>
#include <stddef.h>
#include <string.h>

#include <machine/vm.h>
#include <machine/multiboot.h>

#include <sys/exec.h>
#include <libexec.h>

#include "archconst.h"
#include "arch_proto.h"
#include "kernel/proc.h"

/* What the assembly believes. */
typedef int _cpu_area_offsets_check[
	(offsetof(struct cpu_area, kstack) == CPU_KSTACK &&
	 offsetof(struct cpu_area, frame_end) == CPU_FRAME_END &&
	 offsetof(struct cpu_area, user_sp) == CPU_USER_SP &&
	 offsetof(struct cpu_area, tss) == CPU_TSS &&
	 offsetof(struct cpu_area, cpu) == CPU_CPU &&
	 offsetof(struct tss_s, rsp) == TSS_RSP0 &&
	 sizeof(struct tss_s) == 104) ? 1 : -1];

int prot_init_done = 0;

struct idt_gate {
	u16_t offset_low;
	u16_t selector;
	u8_t ist;
	u8_t type;
	u16_t offset_middle;
	u32_t offset_high;
	u32_t reserved;
};

struct table_ptr {
	u16_t limit;
	u64_t base;
} __attribute__((packed));

static u64_t gdt[CONFIG_MAX_CPUS][GDT_SIZE] __aligned(16);
static struct tss_s tss[CONFIG_MAX_CPUS] __aligned(16);
static struct cpu_area cpu_areas[CONFIG_MAX_CPUS] __aligned(64);
static struct idt_gate idt[256] __aligned(16);

char ist_stacks[CONFIG_MAX_CPUS][NR_IST][K_STACK_SIZE]
	__aligned(K_STACK_SIZE);

#define DESC_CODE(dpl)	(0x00af9b000000ffffUL | ((u64_t)(dpl) << 45))
#define DESC_DATA(dpl)	(0x00cf93000000ffffUL | ((u64_t)(dpl) << 45))
#define DESC_TSS	0x89		/* present, 64-bit TSS, available */

#define GATE_INTERRUPT	0x8e		/* present, interrupts off */
#define GATE_USER	0x60		/* may be raised by INT n */

/*===========================================================================*
 *				idt_init				     *
 *===========================================================================*/
static void
idt_init(void)
{
	unsigned v;

	for (v = 0; v < 256; v++) {
		vir_bytes stub = (vir_bytes)trap_stubs + 16 * v;

		idt[v].offset_low = stub & 0xffff;
		idt[v].offset_middle = (stub >> 16) & 0xffff;
		idt[v].offset_high = stub >> 32;
		idt[v].selector = KERN_CS_SELECTOR;
		idt[v].type = GATE_INTERRUPT;
	}

	idt[VEC_BREAKPOINT].type |= GATE_USER;
	idt[VEC_OVERFLOW].type |= GATE_USER;

	idt[VEC_NMI].ist = IST_NMI;
	idt[VEC_DOUBLE_FAULT].ist = IST_DOUBLE_FAULT;
	idt[VEC_MACHINE_CHECK].ist = IST_MACHINE_CHECK;
}

/*===========================================================================*
 *				prot_cpu_init				     *
 *===========================================================================*/
/* Everything a CPU needs to take a trap.  Runs before anything can fail. */
void
prot_cpu_init(unsigned cpu)
{
	struct cpu_area *area = &cpu_areas[cpu];
	vir_bytes t = (vir_bytes)&tss[cpu];
	struct table_ptr ptr;
	int i;

	if (cpu == 0)
		idt_init();

	for (i = 0; i < NR_IST; i++)
		tss[cpu].ist[i] = (vir_bytes)ist_stacks[cpu][i] + K_STACK_SIZE;
	tss[cpu].iobase = sizeof(struct tss_s);	/* no bitmap: IOPL decides */

	gdt[cpu][KERN_CS_SELECTOR >> 3] = DESC_CODE(0);
	gdt[cpu][KERN_DS_SELECTOR >> 3] = DESC_DATA(0);
	gdt[cpu][USER_DS_SELECTOR >> 3] = DESC_DATA(3);
	gdt[cpu][USER_CS_SELECTOR >> 3] = DESC_CODE(3);
	gdt[cpu][TSS_SELECTOR >> 3] = (sizeof(struct tss_s) - 1) |
	    ((t & 0xffffff) << 16) | ((u64_t)DESC_TSS << 40) |
	    (((t >> 24) & 0xff) << 56);
	gdt[cpu][(TSS_SELECTOR >> 3) + 1] = t >> 32;

	ptr.limit = sizeof(gdt[cpu]) - 1;
	ptr.base = (vir_bytes)gdt[cpu];
	__asm__ volatile("lgdt %0" :: "m"(ptr));
	__asm__ volatile("ltr %w0" :: "r"(TSS_SELECTOR));

	ptr.limit = sizeof(idt) - 1;
	ptr.base = (vir_bytes)idt;
	__asm__ volatile("lidt %0" :: "m"(ptr));

	area->self = area;
	area->cpu = cpu;
	area->kstack = (vir_bytes)get_k_stack_top(cpu);
	area->tss = &tss[cpu];

	/* In the kernel GS is the area; SWAPGS brings in the process's
	 * on the way out, which is zero until arch_system.c says otherwise. */
	wrmsr(MSR_GS_BASE, (vir_bytes)area);
	wrmsr(MSR_KERNEL_GS_BASE, 0);
	wrmsr(MSR_FS_BASE, 0);

	/*
	 * The reset value with entry 1, write-through, made write-combining:
	 * a screen's memory is written and hardly ever read, and nothing in
	 * the system asks for write-through.  VM's PTF_WC names this entry.
	 */
	wrmsr(MSR_PAT, 0x0007010600070106UL);

	wrmsr(MSR_STAR, ((u64_t)USER_BASE_SELECTOR << 48) |
	    ((u64_t)KERN_CS_SELECTOR << 32));
	wrmsr(MSR_LSTAR, (vir_bytes)syscall_entry);
	wrmsr(MSR_SFMASK, SYSCALL_FLAG_MASK);
}

/*===========================================================================*
 *				prot_init				     *
 *===========================================================================*/
void
prot_init(void)
{
	/* An address space for VM to be loaded into; see arch_boot_proc(). */
	pg_clear();
	pg_load();

	prot_init_done = 1;
}

/*===========================================================================*
 *				arch_post_init				     *
 *===========================================================================*/
void
arch_post_init(void)
{
	struct proc *vm;

	/* VM runs in the bootstrap page table until it has built its own. */
	vm = proc_addr(VM_PROC_NR);
	get_cpulocal_var(ptproc) = vm;
	pg_info(&vm->p_seg.p_cr3, &vm->p_seg.p_cr3_v);
}

/*===========================================================================*
 *				bootmod					     *
 *===========================================================================*/
/* The boot module that holds a given process's image. */
static multiboot_module_t *
bootmod(int pnr)
{
	int i;

	assert(pnr >= 0);

	/* The kernel's own tasks come first in the boot image and have no
	 * module behind them. */
	for (i = NR_TASKS; i < NR_BOOT_PROCS; i++) {
		int p = i - NR_TASKS;

		if (image[i].proc_nr == pnr) {
			assert(p < MULTIBOOT_MAX_MODS);
			assert(p < (int)kinfo.mbi.mi_mods_count);
			return &kinfo.module_list[p];
		}
	}

	panic("boot module %d not found", pnr);
}

static int alloc_for_vm;

static int
libexec_pg_alloc(struct exec_info *execi, vir_bytes vaddr, size_t len)
{
	pg_map(PG_ALLOCATEME, vaddr, vaddr + len, &kinfo);
	memset((char *)vaddr, 0, len);
	alloc_for_vm += len;

	return OK;
}

/*===========================================================================*
 *				arch_boot_proc				     *
 *===========================================================================*/
void
arch_boot_proc(struct boot_image *ip, struct proc *rp)
{
	multiboot_module_t *mod;
	struct ps_strings *psp;
	struct exec_info execi;
	vir_bytes *sp;

	/* VM loads everyone else; it alone has to be loaded for. */
	if (rp->p_nr != VM_PROC_NR)
		return;

	mod = bootmod(rp->p_nr);

	memset(&execi, 0, sizeof(execi));
	execi.stack_high = kinfo.user_sp;
	execi.stack_size = 64 * 1024;	/* must be preallocated */
	execi.proc_e = ip->endpoint;
	execi.hdr = (char *)phys2vir(mod->mod_start);
	execi.filesize = execi.hdr_len = mod->mod_end - mod->mod_start;
	strlcpy(execi.progname, ip->proc_name, sizeof(execi.progname));
	execi.frame_len = 0;

	execi.copymem = libexec_copy_memcpy;
	execi.clearmem = libexec_clear_memset;
	execi.allocmem_prealloc_junk = libexec_pg_alloc;
	execi.allocmem_prealloc_cleared = libexec_pg_alloc;
	execi.allocmem_ondemand = libexec_pg_alloc;
	execi.clearproc = NULL;

	/* The one place where the kernel writes a process's memory through
	 * the process's own mapping. */
	user_access_begin();

	if (libexec_load_elf(&execi) != OK)
		panic("VM loading failed");

	/*
	 * The initial stack: ps_strings on top and below it what crt0 looks
	 * for - argc, then the null ends of argv and envp.  The stack pointer
	 * has to be a multiple of 16 on entry.
	 */
	psp = (struct ps_strings *)(execi.stack_high -
	    sizeof(struct ps_strings));
	sp = (vir_bytes *)(((vir_bytes)psp - 4 * sizeof(*sp)) &
	    ~(vir_bytes)15);
	sp[0] = 0;
	sp[1] = 0;
	sp[2] = 0;
	psp->ps_argvstr = (char **)&sp[1];
	psp->ps_nargvstr = 0;
	psp->ps_envstr = (char **)&sp[2];
	psp->ps_nenvstr = 0;

	user_access_end();

	arch_proc_init(rp, execi.pc, (vir_bytes)sp, (vir_bytes)psp,
	    ip->proc_name);

	/* The image has been copied; the module is free memory again. */
	add_memmap(&kinfo, mod->mod_start, mod->mod_end - mod->mod_start);
	mod->mod_end = mod->mod_start = 0;

	kinfo.vm_allocated_bytes = alloc_for_vm;
}
