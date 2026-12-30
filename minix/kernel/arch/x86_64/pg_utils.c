/*
 * Physical memory at boot, and the page tables the kernel makes itself.
 *
 * head.S leaves a crude map behind: the first 4 GiB, all writable and all
 * executable, at the physical address and in the upper half.  The one built
 * here replaces it: text that cannot be written, data that cannot be
 * executed, a hole below every kernel stack, RAM and nothing else in the
 * linear map, and no trace of the kernel in the lower half.
 *
 * Processes get the kernel by sharing its one entry in the top-level table;
 * see pg_share_kernel().  The entries are global, so they survive the TLB
 * flush of an address space switch.
 */

#include "kernel/kernel.h"

#include <assert.h>
#include <string.h>

#include <machine/vm.h>
#include <machine/memory.h>
#include <machine/multiboot.h>

#include "archconst.h"
#include "arch_proto.h"

extern char __kernel_start[], __kernel_end[];
extern char __text_start[], __text_end[];
extern char __rodata_start[], __rodata_end[];

#define PG_KERNEL_RX	(AMD64_VM_PRESENT | AMD64_VM_GLOBAL)
#define PG_KERNEL_RO	(PG_KERNEL_RX | nx)
#define PG_KERNEL_RW	(PG_KERNEL_RX | AMD64_VM_WRITE | nx)
#define PG_KERNEL_WC	(PG_KERNEL_RW | AMD64_VM_PWT)	/* see MSR_PAT */
#define PG_KERNEL_UC	(PG_KERNEL_RW | AMD64_VM_PCD | AMD64_VM_PWT)
#define PG_USER_RW	(AMD64_VM_PRESENT | AMD64_VM_WRITE | AMD64_VM_USER)

/* Narrowing permissions is the last entry's business; see vm_lookup_desc(). */
#define PG_TABLE	(AMD64_VM_PRESENT | AMD64_VM_WRITE | AMD64_VM_USER)

/* The top-level slot the whole kernel half fits in: 512 GiB. */
#define KERNEL_PML4_SLOT	AMD64_VM_INDEX(KERNEL_VA_OFFSET, 0)

static phys_bytes kernel_root;		/* no lower half at all */
static phys_bytes boot_user_root;	/* the one VM is loaded into */

#define pt(pa)	((u64_t *)phys2vir(pa))

/*
 * RAM, as the loader describes it: all of it, free or not, because the
 * linear map has to cover the boot modules as well.
 */
#define MAX_RAM_RANGES	48

static struct {
	phys_bytes base;
	phys_bytes size;
} ram[MAX_RAM_RANGES];

static unsigned nram;

/*===========================================================================*
 *				pg_roundup				     *
 *===========================================================================*/
phys_bytes
pg_roundup(phys_bytes b)
{
	return (b + (AMD64_PAGE_SIZE - 1)) & ~(AMD64_PAGE_SIZE - 1);
}

/*===========================================================================*
 *				pg_rounddown				     *
 *===========================================================================*/
phys_bytes
pg_rounddown(phys_bytes b)
{
	return b & ~(AMD64_PAGE_SIZE - 1);
}

/*===========================================================================*
 *				pg_add_ram				     *
 *===========================================================================*/
void
pg_add_ram(phys_bytes base, phys_bytes size)
{
	phys_bytes end = base + size;

	/* The kernel hands on no more than VM can count, and maps no more. */
	if (end > VM_MAX_PHYS_MEM)
		end = VM_MAX_PHYS_MEM;
	base = pg_roundup(base);
	end = pg_rounddown(end);
	if (base >= end)
		return;

	if (nram >= MAX_RAM_RANGES)
		panic("more RAM ranges than this kernel can map");

	ram[nram].base = base;
	ram[nram].size = end - base;
	nram++;
}

/*===========================================================================*
 *				pg_is_ram				     *
 *===========================================================================*/
/* Whether phys2vir(pa) is a pointer the kernel may dereference. */
int
pg_is_ram(phys_bytes pa)
{
	unsigned i;

	for (i = 0; i < nram; i++)
		if (pa - ram[i].base < ram[i].size)
			return 1;

	return 0;
}

/*===========================================================================*
 *				add_memmap				     *
 *===========================================================================*/
void
add_memmap(kinfo_t *cbi, u64_t addr, u64_t len)
{
	int m;

	/*
	 * The ceiling is VM's, not the kernel's: phys_bytes is 64 bits here
	 * and the memory map has always carried 64-bit values, but VM hands
	 * out physical pages through the two-level, 32-bit page tables of
	 * servers/vm/pt.c. Showing it memory it cannot address would not
	 * fail, it would quietly wrap. See <machine/memory.h>, where the
	 * limit is named, and port/PORTING-LOG.md, stage 4 group 1.
	 */
	if (addr >= VM_MAX_PHYS_MEM)
		return;
	if (addr + len > VM_MAX_PHYS_MEM)
		len = VM_MAX_PHYS_MEM - addr;

	assert(cbi->mmap_size < MAXMEMMAP);

	addr = pg_roundup(addr);
	len = pg_rounddown(len);
	if (len == 0)
		return;

	assert(kernel_may_alloc);

	for (m = 0; m < MAXMEMMAP; m++) {
		phys_bytes highmark;

		if (cbi->memmap[m].mm_length)
			continue;

		cbi->memmap[m].mm_base_addr = addr;
		cbi->memmap[m].mm_length = len;
		cbi->memmap[m].type = MULTIBOOT_MEMORY_AVAILABLE;
		if (m >= cbi->mmap_size)
			cbi->mmap_size = m + 1;

		highmark = addr + len;
		if (highmark > cbi->mem_high_phys)
			cbi->mem_high_phys = highmark;

		return;
	}

	panic("no available memmap slot");
}

/*===========================================================================*
 *				cut_memmap				     *
 *===========================================================================*/
void
cut_memmap(kinfo_t *cbi, phys_bytes start, phys_bytes end)
{
	int m;

	start = pg_rounddown(start);
	end = pg_roundup(end);

	assert(kernel_may_alloc);

	for (m = 0; m < cbi->mmap_size; m++) {
		phys_bytes substart = start, subend = end;
		phys_bytes memaddr = cbi->memmap[m].mm_base_addr;
		phys_bytes memend = memaddr + cbi->memmap[m].mm_length;

		/* Narrow the cut to the part of this chunk it touches. */
		if (substart < memaddr) substart = memaddr;
		if (subend > memend) subend = memend;
		if (substart >= subend) continue;

		/* Drop the chunk and put back what is left of it. */
		cbi->memmap[m].mm_base_addr = cbi->memmap[m].mm_length = 0;
		if (substart > memaddr)
			add_memmap(cbi, memaddr, substart - memaddr);
		if (subend < memend)
			add_memmap(cbi, subend, memend - subend);
	}
}

/*===========================================================================*
 *				print_memmap				     *
 *===========================================================================*/
void
print_memmap(kinfo_t *cbi)
{
	int m;

	assert(cbi->mmap_size < MAXMEMMAP);
	for (m = 0; m < cbi->mmap_size; m++) {
		if (!cbi->memmap[m].mm_length)
			continue;
		printf("%016lx-%016lx ", (phys_bytes)cbi->memmap[m].mm_base_addr,
		    (phys_bytes)(cbi->memmap[m].mm_base_addr +
		    cbi->memmap[m].mm_length));
	}
	printf("\nfree chunks %d, memory ends at %016lx\n", cbi->mmap_size,
	    cbi->mem_high_phys);
}

/*===========================================================================*
 *				pg_alloc_page				     *
 *===========================================================================*/
phys_bytes
pg_alloc_page(kinfo_t *cbi)
{
	int m;

	assert(kernel_may_alloc);

	for (m = 0; m < cbi->mmap_size; m++) {
		multiboot_memory_map_t *mmap = &cbi->memmap[m];
		phys_bytes addr;

		if (!mmap->mm_length)
			continue;

		assert(!(mmap->mm_length % AMD64_PAGE_SIZE));
		assert(!(mmap->mm_base_addr % AMD64_PAGE_SIZE));

		addr = mmap->mm_base_addr;
		mmap->mm_base_addr += AMD64_PAGE_SIZE;
		mmap->mm_length -= AMD64_PAGE_SIZE;

		cbi->kernel_allocated_bytes_dynamic += AMD64_PAGE_SIZE;

		return addr;
	}

	panic("can't find free memory");
}

static phys_bytes
alloc_table(kinfo_t *cbi)
{
	phys_bytes pa = pg_alloc_page(cbi);

	memset(pt(pa), 0, AMD64_PAGE_SIZE);

	return pa;
}

/*===========================================================================*
 *				map_range				     *
 *===========================================================================*/
/*
 * Map [va, va + size) to pa, with 2 MiB pages where both addresses and what
 * is left allow it.  Ranges never overlap: a page over a table, or a table
 * under a page, is a mistake in the caller.
 */
static void
map_range(kinfo_t *cbi, phys_bytes root, vir_bytes va, phys_bytes pa,
	u64_t size, u64_t attrs)
{
	vir_bytes end = pg_roundup(va + size);

	va = pg_rounddown(va);
	pa = pg_rounddown(pa);

	while (va < end) {
		phys_bytes table_pa = root;
		u64_t *e, span;
		int level;

		for (level = 0; ; level++) {
			e = &pt(table_pa)[AMD64_VM_INDEX(va, level)];
			span = 1UL << AMD64_VM_LEVEL_SHIFT(level);

			if (level == 3 || (level == 2 &&
			    ((va | pa) & (span - 1)) == 0 && end - va >= span))
				break;

			if (!(*e & AMD64_VM_PRESENT))
				*e = alloc_table(cbi) | PG_TABLE;
			else if (*e & AMD64_VM_PS)
				panic("pg: %lx is inside a large page", va);

			table_pa = AMD64_VM_PFA(*e);
		}

		if (level == 2) {
			if (*e & AMD64_VM_PRESENT)
				panic("pg: large page over a table at %lx", va);
			*e = pa | attrs | AMD64_VM_PS;
		} else
			*e = pa | attrs;

		va += span;
		pa += span;
	}
}

/* Map a piece of the upper half to the physical memory under it. */
static void
map_high(kinfo_t *cbi, vir_bytes from, vir_bytes to, u64_t attrs)
{
	if (from < to)
		map_range(cbi, kernel_root, from, from - KERNEL_VA_OFFSET,
		    to - from, attrs);
}

/*===========================================================================*
 *				pg_mapkernel				     *
 *===========================================================================*/
void
pg_mapkernel(kinfo_t *cbi)
{
	u64_t nx = cpu_nx ? AMD64_VM_NX : 0;
	vir_bytes start = (vir_bytes)__kernel_start;
	vir_bytes end = (vir_bytes)__kernel_end;
	vir_bytes stacks = (vir_bytes)k_stacks_start;
	phys_bytes fb_pa, fb_size, dev_pa, dev_size;
	vir_bytes fb_va, dev_va;
	unsigned i;

	kernel_root = alloc_table(cbi);

	/* RAM, less the kernel image, which has permissions of its own. */
	for (i = 0; i < nram; i++) {
		vir_bytes lo = phys2vir(ram[i].base);
		vir_bytes hi = lo + ram[i].size;

		map_high(cbi, lo, MIN(hi, start), PG_KERNEL_RW);
		map_high(cbi, MAX(lo, end), hi, PG_KERNEL_RW);
	}

	map_high(cbi, start, (vir_bytes)__text_end, PG_KERNEL_RX);
	map_high(cbi, (vir_bytes)__rodata_start, (vir_bytes)__rodata_end,
	    PG_KERNEL_RO);
	map_high(cbi, (vir_bytes)__rodata_end, stacks, PG_KERNEL_RW);

	/* The lower half of each pair is the guard, and stays unmapped. */
	for (; stacks < (vir_bytes)k_stacks_end; stacks += 2 * K_STACK_SIZE)
		map_high(cbi, stacks + K_STACK_SIZE, stacks + 2 * K_STACK_SIZE,
		    PG_KERNEL_RW);
	map_high(cbi, (vir_bytes)k_stacks_end, end, PG_KERNEL_RW);

	if ((fb_size = fbcon_window(&fb_pa, &fb_va)) != 0)
		map_range(cbi, kernel_root, fb_va, fb_pa, fb_size,
		    PG_KERNEL_WC);
	if ((dev_size = lapic_window(&dev_pa, &dev_va)) != 0)
		map_range(cbi, kernel_root, dev_va, dev_pa, dev_size,
		    PG_KERNEL_UC);

	write_cr4(read_cr4() | AMD64_CR4_PGE);
	write_cr3(kernel_root);
	fbcon_move();
}

/* The same tables, on a CPU that comes later. */
void
pg_ap_load(void)
{
	write_cr4(read_cr4() | AMD64_CR4_PGE);
	write_cr3(kernel_root);
}

/*===========================================================================*
 *				pg_share_kernel				     *
 *===========================================================================*/
/*
 * Put the kernel into an address space.  One entry does it, and it never
 * changes: everything the kernel maps hangs off the table it points at.  The
 * kernel writes it, at the moment VM hands a new top-level table over, so VM
 * neither knows nor needs to know what is in the upper half.
 */
void
pg_share_kernel(phys_bytes root)
{
	pt(root)[KERNEL_PML4_SLOT] = pt(kernel_root)[KERNEL_PML4_SLOT];
}

/*===========================================================================*
 *				pg_clear				     *
 *===========================================================================*/
/* An empty lower half, for the boot process to be loaded into. */
void
pg_clear(void)
{
	assert(boot_user_root == 0);
	boot_user_root = alloc_table(&kinfo);
	pg_share_kernel(boot_user_root);
}

phys_bytes
pg_load(void)
{
	assert(boot_user_root != 0);
	write_cr3(boot_user_root);

	return boot_user_root;
}

/*===========================================================================*
 *				pg_map					     *
 *===========================================================================*/
void
pg_map(phys_bytes phys, vir_bytes vaddr, vir_bytes vaddr_end, kinfo_t *cbi)
{
	assert(boot_user_root != 0);
	assert(vaddr < USER_VA_END);
	assert(vaddr_end <= USER_VA_END);

	if (phys == PG_ALLOCATEME) {
		assert(!(vaddr % AMD64_PAGE_SIZE));
	} else {
		assert((vaddr % AMD64_PAGE_SIZE) ==
		    (phys % AMD64_PAGE_SIZE));
		vaddr = pg_rounddown(vaddr);
		phys = pg_rounddown(phys);
	}

	while (vaddr < vaddr_end) {
		phys_bytes source = phys;

		if (phys == PG_ALLOCATEME)
			source = pg_alloc_page(cbi);
		else
			phys += AMD64_PAGE_SIZE;

		assert(!(source % AMD64_PAGE_SIZE));
		map_range(cbi, boot_user_root, vaddr, source,
		    AMD64_PAGE_SIZE, PG_USER_RW);
		vaddr += AMD64_PAGE_SIZE;
	}

	refresh_tlb();
}

void
pg_info(reg_t *root, u64_t **root_v)
{
	assert(boot_user_root != 0);
	*root = boot_user_root;
	*root_v = pt(boot_user_root);
}
