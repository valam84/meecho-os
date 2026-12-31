/*
 * ec.c and power.c against ACPICA and a machine made up here: the tables, the
 * registers of the events and an embedded controller with its slowness, its
 * forgotten bytes and its silences.  run.sh builds and runs it.
 */
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acpi.h"
#include "accommon.h"
#include "service.h"
#include "ec_aml.h"

static int checks, failed;
#define CHECK(c, ...) do { \
	checks++; \
	if (!(c)) { \
		failed++; \
		printf("%s:%d: %s: ", __FILE__, __LINE__, #c); \
		printf(__VA_ARGS__); \
		printf("\n"); \
	} \
} while (0)

/* ---- the machine ---- */

#define PM1_EVT	0x400
#define PM1_CNT	0x404
#define PM_TMR	0x408
#define GPE0	0x420		/* 4 bytes of status, 4 of enable */
#define SMI	0xb2
#define EC_GPE	0x16

static uint64_t us;		/* the time */
static UINT16 pm1_sts, pm1_en, pm1_cnt;
static UINT8 gpe_sts[4], gpe_en[4];

static struct {
	UINT8 ram[256];
	int want;		/* 0: a command; else bytes still to come */
	UINT8 cmd, arg[2];
	int nargs;
	int obf;
	UINT8 out, next;
	uint64_t taken_at, ready_at;
	int out_pending;
	unsigned lag;		/* us for each step */
	int dead;
	int lose;		/* so many commands go unanswered */
	UINT8 queue[8];
	int nqueue;
	int endless;		/* the queue does not empty */
	unsigned exchanges, broken;
} e;

static int locked_wrong;	/* a register touched without the lock */
static ACPI_TABLE_FACS facs __attribute__((aligned(64)));

static void
ec_event(void)
{
	if (e.nqueue > 0)
		gpe_sts[EC_GPE / 8] |= 1 << (EC_GPE % 8);
}

static void
ec_raise(UINT8 q)
{
	if (e.nqueue < 8)
		e.queue[e.nqueue++] = q;
	ec_event();
}

static UINT8
ec_status(void)
{
	UINT8 s = 0;

	if (e.dead)
		return 0x02;
	if (us < e.taken_at)
		s |= 0x02;
	if (e.out_pending && us >= e.ready_at && !e.obf) {
		e.out = e.next;
		e.out_pending = 0;
		e.obf = 1;
	}
	if (e.obf)
		s |= 0x01;
	if (e.nqueue > 0)
		s |= 0x20;
	return s;
}

static void
answer(UINT8 v)
{
	if (e.lose > 0) {
		e.lose--;
		return;
	}
	e.next = v;
	e.out_pending = 1;
	e.ready_at = us + 2 * e.lag;
}

static void
ec_write(int is_cmd, UINT8 v)
{
	int i;

	if (ec_status() & 0x02) {
		e.broken++;	/* written before the last was taken */
		return;
	}
	if (!(facs.GlobalLock & 2))
		locked_wrong++;
	e.taken_at = us + e.lag;
	if (is_cmd) {
		if (e.want)
			e.broken++;
		e.cmd = v;
		e.nargs = 0;
		e.want = v == 0x80 ? 1 : v == 0x81 ? 2 : 0;
		e.exchanges++;
		if (v == 0x84) {
			v = 0;
			if (e.nqueue > 0) {
				v = e.queue[0];
				if (!e.endless) {
					e.nqueue--;
					for (i = 0; i < e.nqueue; i++)
						e.queue[i] = e.queue[i + 1];
				}
			}
			answer(v);
		}
		return;
	}
	if (!e.want) {
		e.broken++;
		return;
	}
	e.arg[e.nargs++] = v;
	if (--e.want == 0) {
		if (e.cmd == 0x80)
			answer(e.ram[e.arg[0]]);
		else
			e.ram[e.arg[0]] = e.arg[1];
	}
}

uint8_t
port_in(uint16_t port)
{
	us++;
	if (port == 0x66)
		return ec_status();
	if (port == 0x62) {
		if (!e.obf)
			e.broken++;	/* read before it was there */
		e.obf = 0;
		return e.out;
	}
	if (port >= GPE0 && port < GPE0 + 4)
		return gpe_sts[port - GPE0];
	if (port >= GPE0 + 4 && port < GPE0 + 8)
		return gpe_en[port - GPE0 - 4];
	printf("read of port %#x\n", port);
	failed++;
	return 0xff;
}

void
port_out(uint16_t port, uint8_t v)
{
	us++;
	if (port == 0x66 || port == 0x62)
		ec_write(port == 0x66, v);
	else if (port >= GPE0 && port < GPE0 + 4) {
		gpe_sts[port - GPE0] &= ~v;
		ec_event();		/* a level: still there */
	} else if (port >= GPE0 + 4 && port < GPE0 + 8)
		gpe_en[port - GPE0 - 4] = v;
	else if (port == SMI)
		pm1_cnt |= 1;
	else {
		printf("write of port %#x\n", port);
		failed++;
	}
}

void delay_us(unsigned n) { us += n; }
uint64_t now_ms(void) { return us / 1000; }

static int amd = -1000;
int
amd_temperature(int *t)
{
	*t = amd;
	return amd == -1000 ? -1 : 0;
}

static char said[256];
static int told;
void
publish(const char *t)
{
	snprintf(said, sizeof(said), "%s", t);
	told++;
}

static char off[64];
static int offs;
void
power_off(const char *why)
{
	snprintf(off, sizeof(off), "%s", why);
	offs++;
}

/* Until when the programs stand. */
static uint64_t held_until;
static int holds;
static int down;
int
going_down(void)
{
	return down;
}

void
hold_programs(unsigned ms)
{
	held_until = ms == 0 ? 0 : us + (uint64_t)ms * 1000;
	holds++;
}
#define HELD (held_until > us)

void
say(const char *fmt, ...)
{
	va_list ap;

	if (getenv("V") == NULL)
		return;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

/* ---- ACPICA's system, as osminixxf.c has it ---- */

int acpi_verbose;
static ACPI_OSD_HANDLER sci;
static void *sci_ctx;
static struct { ACPI_OSD_EXEC_CALLBACK f; void *c; } work[256];
static int nwork;

void
sci_look(void)
{
	int i, on = (pm1_sts & pm1_en) != 0;

	for (i = 0; i < 4; i++)
		on |= (gpe_sts[i] & gpe_en[i]) != 0;
	if (on && sci != NULL)
		sci(sci_ctx);
}

void
work_run(void)
{
	int i, n;

	for (n = 0; n < 64 && nwork > 0; n++) {
		ACPI_OSD_EXEC_CALLBACK f = work[0].f;
		void *c = work[0].c;

		nwork--;
		for (i = 0; i < nwork; i++)
			work[i] = work[i + 1];
		f(c);
	}
}

/* What the main loop does with the machine's interrupts. */
static void
interrupts(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		sci_look();
		work_run();
	}
	power_news();
}

static struct {
	ACPI_TABLE_RSDP rsdp;
	struct { ACPI_TABLE_HEADER h; UINT64 e[2]; }
	    __attribute__((packed)) xsdt;
	ACPI_TABLE_FADT fadt;
	ACPI_TABLE_ECDT ecdt;
	char ecdt_id[16];
} t;

static void
sum(void *p, size_t n, UINT8 *at)
{
	UINT8 s = 0, *b = p;

	*at = 0;
	while (n-- > 0)
		s += *b++;
	*at = -s;
}

static void
head(ACPI_TABLE_HEADER *h, const char *sig, UINT32 len, int rev)
{
	memcpy(h->Signature, sig, 4);
	h->Length = len;
	h->Revision = rev;
	memcpy(h->OemId, "MEECHO", 6);
	memcpy(h->OemTableId, "ECTEST  ", 8);
	memcpy(h->AslCompilerId, "TEST", 4);
	sum(h, len, &h->Checksum);
}

static void
tables(int with_ecdt)
{
	ACPI_TABLE_FADT *f = &t.fadt;

	memset(&t, 0, sizeof(t));
	memcpy(facs.Signature, "FACS", 4);
	facs.Length = 64;
	facs.Version = 1;
	f->SciInterrupt = 9;
	f->SmiCommand = SMI;
	f->AcpiEnable = 0xa0;
	f->AcpiDisable = 0xa1;
	f->Pm1aEventBlock = PM1_EVT;
	f->Pm1aControlBlock = PM1_CNT;
	f->PmTimerBlock = PM_TMR;
	f->Gpe0Block = GPE0;
	f->Pm1EventLength = 4;
	f->Pm1ControlLength = 2;
	f->PmTimerLength = 4;
	f->Gpe0BlockLength = 8;
	f->XFacs = (UINT64)&facs;
	f->XDsdt = (UINT64)ec_aml;
	head(&f->Header, "FACP", sizeof(*f), 5);
	t.xsdt.e[0] = (UINT64)f;
	if (with_ecdt) {
		t.ecdt.Control.SpaceId = t.ecdt.Data.SpaceId = 1;
		t.ecdt.Control.BitWidth = t.ecdt.Data.BitWidth = 8;
		t.ecdt.Control.Address = 0x66;
		t.ecdt.Data.Address = 0x62;
		t.ecdt.Gpe = EC_GPE;
		strcpy((char *)t.ecdt.Id, "\\_SB.EC0");
		head(&t.ecdt.Header, "ECDT", sizeof(t.ecdt) + 8, 1);
		t.xsdt.e[1] = (UINT64)&t.ecdt;
	}
	head(&t.xsdt.h, "XSDT", sizeof(t.xsdt.h) + (with_ecdt ? 16 : 8), 1);
	memcpy(t.rsdp.Signature, "RSD PTR ", 8);
	t.rsdp.Revision = 2;
	t.rsdp.Length = 36;
	t.rsdp.XsdtPhysicalAddress = (UINT64)&t.xsdt;
	sum(&t.rsdp, 20, &t.rsdp.Checksum);
	sum(&t.rsdp, 36, &t.rsdp.ExtendedChecksum);
}

ACPI_STATUS AcpiOsInitialize(void) { return AE_OK; }
ACPI_STATUS AcpiOsTerminate(void) { return AE_OK; }
ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void) { return (UINT64)&t.rsdp; }
ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *i,
    ACPI_STRING *n) { *n = NULL; return AE_OK; }
ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *a, ACPI_TABLE_HEADER **n)
    { *n = NULL; return AE_OK; }
ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *a,
    ACPI_PHYSICAL_ADDRESS *n, UINT32 *l) { *n = 0; return AE_OK; }
void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS p, ACPI_SIZE n)
    { return (void *)p; }
void AcpiOsUnmapMemory(void *p, ACPI_SIZE n) { }
void *AcpiOsAllocate(ACPI_SIZE n) { return malloc(n); }
void AcpiOsFree(void *p) { free(p); }
ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *l) { *l = NULL; return AE_OK; }
void AcpiOsDeleteLock(ACPI_SPINLOCK l) { }
ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK l) { return 0; }
void AcpiOsReleaseLock(ACPI_SPINLOCK l, ACPI_CPU_FLAGS f) { }
ACPI_THREAD_ID AcpiOsGetThreadId(void) { return 1; }
UINT64 AcpiOsGetTimer(void) { return us * 10; }
void AcpiOsStall(UINT32 n) { us += n; }
void AcpiOsSleep(UINT64 ms) { us += ms * 1000; }
void AcpiOsWaitEventsComplete(void) { }
ACPI_STATUS AcpiOsSignal(UINT32 f, void *i) { return AE_OK; }

ACPI_STATUS
AcpiOsCreateSemaphore(UINT32 max, UINT32 n, ACPI_SEMAPHORE *out)
{
	*out = malloc(sizeof(int));
	*(int *)*out = n;
	return AE_OK;
}

ACPI_STATUS
AcpiOsDeleteSemaphore(ACPI_SEMAPHORE s)
{
	free(s);
	return AE_OK;
}

static uint64_t release_at;	/* the firmware lets go of the global lock */
ACPI_STATUS
AcpiOsWaitSemaphore(ACPI_SEMAPHORE s, UINT32 n, UINT16 ms)
{
	int *u = s, i;

	for (i = 0; *u < (int)n; i++) {
		if (i >= (ms == 0xffff ? 1000 : ms))
			return AE_TIME;
		us += 1000;
		if (release_at != 0 && us >= release_at) {
			release_at = 0;
			facs.GlobalLock &= ~2;
			if (facs.GlobalLock & 1)
				pm1_sts |= 0x20;
		}
		sci_look();
	}
	*u -= n;
	return AE_OK;
}

ACPI_STATUS
AcpiOsSignalSemaphore(ACPI_SEMAPHORE s, UINT32 n)
{
	*(int *)s += n;
	return AE_OK;
}

ACPI_STATUS
AcpiOsExecute(ACPI_EXECUTE_TYPE type, ACPI_OSD_EXEC_CALLBACK f, void *c)
{
	if (nwork == 256)
		return AE_NO_MEMORY;
	work[nwork].f = f;
	work[nwork++].c = c;
	return AE_OK;
}

UINT32
AcpiOsInstallInterruptHandler(UINT32 n, ACPI_OSD_HANDLER h, void *c)
{
	CHECK(n == 9, "%u", n);
	sci = h;
	sci_ctx = c;
	return AE_OK;
}

ACPI_STATUS
AcpiOsRemoveInterruptHandler(UINT32 n, ACPI_OSD_HANDLER h)
{
	sci = NULL;
	return AE_OK;
}

void ACPI_INTERNAL_VAR_XFACE
AcpiOsPrintf(const char *fmt, ...)
{
	va_list ap;

	if (getenv("V") == NULL)
		return;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

void
AcpiOsVprintf(const char *fmt, va_list ap)
{
	if (getenv("V") != NULL)
		vprintf(fmt, ap);
}

ACPI_STATUS
AcpiOsReadPort(ACPI_IO_ADDRESS a, UINT32 *v, UINT32 w)
{
	if (a == PM1_EVT) *v = pm1_sts;
	else if (a == PM1_EVT + 2) *v = pm1_en;
	else if (a == PM1_CNT) *v = pm1_cnt;
	else if (a == PM_TMR) *v = (UINT32)(us * 3) & 0xffffff;
	else *v = port_in(a);
	return AE_OK;
}

ACPI_STATUS
AcpiOsWritePort(ACPI_IO_ADDRESS a, UINT32 v, UINT32 w)
{
	if (a == PM1_EVT) pm1_sts &= ~v;
	else if (a == PM1_EVT + 2) pm1_en = v;
	else if (a == PM1_CNT) pm1_cnt = v;
	else port_out(a, v);
	return AE_OK;
}

ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS a, UINT64 *v, UINT32 w)
    { return AE_BAD_ADDRESS; }
ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS a, UINT64 v, UINT32 w)
    { return AE_BAD_ADDRESS; }
ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *i, UINT32 r, UINT64 *v,
    UINT32 w) { *v = ~0ULL; return AE_OK; }
ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *i, UINT32 r, UINT64 v,
    UINT32 w) { return AE_OK; }

/* ---- the test ---- */

static void put16(int at, unsigned v)
    { e.ram[at] = v; e.ram[at + 1] = v >> 8; }

static const char *
line(const char *key)
{
	static char v[4][32];
	static int n;
	char *p = said, *q = v[n++ % 4];
	size_t k = strlen(key);

	while (p != NULL && *p != '\0') {
		if (strncmp(p, key, k) == 0 && p[k] == ' ') {
			sscanf(p + k + 1, "%31s", q);
			return q;
		}
		if ((p = strchr(p, '\n')) != NULL)
			p++;
	}
	return "-";
}

#define IS(key, val) CHECK(strcmp(line(key), val) == 0, "%s: '%s'", key, \
	line(key))

/* So much time, a tick every two seconds. */
static void
pass(int ms)
{
	uint64_t end = us + (uint64_t)ms * 1000;

	while (us < end) {
		us += POWER_TICK_MS * 1000;
		sci_look();
		power_tick();
		work_run();
		power_news();
	}
}

int
main(int argc, char **argv)
{
	int ecdt = argc > 1 && strcmp(argv[1], "ecdt") == 0;
	unsigned n;
	uint64_t from;

	e.lag = 30;
	e.ram[0x10] = 0x06;		/* on battery, it is there, lid open */
	e.ram[0x11] = 1;
	put16(0x12, 1500);
	put16(0x14, 1000);
	put16(0x16, 10800);
	put16(0x18, 2800);
	put16(0x1a, 2000);
	e.ram[0x1c] = 47;
	tables(ecdt);

	CHECK(ACPI_SUCCESS(AcpiInitializeSubsystem()), "-");
	CHECK(ACPI_SUCCESS(AcpiInitializeTables(NULL, 16, FALSE)), "-");
	CHECK(ACPI_SUCCESS(AcpiLoadTables()), "-");
	CHECK(ACPI_SUCCESS(AcpiEnableSubsystem(0)), "-");
	ec_early();
	CHECK(ACPI_SUCCESS(AcpiInitializeObjects(0)), "-");
	ec_find();
	AcpiUpdateAllGpes();
	power_init(1);
	CHECK(pm1_cnt & 1, "ACPI is not on");

	IS("ac", "offline");
	IS("battery", "50");
	IS("state", "discharging");
	IS("minutes", "40");
	IS("temperature", "47");
	IS("lid", "open");
	CHECK(e.broken == 0, "%u", e.broken);
	CHECK(gpe_en[EC_GPE / 8] & 1 << EC_GPE % 8, "the event is off");

	/* Each fact by its event, at once. */
	e.ram[0x10] |= 1;
	e.ram[0x11] = 2;
	ec_raise(0x0a);
	interrupts();
	IS("ac", "online");
	IS("state", "charging");
	e.ram[0x10] &= ~4;
	ec_raise(0x0b);
	interrupts();
	IS("lid", "closed");

	/* Several at once; one with no method among them; one that writes. */
	e.ram[0x10] |= 4;
	put16(0x1a, 1250);
	ec_raise(0x77);
	ec_raise(0x0b);
	ec_raise(0x1f);
	ec_raise(0x0c);
	interrupts();
	IS("lid", "open");
	IS("battery", "80");
	CHECK(e.ram[0x1d] == 0x5a, "%#x", e.ram[0x1d]);
	CHECK(e.nqueue == 0, "%d", e.nqueue);
	CHECK(gpe_en[EC_GPE / 8] & 1 << EC_GPE % 8, "the event stayed off");

	/* An event that no interrupt has told of. */
	e.ram[0x10] &= ~4;
	e.queue[e.nqueue++] = 0x0b;
	pass(2000);
	IS("lid", "closed");
	CHECK(e.nqueue == 0, "%d", e.nqueue);

	/* No event at all: by looking. */
	e.ram[0x10] |= 4;
	e.ram[0x1c] = 61;
	put16(0x14, 625);
	pass(16000);
	IS("lid", "open");
	IS("temperature", "61");
	IS("battery", "50");

	/* A byte that nobody fetched, an answer that never came. */
	e.obf = 1;
	e.out = 0;
	pass(2000);
	IS("lid", "open");
	IS("temperature", "61");
	e.lose = 2;
	pass(2000);
	IS("lid", "open");
	pass(16000);
	IS("battery", "50");
	IS("temperature", "61");
	CHECK(e.lose == 0, "%d", e.lose);

	/* A slow one. */
	e.lag = 3000;
	put16(0x14, 1000);
	pass(16000);
	IS("battery", "80");
	e.lag = 30;

	/* The firmware has the global lock for a while. */
	n = facs.GlobalLock;
	CHECK((n & 2) == 0, "%#x", n);
	facs.GlobalLock = 2;
	release_at = us + 700000;
	put16(0x14, 500);
	pass(16000);
	IS("battery", "40");
	CHECK((facs.GlobalLock & 3) == 0, "%#x", facs.GlobalLock);

	/* It never lets go: nothing is known, and the service lives. */
	facs.GlobalLock = 2;
	pass(20000);
	IS("battery", "-");
	facs.GlobalLock = 0;
	pass(20000);
	IS("battery", "40");

	/* A controller that has always one event more. */
	e.endless = 1;
	ec_raise(0x0b);
	n = e.exchanges;
	power_tick();
	CHECK(e.exchanges - n < 80, "%u", e.exchanges - n);
	interrupts();
	e.endless = 0;
	e.nqueue = 0;
	interrupts();

	/* The battery is taken out; the controller's data for it are junk. */
	e.ram[0x10] &= ~2;
	put16(0x18, 0xffff);
	ec_raise(0x0a);
	interrupts();
	IS("battery", "-");
	IS("state", "-");
	IS("ac", "online");
	e.ram[0x10] |= 2;
	put16(0x18, 2800);
	put16(0x1a, 0);			/* never measured: the design's */
	put16(0x14, 1400);
	ec_raise(0x0c);
	interrupts();
	IS("battery", "50");

	/* Another one, and no news of it. */
	e.ram[0x10] &= ~2;
	pass(16000);
	e.ram[0x10] |= 2;
	put16(0x18, 5600);
	pass(16000);
	IS("battery", "25");
	put16(0x18, 2800);
	ec_raise(0x0c);
	interrupts();

	/* Silence for good: it does not cost the service its life or its
	 * time, and when the controller is back so are the facts. */
	e.dead = 1;
	pass(60000);
	IS("battery", "-");
	IS("lid", "-");
	from = us;
	for (n = 0; n < 20; n++) {
		us += POWER_TICK_MS * 1000;
		power_tick();
	}
	from = us - from - n * POWER_TICK_MS * 1000;
	CHECK(from < 4000000, "40 s of silence cost %lu us",
	    (unsigned long)from);
	e.dead = 0;
	e.want = 0;
	pass(30000);
	IS("battery", "50");
	IS("lid", "open");

	/* The warmest one counts; nonsense does not. */
	amd = 73;
	pass(10000);
	IS("temperature", "73");
	amd = 206;
	pass(10000);
	IS("temperature", "61");

	/*
	 * Sleep.  The lid has been moved often enough above; it is open now,
	 * and nobody may be left standing.
	 */
	CHECK(!HELD, "asleep with the lid open");
	e.ram[0x10] &= ~4;
	ec_raise(0x0b);
	interrupts();
	CHECK(HELD, "awake with the lid shut");
	for (n = 0; n < 60; n++) {
		us += POWER_TICK_MS * 1000 - 1000;
		CHECK(HELD, "the hold ran out after %u ticks", n);
		us += 1000;
		power_tick();
		work_run();
	}
	e.ram[0x10] |= 4;
	ec_raise(0x0b);
	interrupts();
	CHECK(!HELD, "asleep with the lid open");

	/* Not while it is being shut down, but if that is called off. */
	down = 1;
	e.ram[0x10] &= ~4;
	pass(6000);
	CHECK(!HELD, "the shutdown is held");
	down = 0;
	pass(4000);
	CHECK(HELD, "awake with the lid shut");
	e.ram[0x10] |= 4;
	pass(2000);
	CHECK(!HELD, "asleep with the lid open");

	/* The button wakes it, and does not switch it off; it then stays
	 * awake until the lid has been open. */
	e.ram[0x10] &= ~4;
	pass(2000);
	CHECK(HELD, "awake with the lid shut");
	ec_raise(0x20);
	interrupts();
	CHECK(!HELD && offs == 0, "%d", offs);
	pass(10000);
	CHECK(!HELD, "asleep again");
	e.ram[0x10] |= 4;
	pass(2000);

	/* A controller that dies meanwhile: rather awake. */
	e.ram[0x10] &= ~4;
	pass(2000);
	CHECK(HELD, "awake with the lid shut");
	e.dead = 1;
	pass(4000);
	CHECK(!HELD, "asleep with the lid unknown");
	e.dead = 0;
	e.want = 0;
	e.ram[0x10] |= 4;
	pass(30000);
	IS("lid", "open");
	n = holds;
	pass(10000);
	CHECK((int)n == holds, "it is held awake");

	/* It gets too hot in its sleep: at the second look. */
	e.ram[0x10] &= ~4;
	pass(2000);
	CHECK(HELD, "awake with the lid shut");
	CHECK(offs == 0, "%s", off);
	e.ram[0x1c] = 107;
	pass(10000);
	CHECK(offs <= 1, "%d", offs);
	pass(12000);
	CHECK(offs == 1 && strstr(off, "hot"), "%d %s", offs, off);
	CHECK(!HELD, "no program can shut it down");
	pass(30000);
	CHECK(offs == 1, "asked %d times", offs);

	CHECK(e.broken == 0, "the protocol was broken %u times", e.broken);
	CHECK(locked_wrong == 0, "%d without the lock", locked_wrong);
	CHECK(told < 60, "told %d times", told);

	printf("%s%s: %d checks, %d failed\n", failed ? "FAIL " : "ok   ",
	    ecdt ? "ecdt" : "namespace", checks, failed);
	return failed != 0;
}
