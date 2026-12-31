/*
 * ACPI, as far as switching the machine off and counting its CPUs.
 *
 * On a PC power is a register whose address and whose value for "off" are in
 * tables the firmware leaves in memory.  The value sits in the DSDT's
 * bytecode, but in the one form everybody uses - Name (_S5_, Package {a, b,
 * ...}) with constants - so it is found by its name, without an interpreter.
 * Everything else that ACPI has to say - the battery, the lid, the
 * temperature - takes one, and is the acpi service's (minix/drivers/power/acpi).
 *
 * The tables are read while the loader's map of the first 4 GiB is in place:
 * the memory they lie in is not RAM to the kernel's own map.
 */

#include "kernel/kernel.h"

#include <string.h>

#include <machine/vm.h>

#include "arch_proto.h"

/* Of every table. */
struct sdt {
	char sig[4];
	u32_t length;
	u8_t revision, checksum;
	char oem[18];
	u32_t creator, creator_revision;
} __attribute__((packed));

struct rsdp {
	char sig[8];
	u8_t checksum;
	char oem[6];
	u8_t revision;
	u32_t rsdt;
	u32_t length;			/* from here on, revision 2 and up */
	u64_t xsdt;
} __attribute__((packed));

/* An address that says which space it is in. */
struct gas {
	u8_t space, width, offset, access;
	u64_t addr;
} __attribute__((packed));

#define GAS_IO	1

struct fadt {
	struct sdt h;
	u32_t facs, dsdt;
	u8_t model, profile;
	u16_t sci_irq;
	u32_t smi_cmd;
	u8_t acpi_enable, acpi_disable, s4bios, pstate;
	u32_t pm1_evt[2], pm1_cnt[2];
	u8_t unused1[140 - 72];
	u64_t x_dsdt;
	struct gas x_pm1_evt[2], x_pm1_cnt[2];
} __attribute__((packed));

_Static_assert(offsetof(struct fadt, x_pm1_cnt) == 172, "FADT");

#define HAS(t, f) \
	((t)->h.length >= offsetof(struct fadt, f) + sizeof((t)->f))

/* The interrupt controllers: this, and then entries of all kinds. */
struct madt {
	struct sdt h;
	u32_t lapic, flags;
	u8_t entries[];
} __attribute__((packed));

#define MADT_LAPIC	0	/* length 8 */
#define MADT_X2APIC	9	/* length 16 */
#define MADT_ENABLED	0x1

/* PM1 control */
#define SCI_EN		0x0001		/* ACPI, not the firmware, is in charge */
#define SLP_TYP(t)	((t) << 10)
#define SLP_EN		0x2000

/* The bytecode */
#define AML_ZERO	0x00
#define AML_ONE		0x01
#define AML_NAME	0x08
#define AML_BYTE	0x0a
#define AML_WORD	0x0b
#define AML_PACKAGE	0x12

#define MAX_LISTED	256
u32_t acpi_cpus[MAX_LISTED];
unsigned acpi_ncpus;

static u16_t pm1_cnt[2], smi_cmd;
static u8_t enable_cmd, slp_typ[2];

static int
sum_ok(const void *p, size_t len)
{
	const u8_t *b = p;
	u8_t sum = 0;

	while (len-- > 0)
		sum += *b++;
	return sum == 0;
}

/* The table at an address the firmware gave, or NULL if it is none. */
static const struct sdt *
table(phys_bytes pa)
{
	const struct sdt *t;

	if (pa == 0 || pa > VM_MAX_PHYS_MEM - 0x1000)
		return NULL;
	t = (const struct sdt *)phys2vir(pa);
	if (t->length < sizeof(*t) || t->length > VM_MAX_PHYS_MEM - pa ||
	    t->length > 16 * 1024 * 1024 || !sum_ok(t, t->length))
		return NULL;
	return t;
}

/* A constant; the byte after it, or NULL if it is something else. */
static const u8_t *
constant(const u8_t *p, const u8_t *end, u8_t *val)
{
	if (p + 3 > end)
		return NULL;
	switch (p[0]) {
	case AML_ZERO:	*val = 0; return p + 1;
	case AML_ONE:	*val = 1; return p + 1;
	case AML_BYTE:	*val = p[1]; return p + 2;
	case AML_WORD:	*val = p[1]; return p + 3;
	}
	return NULL;
}

static int
find_s5(const struct sdt *t)
{
	const u8_t *start = (const u8_t *)(t + 1), *p, *q;
	const u8_t *end = (const u8_t *)t + t->length;
	u8_t a, b;

	for (p = start; p + 12 < end; p++) {
		if (memcmp(p, "_S5_", 4) != 0 || p == start ||
		    !(p[-1] == AML_NAME ||
		    (p[-1] == '\\' && p - 1 > start && p[-2] == AML_NAME)))
			continue;
		q = p + 4;
		if (*q++ != AML_PACKAGE)
			continue;
		q += 1 + (*q >> 6);		/* the package's length */
		q++;				/* how many elements */
		if ((q = constant(q, end, &a)) == NULL ||
		    constant(q, end, &b) == NULL)
			continue;
		slp_typ[0] = a & 7;
		slp_typ[1] = b & 7;
		return 1;
	}
	return 0;
}

/*
 * The CPUs the firmware offers.  An entry is there for every socket and core
 * the board could have; those that exist are marked.
 */
static void
list_cpus(const struct madt *m)
{
	const u8_t *p = m->entries, *end = (const u8_t *)m + m->h.length;
	u32_t id, flags;

	for (; p + 2 <= end && p[1] >= 2 && p + p[1] <= end; p += p[1]) {
		if (p[0] == MADT_LAPIC && p[1] >= 8) {
			id = p[3];
			memcpy(&flags, p + 4, 4);
		} else if (p[0] == MADT_X2APIC && p[1] >= 16) {
			memcpy(&id, p + 4, 4);
			memcpy(&flags, p + 8, 4);
		} else
			continue;
		if ((flags & MADT_ENABLED) && acpi_ncpus < MAX_LISTED)
			acpi_cpus[acpi_ncpus++] = id;
	}
}

static u16_t
io_port(const struct gas *x, u32_t old)
{
	if (x != NULL && x->space == GAS_IO && x->addr != 0 &&
	    x->addr <= 0xffff)
		return (u16_t)x->addr;
	return old <= 0xffff ? (u16_t)old : 0;
}

static const struct rsdp *
scan(phys_bytes from, phys_bytes to)
{
	phys_bytes pa;

	for (pa = from; pa < to; pa += 16) {
		const struct rsdp *r = (const struct rsdp *)phys2vir(pa);

		if (memcmp(r->sig, "RSD PTR ", 8) == 0 && sum_ok(r, 20))
			return r;
	}
	return NULL;
}

/*
 * The loader passes a copy of the root pointer if it is GRUB's Multiboot 2;
 * otherwise it is where a BIOS keeps it.
 */
void
acpi_init(phys_bytes rsdp_pa)
{
	const struct rsdp *rsdp = NULL;
	const struct sdt *root = NULL, *t, *dsdt;
	const struct fadt *fadt = NULL;
	unsigned i, n, width = 4, found = 0;
	phys_bytes pa;

	if (rsdp_pa != 0) {
		rsdp = (const struct rsdp *)phys2vir(rsdp_pa);
		if (memcmp(rsdp->sig, "RSD PTR ", 8) != 0 || !sum_ok(rsdp, 20))
			rsdp = NULL;
	}
	if (rsdp == NULL) {
		pa = (phys_bytes)*(const u16_t *)phys2vir(0x40e) << 4;
		if (pa >= 0x80000 && pa < 0xa0000)
			rsdp = scan(pa, pa + 0x400);
	}
	if (rsdp == NULL)
		rsdp = scan(0xe0000, 0x100000);
	if (rsdp == NULL)
		return;

	if (rsdp->revision >= 2 && (root = table(rsdp->xsdt)) != NULL)
		width = 8;
	else if ((root = table(rsdp->rsdt)) == NULL)
		return;
	n = (root->length - sizeof(*root)) / width;

#define ENTRY(i) (width == 8 ? ((const u64_t *)(root + 1))[i] : \
	((const u32_t *)(root + 1))[i])

	for (i = 0; i < n; i++) {
		if ((t = table(ENTRY(i))) == NULL)
			continue;
		if (memcmp(t->sig, "FACP", 4) == 0 && t->length >= 72 &&
		    fadt == NULL)
			fadt = (const struct fadt *)t;
		if (memcmp(t->sig, "APIC", 4) == 0 && acpi_ncpus == 0 &&
		    t->length >= sizeof(struct madt))
			list_cpus((const struct madt *)t);
	}
	if (fadt == NULL)
		return;
	/* For the acpi service, which reads the rest. */
	machine.acpi_rsdp = vir2phys(__UNCONST(rsdp));

	dsdt = HAS(fadt, x_dsdt) ? table(fadt->x_dsdt) : NULL;
	if (dsdt == NULL)
		dsdt = table(fadt->dsdt);
	if (dsdt != NULL)
		found = find_s5(dsdt);
	for (i = 0; i < n && !found; i++)
		if ((t = table(ENTRY(i))) != NULL &&
		    memcmp(t->sig, "SSDT", 4) == 0)
			found = find_s5(t);
	if (!found)
		return;

	for (i = 0; i < 2; i++)
		pm1_cnt[i] = io_port(HAS(fadt, x_pm1_cnt) ?
		    &fadt->x_pm1_cnt[i] : NULL, fadt->pm1_cnt[i]);
	smi_cmd = io_port(NULL, fadt->smi_cmd);
	enable_cmd = fadt->acpi_enable;
}

/* Comes back only if the machine stays on. */
void
acpi_poweroff(void)
{
	u16_t v[2] = { 0, 0 };
	int i;

	if (pm1_cnt[0] == 0)
		return;

	/* A machine started the BIOS way may have ACPI still switched off. */
	if (!(inw(pm1_cnt[0]) & SCI_EN) && smi_cmd != 0 && enable_cmd != 0) {
		outb(smi_cmd, enable_cmd);
		for (i = 0; i < 3000 && !(inw(pm1_cnt[0]) & SCI_EN); i++)
			busy_delay_ms(1);
	}

	__asm__ volatile("wbinvd");

	/* The kind of sleep first, then the order to go. */
	for (i = 0; i < 2; i++)
		if (pm1_cnt[i] != 0) {
			v[i] = (inw(pm1_cnt[i]) & ~(SLP_TYP(7) | SLP_EN)) |
			    SLP_TYP(slp_typ[i]);
			outw(pm1_cnt[i], v[i]);
		}
	for (i = 0; i < 2; i++)
		if (pm1_cnt[i] != 0)
			outw(pm1_cnt[i], v[i] | SLP_EN);
	busy_delay_ms(2000);
}
