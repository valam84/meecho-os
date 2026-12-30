/*
 * How the kernel reaches a process's memory.
 *
 * All of RAM is mapped in the upper half at a fixed offset, and the upper
 * half is the same in every page table.  So the kernel translates an address
 * itself, by walking the process's tables, and then uses its own pointer to
 * the page: no window has to be opened and no fault has to be caught.  What
 * the hardware would have refused, the walk refuses, because it reads the
 * permission bits too.  This is the aarch64 port's memory.c with the entry
 * format changed; the functions that do not look at an entry are the same.
 *
 * The one exception is the message copy, in usercopy.S.
 */

#include "kernel/kernel.h"
#include "kernel/proc.h"
#include "kernel/vm.h"

#include <machine/vm.h>

#include <minix/type.h>
#include <minix/syslib.h>
#include <string.h>
#include <assert.h>

#include "arch_proto.h"
#include "kernel/proto.h"
#include "kernel/debug.h"
#include "kernel/ktrace.h"

#define HASPT(procptr)	((procptr)->p_seg.p_cr3 != 0)

/* Defined in kernel.lds. */
extern char usermapped_start, usermapped_end, usermapped_nonglo_start;

static int usermapped_glo_index = -1, usermapped_index = -1,
	first_um_idx = -1;

phys_bytes
vir2phys(void *ptr)
{
	return (phys_bytes)ptr - KERNEL_VA_OFFSET;
}

void
memory_init(void)
{
	/* Nothing to reserve: there are no windows to map pages through. */
}

void
mem_clear_mapcache(void)
{
	/* And so nothing cached in them. */
}

/*===========================================================================*
 *				mem_kern_ptr				     *
 *===========================================================================*/
/*
 * A pointer the kernel may use for the physical page at pa, or NULL.  An
 * address out of a page table may name a device, or nothing at all.
 */
static void *
mem_kern_ptr(phys_bytes pa)
{
	if (!pg_is_ram(pa))
		return NULL;

	return (void *)phys2vir(pa);
}

/*===========================================================================*
 *				vm_lookup_desc				     *
 *===========================================================================*/
/*
 * Translate an address the way the processor would for user mode, and hand
 * back the entry that maps the page, whose bits say what may be done to it.
 *
 * Permissions narrow on the way down: a table entry without USER or WRITE
 * takes them away from everything below it.  VM sets both in every table
 * entry, and the walk does not take its word for it.
 */
int
vm_lookup_desc(const struct proc *proc, vir_bytes virtual,
	phys_bytes *physical, u64_t *desc)
{
	phys_bytes table_pa;
	u64_t allow = AMD64_VM_USER | AMD64_VM_WRITE;
	int level;

	assert(proc);
	assert(physical);
	assert(!isemptyp(proc));
	assert(HASPT(proc));

	/*
	 * The upper half is in this table too, and it is the kernel's.  Bits
	 * above 47 are in no index, so without the check an address with
	 * garbage there would also be taken for another one.
	 */
	if (virtual >= USER_VA_END)
		return EFAULT;

	table_pa = proc->p_seg.p_cr3 & AMD64_VM_ADDR_MASK;

	for (level = 0; ; level++) {
		unsigned shift = AMD64_VM_LEVEL_SHIFT(level);
		u64_t *table = mem_kern_ptr(table_pa);
		u64_t e, mask;

		if (table == NULL)
			return EFAULT;

		e = table[AMD64_VM_INDEX(virtual, level)];
		allow &= e;

		if (!(e & AMD64_VM_PRESENT) || !(allow & AMD64_VM_USER))
			return EFAULT;

		if (level < 3 && !(level > 0 && (e & AMD64_VM_PS))) {
			table_pa = AMD64_VM_PFA(e);
			continue;
		}

		mask = (1UL << shift) - 1;
		*physical = (AMD64_VM_PFA(e) & ~mask) | (virtual & mask);
		if (desc != NULL)
			*desc = (e & ~AMD64_VM_WRITE) |
			    (allow & AMD64_VM_WRITE);
		return OK;
	}
}

int
vm_lookup(const struct proc *proc, const vir_bytes virtual,
	phys_bytes *physical, u32_t *ptent)
{
	/* The interface has room for a 32-bit entry; nobody asks for one. */
	if (ptent != NULL)
		panic("vm_lookup: ptent cannot hold a 64-bit entry");

	return vm_lookup_desc(proc, virtual, physical, NULL);
}

/*===========================================================================*
 *				vm_lookup_range				     *
 *===========================================================================*/
size_t
vm_lookup_range(const struct proc *proc, vir_bytes vir_addr,
	phys_bytes *phys_addr, size_t bytes)
{
	/*
	 * How much of the range starting at vir_addr is contiguous in
	 * physical memory: between 0 and bytes. If nonzero and phys_addr is
	 * not NULL, the physical address of the start is stored there. The
	 * caller has already established that the range is valid for the
	 * process; this only answers about contiguity.
	 */
	phys_bytes phys, next_phys;
	size_t len;

	assert(proc);
	assert(bytes > 0);
	assert(HASPT(proc));

	if (vm_lookup_desc(proc, vir_addr, &phys, NULL) != OK)
		return 0;

	if (phys_addr != NULL)
		*phys_addr = phys;

	len = AMD64_PAGE_SIZE - (vir_addr % AMD64_PAGE_SIZE);
	vir_addr += len;
	next_phys = phys + len;

	while (len < bytes) {
		if (vm_lookup_desc(proc, vir_addr, &phys, NULL) != OK)
			break;

		if (next_phys != phys)
			break;

		len += AMD64_PAGE_SIZE;
		vir_addr += AMD64_PAGE_SIZE;
		next_phys += AMD64_PAGE_SIZE;
	}

	/* The last step may have gone past what was asked for. */
	return MIN(bytes, len);
}

/*===========================================================================*
 *				vm_check_range				     *
 *===========================================================================*/
int
vm_check_range(struct proc *caller, struct proc *target, vir_bytes vir_addr,
	size_t bytes, int writeflag)
{
	/*
	 * Ask VM to make a range of the target's memory usable, on behalf of
	 * caller. The call suspends caller and is expected to be made a
	 * second time once VM has answered, which is when the result of the
	 * first attempt is returned.
	 */
	int r;

	if ((caller->p_misc_flags & MF_KCALL_RESUME) &&
	    (r = caller->p_vmrequest.vmresult) != OK)
		return r;

	vm_suspend(caller, target, vir_addr, bytes, VMSTYPE_KERNELCALL,
	    writeflag);

	return VMSUSPEND;
}

/*===========================================================================*
 *			      check_resumed_caller			     *
 *===========================================================================*/
/* What VM decided, if this call is the second half of a suspended one. */
static int
check_resumed_caller(struct proc *caller)
{
	if (caller && (caller->p_misc_flags & MF_KCALL_RESUME)) {
		assert(caller->p_vmrequest.vmresult != VMSUSPEND);
		return caller->p_vmrequest.vmresult;
	}

	return OK;
}

/*===========================================================================*
 *				resolve					     *
 *===========================================================================*/
/*
 * A kernel pointer for addr in pr, and in *bytes how much of what was asked
 * it covers: at most to the end of the page.  pr == NULL means a physical
 * address, a kernel task means a kernel address.
 *
 * Failure is EFAULT, for "not mapped" and "not writable" alike: both are
 * VM's to put right, and the callers send it both.
 */
static int
resolve(const struct proc *pr, vir_bytes addr, vir_bytes *bytes, int write,
	void **kaddr)
{
	phys_bytes pa;
	u64_t desc;

	if (pr != NULL && iskernelp(pr)) {
		*kaddr = (void *)addr;
		return OK;
	}

	if (pr == NULL)
		pa = addr;
	else {
		if (!HASPT(pr) || vm_lookup_desc(pr, addr, &pa, &desc) != OK)
			return EFAULT;

		/* A page VM keeps read-only is copy-on-write; the kernel's
		 * own mapping would let the write through. */
		if (write && !(desc & AMD64_VM_WRITE))
			return EFAULT;
	}

	if ((*kaddr = mem_kern_ptr(pa)) == NULL)
		return EFAULT;

	*bytes = MIN(*bytes, AMD64_PAGE_SIZE - (addr % AMD64_PAGE_SIZE));

	return OK;
}

/*===========================================================================*
 *				lin_lin_copy				     *
 *===========================================================================*/
/*
 * Copy between two address spaces, either of which may be physical memory,
 * the kernel, or a process.
 *
 * The name is the one i386 and earm use for the same job, so that the three
 * can be compared; the body is not. There is no window to open, no page
 * directory to reload and no fault to catch - just two lookups and a copy,
 * bounded by whichever side runs out of contiguous memory first.
 */
static int
lin_lin_copy(struct proc *srcproc, vir_bytes srclinaddr,
	struct proc *dstproc, vir_bytes dstlinaddr, vir_bytes bytes)
{
	if (srcproc)
		assert(!RTS_ISSET(srcproc, RTS_SLOT_FREE));
	if (dstproc)
		assert(!RTS_ISSET(dstproc, RTS_SLOT_FREE));
	if (srcproc)
		assert(!RTS_ISSET(srcproc, RTS_VMINHIBIT));
	if (dstproc)
		assert(!RTS_ISSET(dstproc, RTS_VMINHIBIT));

	while (bytes > 0) {
		vir_bytes chunk = bytes;
		void *src, *dst;

		if (resolve(srcproc, srclinaddr, &chunk, 0, &src) != OK)
			return EFAULT_SRC;
		if (resolve(dstproc, dstlinaddr, &chunk, 1, &dst) != OK)
			return EFAULT_DST;

		/*
		 * The source lookup ran before the destination shortened the
		 * chunk. That is fine - it answered about the first byte, and
		 * a shorter run starting there is still inside what it
		 * covered.
		 */
		memcpy(dst, src, chunk);

		bytes -= chunk;
		srclinaddr += chunk;
		dstlinaddr += chunk;
	}

	return OK;
}

/*===========================================================================*
 *				virtual_copy_f				     *
 *===========================================================================*/
int
virtual_copy_f(struct proc *caller, struct vir_addr *src_addr,
	struct vir_addr *dst_addr, vir_bytes bytes, int vmcheck)
{
	struct vir_addr *vir_addr[2];
	struct proc *procs[2];
	int i, r;

	assert((vmcheck && caller) || (!vmcheck && !caller));

	if (bytes <= 0)
		return EDOM;

	vir_addr[_SRC_] = src_addr;
	vir_addr[_DST_] = dst_addr;

	for (i = _SRC_; i <= _DST_; i++) {
		endpoint_t proc_e = vir_addr[i]->proc_nr_e;
		int proc_nr;

		if (proc_e == NONE) {
			procs[i] = NULL;	/* a physical address */
		} else {
			if (!isokendpt(proc_e, &proc_nr)) {
				printf("virtual_copy: no reasonable "
				    "endpoint\n");
				return ESRCH;
			}
			procs[i] = proc_addr(proc_nr);
		}
	}

	if ((r = check_resumed_caller(caller)) != OK)
		return r;

	r = lin_lin_copy(procs[_SRC_], vir_addr[_SRC_]->offset,
	    procs[_DST_], vir_addr[_DST_]->offset, bytes);
	if (r == OK)
		return OK;

	if (r != EFAULT_SRC && r != EFAULT_DST)
		panic("lin_lin_copy failed: %d", r);

	if (!vmcheck || !caller)
		return r;

	/*
	 * One side was unmapped, or - and this is the case the 32-bit ports
	 * reach through a page fault instead - mapped in a way that forbids
	 * the access. Either way VM is the one who can do something about it,
	 * and the call is suspended until it has.
	 */
	if (r == EFAULT_SRC) {
		assert(procs[_SRC_]);
		vm_suspend(caller, procs[_SRC_], vir_addr[_SRC_]->offset,
		    bytes, VMSTYPE_KERNELCALL, 0);
	} else {
		assert(procs[_DST_]);
		vm_suspend(caller, procs[_DST_], vir_addr[_DST_]->offset,
		    bytes, VMSTYPE_KERNELCALL, 1);
	}

	return VMSUSPEND;
}

/*===========================================================================*
 *				data_copy				     *
 *===========================================================================*/
int
data_copy(const endpoint_t from_proc, const vir_bytes from_addr,
	const endpoint_t to_proc, const vir_bytes to_addr, size_t bytes)
{
	struct vir_addr src, dst;

	src.offset = from_addr;
	dst.offset = to_addr;
	src.proc_nr_e = from_proc;
	dst.proc_nr_e = to_proc;
	assert(src.proc_nr_e != NONE);
	assert(dst.proc_nr_e != NONE);

	return virtual_copy(&src, &dst, bytes);
}

/*===========================================================================*
 *				data_copy_vmcheck			     *
 *===========================================================================*/
int
data_copy_vmcheck(struct proc *caller, const endpoint_t from_proc,
	const vir_bytes from_addr, const endpoint_t to_proc,
	const vir_bytes to_addr, size_t bytes)
{
	struct vir_addr src, dst;

	src.offset = from_addr;
	dst.offset = to_addr;
	src.proc_nr_e = from_proc;
	dst.proc_nr_e = to_proc;
	assert(src.proc_nr_e != NONE);
	assert(dst.proc_nr_e != NONE);

	return virtual_copy_vmcheck(caller, &src, &dst, bytes);
}

/*===========================================================================*
 *				vm_memset				     *
 *===========================================================================*/
int
vm_memset(struct proc *caller, endpoint_t who, phys_bytes ph, int c,
	phys_bytes count)
{
	struct proc *whoptr = NULL;
	phys_bytes left = count;
	vir_bytes cur = ph;
	int r;

	if ((r = check_resumed_caller(caller)) != OK)
		return r;

	/* NONE means ph is physical; anything else means it is virtual. */
	if (who != NONE && !(whoptr = endpoint_lookup(who)))
		return ESRCH;

	c &= 0xFF;

	while (left > 0) {
		vir_bytes chunk = left;
		void *dst;

		if (resolve(whoptr, cur, &chunk, 1, &dst) != OK) {
			/*
			 * A process can be helped; a bad physical address
			 * cannot, and the caller had no business handing one
			 * over. Only VM asks for physical ranges, and a VM
			 * that has miscounted its pages is a VM that should
			 * hear EFAULT and report it - not a kernel that stops
			 * before VM could say what it was doing.
			 */
			if (whoptr == NULL) {
				printf("vm_memset: %s / %d: bad physical address "
				    "0x%lx\n", caller->p_name, caller->p_endpoint,
				    (unsigned long)cur);
				return EFAULT;
			}

			vm_suspend(caller, whoptr, ph, count,
			    VMSTYPE_KERNELCALL, 1);
			return VMSUSPEND;
		}

		memset(dst, c, chunk);

		cur += chunk;
		left -= chunk;
	}

	return OK;
}

/*===========================================================================*
 *				arch_port_copy				     *
 *===========================================================================*/
/*
 * String I/O between a port and a process's buffer.  Reading a device's data
 * port consumes the data, so the call cannot be restarted halfway: the whole
 * buffer is checked first, and VM asked to repair it, before a single access
 * is made.
 */
int
arch_port_copy(struct proc *caller, struct proc *pr, vir_bytes buf,
	size_t count, int size, u16_t port, int input)
{
	vir_bytes addr, chunk;
	size_t left;
	void *p;
	int r;

	if (count % size != 0 || buf % size != 0)
		return EINVAL;
	if ((r = check_resumed_caller(caller)) != OK)
		return r;

	for (addr = buf, left = count; left > 0; addr += chunk, left -= chunk) {
		chunk = left;
		if (resolve(pr, addr, &chunk, input, &p) != OK) {
			vm_suspend(caller, pr, buf, count, VMSTYPE_KERNELCALL,
			    input);
			return VMSUSPEND;
		}
	}

	for (addr = buf, left = count; left > 0; addr += chunk, left -= chunk) {
		unsigned long n;

		chunk = left;
		if (resolve(pr, addr, &chunk, input, &p) != OK)
			panic("arch_port_copy: page went away");
		n = chunk / size;

		if (input && size == 1)
			__asm__ volatile("rep insb" : "+D"(p), "+c"(n) :
			    "d"(port) : "memory");
		else if (input)
			__asm__ volatile("rep insw" : "+D"(p), "+c"(n) :
			    "d"(port) : "memory");
		else if (size == 1)
			__asm__ volatile("rep outsb" : "+S"(p), "+c"(n) :
			    "d"(port) : "memory");
		else
			__asm__ volatile("rep outsw" : "+S"(p), "+c"(n) :
			    "d"(port) : "memory");
	}

	return OK;
}

/*===========================================================================*
 *			   __switch_address_space			     *
 *===========================================================================*/
/*
 * A write to CR3 drops all of the TLB but the kernel's global entries, so it
 * is skipped when the space is already loaded - the common case, on the way
 * out of a system call.  A change VM made to a loaded table comes with
 * VMCTL_FLUSHTLB, not through here.
 */
void
__switch_address_space(struct proc *p, struct proc **__ptproc)
{
	reg_t cr3 = p->p_seg.p_cr3;

	/* Kernel tasks have no address space and run in anyone's. */
	if (cr3 == 0)
		return;

	*__ptproc = p;

	/* On another CPU VM cannot flush; it leaves a mark on the process. */
	if (cr3 == read_cr3() && !(p->p_misc_flags & MF_FLUSH_TLB))
		return;

	KTRACE_EV(KTV_ASIDSW);
	write_cr3(cr3);
}

/*===========================================================================*
 *				arch_phys_map				     *
 *===========================================================================*/
/*
 * What VM has to map into every process: the pages the kernel publishes to
 * user space, minix_kerninfo and what it points at, and nothing else.  The
 * kernel's own half needs no help from VM; see pg_share_kernel().
 */
int
arch_phys_map(const int index, phys_bytes *addr, phys_bytes *len, int *flags)
{
	static int first = 1;
	int freeidx = 0;
	vir_bytes glo_len = (vir_bytes)&usermapped_nonglo_start -
	    (vir_bytes)&usermapped_start;

	if (first) {
		memset(&minix_kerninfo, 0, sizeof(minix_kerninfo));
		if (glo_len > 0)
			usermapped_glo_index = freeidx++;

		usermapped_index = freeidx++;
		first_um_idx = usermapped_index;
		if (usermapped_glo_index != -1)
			first_um_idx = usermapped_glo_index;
		first = 0;
	}

	if (index == usermapped_glo_index) {
		*addr = vir2phys(&usermapped_start);
		*len = glo_len;
		*flags = VMMF_USER | VMMF_GLO;
		return OK;
	} else if (index == usermapped_index) {
		*addr = vir2phys(&usermapped_nonglo_start);
		*len = (vir_bytes)&usermapped_end -
		    (vir_bytes)&usermapped_nonglo_start;
		*flags = VMMF_USER;
		return OK;
	}

	return EINVAL;
}

/*===========================================================================*
 *			     arch_phys_map_reply			     *
 *===========================================================================*/
int
arch_phys_map_reply(const int index, const vir_bytes addr)
{
	if (index == first_um_idx) {
		vir_bytes usermapped_offset;

		/* The pointers in minix_kerninfo move with the pages, by
		 * the distance between the two halves of the address space. */
		usermapped_offset = addr - (vir_bytes)&usermapped_start;
#define FIXEDPTR(ptr) (void *) ((vir_bytes)(ptr) + usermapped_offset)
#define ASSIGN(minixstruct) \
	minix_kerninfo.minixstruct = FIXEDPTR(&minixstruct)
		ASSIGN(kinfo);
		ASSIGN(machine);
		ASSIGN(kmessages);
		ASSIGN(loadinfo);
		ASSIGN(kuserinfo);
		ASSIGN(arm_frclock);
		ASSIGN(kclockinfo);
#undef ASSIGN
#undef FIXEDPTR

		minix_kerninfo.kerninfo_magic = KERNINFO_MAGIC;
		minix_kerninfo.minix_feature_flags = minix_feature_flags;
		minix_kerninfo_user = (vir_bytes)((vir_bytes)&minix_kerninfo +
		    usermapped_offset);

		minix_kerninfo.ki_flags |= MINIX_KIF_USERINFO;

		return OK;
	}

	if (index == usermapped_index)
		return OK;

	/* There is nothing else to reply about; see arch_phys_map(). */
	return EINVAL;
}

int
arch_enable_paging(struct proc *caller)
{
	assert(caller->p_seg.p_cr3);

	/* VM has built its own page table; from here on it runs in it. */
	switch_address_space(caller);

	return OK;
}

void
release_address_space(struct proc *pr)
{
	pr->p_seg.p_cr3_v = NULL;
	barrier();
}
