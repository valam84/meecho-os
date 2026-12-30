/*
 * Хостовой стенд двух проверок, на которых держится изоляция:
 *
 *  - VM, do_munmap(): вызов VM_UNMAP_PHYS разрешён каждому процессу, поэтому
 *    у другого процесса можно снять только физическое отображение, которое
 *    сделал сам вызывающий, а неверный endpoint - ошибка, не panic();
 *  - ядро, do_vsafecopy(): число элементов называет вызывающий, а массив
 *    под них у ядра на SCPVEC_NR.
 *
 * Тела функций вырезает из дерева run.sh; здесь только их окружение.
 */
#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

typedef int endpoint_t;
typedef int cp_grant_id_t;
typedef unsigned long vir_bytes, phys_bytes;

#define OK		0
#define SELF		(-100)
#define NONE		(-101)
#define KERNEL		(-1)
#define SUSPEND		(-998)
#define VM_PROC_NR	8
#define VM_PAGE_SIZE	4096
#define SCPVEC_NR	64
#define CPF_READ	1
#define CPF_WRITE	2
#define NR_PROCS	32
#define roundup(x, y)	((((x) + (y) - 1) / (y)) * (y))

enum { VM_MUNMAP = 1, VM_UNMAP_PHYS, VM_SHM_UNMAP };

typedef struct {
	int m_type;
	endpoint_t m_source;
	struct { endpoint_t ep; void *vaddr; } m_lsys_vm_unmap_phys;
	struct { endpoint_t forwhom; void *addr; } m_lc_vm_shm_unmap;
	struct { void *vec_addr; int vec_size; } m_lsys_kern_vsafecopy;
	vir_bytes VMUM_ADDR, VMUM_LEN;
} message;

struct mem_type { int x; };
static struct mem_type mem_type_directphys, mem_type_anon;

struct vir_region {
	vir_bytes vaddr, length;
	struct mem_type *def_memtype;
	union { struct { phys_bytes phys; endpoint_t mapper; } direct; } param;
};
struct vmproc { endpoint_t vm_endpoint; int vm_regions_avl;
	struct vir_region r; };
static struct vmproc vmproc[NR_PROCS];

struct proc { endpoint_t p_endpoint; };
struct vir_addr { endpoint_t proc_nr_e; vir_bytes offset; };
struct vscp_vec { endpoint_t v_from, v_to; cp_grant_id_t v_gid;
	size_t v_offset; vir_bytes v_addr; size_t v_bytes; };

static jmp_buf died;
static int unmapped, copies;
static vir_bytes unmapped_len;
static size_t asked;

#define panic(...)		longjmp(died, 1)
#define sys_diagctl_stacktrace(e)	((void)(e))
#define munmap_vm_lin(a, l)	((void)(a))
#define map_unmap_region(v, r, o, l)	OK
#define region_search_root(a)	(*(a) ? (void *)(a) : NULL)
#define printf(...)		((void)0)	/* что печатает VM, не важно */

static int vm_isokendpt(endpoint_t e, int *n)
{
	*n = e;
	if (e < 0 || e >= NR_PROCS) return EINVAL;
	return vmproc[e].vm_endpoint == e ? OK : EDEADLK;
}
static struct vir_region *map_lookup(struct vmproc *p, vir_bytes a, void *x)
{
	return a >= p->r.vaddr && a < p->r.vaddr + p->r.length ? &p->r : NULL;
}
static int map_unmap_range(struct vmproc *p, vir_bytes a, vir_bytes l)
{
	unmapped = p->vm_endpoint; unmapped_len = l;
	return OK;
}
static int virtual_copy_vmcheck(struct proc *c, struct vir_addr *s,
	struct vir_addr *d, size_t bytes)
{
	asked = bytes;
	if (bytes == 0) return EDOM;
	/* Лишнее стенд только замечает: писать за массив ему незачем. */
	if (bytes > SCPVEC_NR * sizeof(struct vscp_vec)) return EFAULT;
	memcpy((void *)d->offset, (void *)s->offset, bytes);
	return OK;
}
static int safecopy(struct proc *c, endpoint_t g, endpoint_t e,
	cp_grant_id_t gid, size_t b, vir_bytes o, vir_bytes a, int acc)
{
	copies++;
	return OK;
}

#include "extracted.h"
#undef printf

static int bad, checks;
static void check(const char *what, int ok)
{
	checks++;
	if (!ok) { bad++; printf("FAIL  %s\n", what); }
}

#define DIED	(-9999)
static int unmap(int type, endpoint_t from, endpoint_t target, vir_bytes addr)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = type; m.m_source = from;
	m.m_lsys_vm_unmap_phys.ep = target;
	m.m_lsys_vm_unmap_phys.vaddr = (void *)addr;
	m.m_lc_vm_shm_unmap.forwhom = target;
	m.m_lc_vm_shm_unmap.addr = (void *)addr;
	m.VMUM_ADDR = addr; m.VMUM_LEN = VM_PAGE_SIZE;
	unmapped = NONE;
	if (setjmp(died)) return DIED;
	return do_munmap(&m);
}

static int vcopy(int els)
{
	static struct vscp_vec v[SCPVEC_NR];
	struct proc p = { 5 };
	message m;
	int i;

	for (i = 0; i < SCPVEC_NR; i++) { v[i].v_from = SELF; v[i].v_to = 7; }
	memset(&m, 0, sizeof(m));
	m.m_lsys_kern_vsafecopy.vec_addr = v;
	m.m_lsys_kern_vsafecopy.vec_size = els;
	asked = 0; copies = 0;
	return do_vsafecopy(&p, &m);
}

enum { USER = 20, VICTIM = 21, MAKER = 10, OTHER = 11, GONE = 30 };
#define A	0x10000UL

static void region(int e, struct mem_type *t, endpoint_t mapper)
{
	vmproc[e].vm_endpoint = e;
	vmproc[e].r.vaddr = A; vmproc[e].r.length = 4 * VM_PAGE_SIZE;
	vmproc[e].r.def_memtype = t; vmproc[e].r.param.direct.mapper = mapper;
}

int main(void)
{
	int i, r;

	for (i = 0; i < NR_PROCS; i++) vmproc[i].vm_endpoint = NONE;
	region(USER, &mem_type_directphys, USER);
	region(MAKER, &mem_type_anon, NONE);
	region(OTHER, &mem_type_anon, NONE);

	/* Своё снимается, как снималось. */
	check("own, SELF", unmap(VM_UNMAP_PHYS, USER, SELF, A) == OK &&
	    unmapped == USER && unmapped_len == 4 * VM_PAGE_SIZE);
	check("own, by endpoint", unmap(VM_UNMAP_PHYS, USER, USER, A) == OK &&
	    unmapped == USER);
	check("munmap(2)", unmap(VM_MUNMAP, USER, SELF, A) == OK &&
	    unmapped == USER && unmapped_len == VM_PAGE_SIZE);
	check("own, nothing there",
	    unmap(VM_UNMAP_PHYS, USER, SELF, 0x900000) == EFAULT);

	/* Чужая обычная память: никому. */
	region(VICTIM, &mem_type_anon, NONE);
	check("another's memory", unmap(VM_UNMAP_PHYS, USER, VICTIM, A) ==
	    EPERM && unmapped == NONE);
	check("another's memory, a service",
	    unmap(VM_UNMAP_PHYS, OTHER, VICTIM, A) == EPERM &&
	    unmapped == NONE);
	/* Значение в union обычной области не должно сойти за хозяина. */
	region(VICTIM, &mem_type_anon, USER);
	check("another's memory, union says us",
	    unmap(VM_UNMAP_PHYS, USER, VICTIM, A) == EPERM &&
	    unmapped == NONE);

	/* Физическое отображение у другого: только тому, кто его сделал. */
	region(VICTIM, &mem_type_directphys, MAKER);
	check("made by the caller", unmap(VM_UNMAP_PHYS, MAKER, VICTIM, A) ==
	    OK && unmapped == VICTIM);
	check("made by someone else", unmap(VM_UNMAP_PHYS, OTHER, VICTIM, A)
	    == EPERM && unmapped == NONE);
	check("another's, nothing there",
	    unmap(VM_UNMAP_PHYS, USER, VICTIM, 0x900000) == EPERM);

	/* Неверный endpoint - ошибка вызывающего, а не конец VM. */
	check("no such process", unmap(VM_UNMAP_PHYS, USER, GONE, A) == EINVAL);
	check("not a process at all",
	    unmap(VM_UNMAP_PHYS, USER, 12345, A) == EINVAL);
	check("SHM_UNMAP, no such process",
	    unmap(VM_SHM_UNMAP, OTHER, GONE, A) == EINVAL);

	/* Сервер IPC снимает разделяемую память у других, как и раньше. */
	region(VICTIM, &mem_type_anon, NONE);
	check("SHM_UNMAP", unmap(VM_SHM_UNMAP, OTHER, VICTIM, A) == OK &&
	    unmapped == VICTIM);

	/* do_vsafecopy(): 1..SCPVEC_NR проходит, остальное не копируется. */
	check("vsafecopy 1", vcopy(1) == OK && copies == 1);
	check("vsafecopy SCPVEC_NR", vcopy(SCPVEC_NR) == OK &&
	    copies == SCPVEC_NR);
	check("vsafecopy 0, as before", vcopy(0) == EDOM && copies == 0);
	r = vcopy(SCPVEC_NR + 1);
	check("vsafecopy SCPVEC_NR + 1", r == EINVAL && asked == 0);
	r = vcopy(0x7fffffff);
	check("vsafecopy INT_MAX", r == EINVAL && asked == 0);
	r = vcopy(-1);
	check("vsafecopy -1", r == EINVAL && asked == 0);

	printf("%d checks, %d failed\n", checks, bad);
	return bad != 0;
}
