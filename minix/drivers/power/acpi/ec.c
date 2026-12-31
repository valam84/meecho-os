/*
 * The embedded controller: the small processor of a laptop that charges the
 * battery, reads the thermometers and feels the lid.  The firmware's methods
 * reach its registers as an address space of their own, which the system has
 * to provide; and it reports by an event (a GPE) that something happened,
 * whereupon the system asks for a number and runs the method _Qxx of that
 * number.  ACPI specification, chapter 12.
 */
#include "acpi.h"
#include "accommon.h"

#include <string.h>

#include "service.h"

/* The status, read at the command port. */
#define EC_OBF		0x01		/* a byte to be read */
#define EC_IBF		0x02		/* the last byte is not taken yet */
#define EC_SCI_EVT	0x20		/* it has something to tell */

#define EC_READ		0x80
#define EC_WRITE	0x81
#define EC_QUERY	0x84

#define EC_WAIT_US	200000		/* the controller is slow, not dead */
#define EC_TRIES	3
#define EC_DEAD		5		/* failures in a row to give it up */
#define EC_RETRY_MS	10000

static struct {
	int found;
	int usable;			/* the ports are known */
	UINT16 data, cmd;
	UINT32 gpe;
	int have_gpe;
	int lock;			/* the firmware uses it as well */
	ACPI_HANDLE handle;
	int failures;
	uint64_t retry_at;
} ec;

static int
wait_status(UINT8 mask, UINT8 want)
{
	unsigned us, step;

	for (us = 0; us < EC_WAIT_US; us += step) {
		if ((port_in(ec.cmd) & mask) == want)
			return 0;
		/* Most answers come within tens of microseconds. */
		step = us < 1000 ? 10 : 200;
		delay_us(step);
	}
	return -1;
}

/* One exchange: a command, up to two bytes for it, a byte from it. */
static int
exchange(UINT8 cmd, const UINT8 *out, int nout, UINT8 *in)
{
	int i;

	if (wait_status(EC_IBF, 0) != 0)
		return -1;
	/* A byte that somebody's broken-off exchange has left. */
	if (port_in(ec.cmd) & EC_OBF)
		(void)port_in(ec.data);
	port_out(ec.cmd, cmd);
	for (i = 0; i < nout; i++) {
		if (wait_status(EC_IBF, 0) != 0)
			return -1;
		port_out(ec.data, out[i]);
	}
	if (in == NULL)
		return wait_status(EC_IBF, 0);
	if (wait_status(EC_OBF, EC_OBF) != 0)
		return -1;
	*in = port_in(ec.data);
	return 0;
}

static int
transact(UINT8 cmd, const UINT8 *out, int nout, UINT8 *in)
{
	UINT32 lock = 0;
	int try, r = -1;

	/*
	 * Each failure costs most of a second.  A controller that is silent
	 * for good would take the service's time with it, so it is asked
	 * again only now and then.
	 */
	if (ec.failures >= EC_DEAD) {
		if (now_ms() < ec.retry_at)
			return -1;
		ec.failures = EC_DEAD - 1;
	}
	/* Without the lock the exchange would run into the firmware's own. */
	if (!ec.lock || ACPI_SUCCESS(AcpiAcquireGlobalLock(1000, &lock))) {
		for (try = 0; try < EC_TRIES && r != 0; try++)
			r = exchange(cmd, out, nout, in);
		if (ec.lock)
			AcpiReleaseGlobalLock(lock);
	}
	if (r == 0)
		ec.failures = 0;
	else if (++ec.failures == EC_DEAD) {
		say("the embedded controller does not answer\n");
		ec.retry_at = now_ms() + EC_RETRY_MS;
	}
	return r;
}

/* The firmware's access to the registers: bytes, however wide the field. */
static ACPI_STATUS
ec_space(UINT32 function, ACPI_PHYSICAL_ADDRESS address, UINT32 width,
    UINT64 *value, void *context, void *region)
{
	unsigned i, n = width / 8;
	UINT8 b[2];

	(void)context;
	(void)region;
	if (n == 0 || n > 8 || address + n > 256)
		return AE_BAD_PARAMETER;
	if (function == ACPI_READ)
		*value = 0;
	for (i = 0; i < n; i++) {
		b[0] = (UINT8)(address + i);
		if (function == ACPI_READ) {
			if (transact(EC_READ, b, 1, &b[1]) != 0)
				return AE_TIME;
			*value |= (UINT64)b[1] << (8 * i);
		} else {
			b[1] = (UINT8)(*value >> (8 * i));
			if (transact(EC_WRITE, b, 2, NULL) != 0)
				return AE_TIME;
		}
	}
	return AE_OK;
}

void
ec_queries(void)
{
	char name[5];
	UINT8 q;
	int n;

	/* As many as the controller may have in store, and no more: one that
	 * never runs dry is not to keep the service for itself. */
	for (n = 0; n < 32 && ec.usable && ec.failures < EC_DEAD; n++) {
		if (!(port_in(ec.cmd) & EC_SCI_EVT))
			break;
		if (transact(EC_QUERY, NULL, 0, &q) != 0 || q == 0)
			break;
		if (ec.handle == NULL)
			continue;	/* the namespace is not there yet */
		name[0] = '_';
		name[1] = 'Q';
		name[2] = "0123456789ABCDEF"[q >> 4];
		name[3] = "0123456789ABCDEF"[q & 15];
		name[4] = '\0';
		/* There need not be a method for each. */
		AcpiEvaluateObject(ec.handle, name, NULL, NULL);
	}
}

static void ACPI_SYSTEM_XFACE
queries_later(void *context)
{
	(void)context;
	ec_queries();
	if (ec.have_gpe)
		AcpiFinishGpe(NULL, ec.gpe);
}

/* In the interrupt's handler: a method may be half way through its own
 * exchange with the controller, so the questions wait for the main loop. */
static UINT32
ec_gpe(ACPI_HANDLE device, UINT32 number, void *context)
{
	(void)device;
	(void)number;
	(void)context;
	if (ACPI_FAILURE(AcpiOsExecute(OSL_GPE_HANDLER, queries_later, NULL)))
		return ACPI_REENABLE_GPE;
	return ACPI_INTERRUPT_HANDLED;
}

static void
take_gpe(void)
{
	/* An edge's status is cleared before the handler runs, a level's
	 * after: the controller's event is asked for until it is quiet, so
	 * either will do. */
	if (ACPI_FAILURE(AcpiInstallGpeHandler(NULL, ec.gpe,
	    ACPI_GPE_EDGE_TRIGGERED, ec_gpe, NULL))) {
		say("no event %u for the embedded controller, polling\n",
		    ec.gpe);
		ec.have_gpe = 0;
		return;
	}
	ec.have_gpe = 1;
	AcpiEnableGpe(NULL, ec.gpe);
}

/*
 * The ECDT exists for machines whose methods want the controller before its
 * device can be looked up (their _INI does).
 */
void
ec_early(void)
{
	ACPI_TABLE_ECDT *t;

	if (ACPI_FAILURE(AcpiGetTable(ACPI_SIG_ECDT, 1,
	    (ACPI_TABLE_HEADER **)&t)))
		return;
	if (t->Control.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
	    t->Data.SpaceId != ACPI_ADR_SPACE_SYSTEM_IO ||
	    t->Control.Address == 0 || t->Data.Address == 0 ||
	    t->Control.Address > 0xffff || t->Data.Address > 0xffff)
		return;
	ec.cmd = (UINT16)t->Control.Address;
	ec.data = (UINT16)t->Data.Address;
	ec.gpe = t->Gpe;
	ec.usable = 1;
	if (ACPI_FAILURE(AcpiInstallAddressSpaceHandler(ACPI_ROOT_OBJECT,
	    ACPI_ADR_SPACE_EC, ec_space, NULL, NULL))) {
		ec.usable = 0;
		return;
	}
	ec.found = 1;
}

/* Its ports: the first is for data, the second for commands. */
static ACPI_STATUS
one_port(ACPI_RESOURCE *r, void *context)
{
	UINT16 *port = context;
	UINT16 p;

	if (r->Type == ACPI_RESOURCE_TYPE_IO)
		p = r->Data.Io.Minimum;
	else if (r->Type == ACPI_RESOURCE_TYPE_FIXED_IO)
		p = r->Data.FixedIo.Address;
	else
		return AE_OK;
	if (port[0] == 0)
		port[0] = p;
	else if (port[1] == 0)
		port[1] = p;
	return AE_OK;
}

static ACPI_STATUS
ec_device(ACPI_HANDLE h, UINT32 level, void *context, void **ret)
{
	ACPI_OBJECT obj;
	ACPI_BUFFER buf = { sizeof(obj), &obj };
	UINT16 port[2] = { 0, 0 };

	(void)level;
	(void)context;
	(void)ret;
	if (ec.handle != NULL)
		return AE_OK;
	if (!ec.found) {
		if (ACPI_FAILURE(AcpiWalkResources(h, "_CRS", one_port,
		    port)) || port[0] == 0 || port[1] == 0)
			return AE_OK;
		ec.data = port[0];
		ec.cmd = port[1];
		ec.usable = 1;
	}
	if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(h, "_GLK", NULL, &buf,
	    ACPI_TYPE_INTEGER)))
		ec.lock = obj.Integer.Value != 0;
	ec.handle = h;

	/* The installation runs the device's _REG: from now on the methods
	 * believe that the registers are there. */
	if (!ec.found && ACPI_FAILURE(AcpiInstallAddressSpaceHandler(h,
	    ACPI_ADR_SPACE_EC, ec_space, NULL, NULL))) {
		say("the embedded controller cannot be used\n");
		ec.usable = 0;
		return AE_OK;
	}
	ec.found = 1;

	buf.Length = sizeof(obj);
	buf.Pointer = &obj;
	if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(h, "_GPE", NULL, &buf,
	    ACPI_TYPE_INTEGER))) {
		ec.gpe = (UINT32)obj.Integer.Value;
		take_gpe();
	}
	say("embedded controller at %#x/%#x, event %d\n", ec.data, ec.cmd,
	    ec.have_gpe ? (int)ec.gpe : -1);
	return AE_OK;
}

void
ec_find(void)
{
	AcpiGetDevices("PNP0C09", ec_device, NULL, NULL);
}
