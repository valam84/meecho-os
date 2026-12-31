/******************************************************************************
 *
 * Module Name: osminixxf - MINIX3 OSL interfaces
 *
 *****************************************************************************/

/*
 * Copyright (C) 2000 - 2014, Intel Corp.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions, and the following disclaimer,
 *    without modification.
 * 2. Redistributions in binary form must reproduce at minimum a disclaimer
 *    substantially similar to the "NO WARRANTY" disclaimer below
 *    ("Disclaimer") and any redistribution must be conditioned upon
 *    including a substantially similar Disclaimer requirement for further
 *    binary redistribution.
 * 3. Neither the names of the above-listed copyright holders nor the names
 *    of any contributors may be used to endorse or promote products derived
 *    from this software without specific prior written permission.
 *
 * Alternatively, this software may be distributed under the terms of the
 * GNU General Public License ("GPL") version 2 as published by the Free
 * Software Foundation.
 *
 * NO WARRANTY
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTIBILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDERS OR CONTRIBUTORS BE LIABLE FOR SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
 * STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGES.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/mman.h>

#include "acpi.h"
#include "accommon.h"
#include "amlcode.h"
#include "acparser.h"
#include "acdebug.h"

#include <minix/driver.h>
#ifdef __i386__
#include <machine/pci_intel.h>
#endif
#include <minix/minlib.h>
#include "service.h"

extern struct machine machine;

#ifdef __i386__

static u32_t pci_inb(u16_t port) {
	u32_t value;
	int s;
	if ((s=sys_inb(port, &value)) !=OK)
		printf("ACPI: warning, sys_inb failed: %d\n", s);
	return value;
}

static u32_t pci_inw(u16_t port) {
	u32_t value;
	int s;
	if ((s=sys_inw(port, &value)) !=OK)
		printf("ACPI: warning, sys_inw failed: %d\n", s);
	return value;
}

static u32_t pci_inl(u16_t port) {
	u32_t value;
	int s;
	if ((s=sys_inl(port, &value)) !=OK)
		printf("ACPI: warning, sys_inl failed: %d\n", s);
	return value;
}

static void pci_outb(u16_t port, u8_t value) {
	int s;
	if ((s=sys_outb(port, value)) !=OK)
		printf("ACPI: warning, sys_outb failed: %d\n", s);
}

static void pci_outw(u16_t port, u16_t value) {
	int s;
	if ((s=sys_outw(port, value)) !=OK)
		printf("ACPI: warning, sys_outw failed: %d\n", s);
}

static void pci_outl(u16_t port, u32_t value) {
	int s;
	if ((s=sys_outl(port, value)) !=OK)
		printf("ACPI: warning, sys_outl failed: %d\n", s);
}

#endif /* __i386__ */

/******************************************************************************
 *
 * FUNCTION:    AcpiOsInitialize, AcpiOsTerminate
 *
 * PARAMETERS:  None
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Init and terminate.  Nothing to do.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsInitialize (void)
{
	return AE_OK;
}


ACPI_STATUS
AcpiOsTerminate (void)
{
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsPredefinedOverride
 *
 * PARAMETERS:  InitVal     - Initial value of the predefined object
 *              NewVal      - The new value for the object
 *
 * RETURN:      Status, pointer to value.  Null pointer returned if not
 *              overriding.
 *
 * DESCRIPTION: Allow the OS to override predefined names
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsPredefinedOverride (
    const ACPI_PREDEFINED_NAMES *InitVal,
    ACPI_STRING                 *NewVal)
{
	*NewVal = NULL;
	return (AE_OK);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsTableOverride
 *
 * PARAMETERS:  ExistingTable   - Header of current table (probably firmware)
 *              NewTable        - Where an entire new table is returned.
 *
 * RETURN:      Status, pointer to new table.  Null pointer returned if no
 *              table is available to override
 *
 * DESCRIPTION: Return a different version of a table if one is available
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsTableOverride (
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_TABLE_HEADER       **NewTable)
{
	*NewTable = NULL;
	return (AE_OK);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsReadable
 *
 * PARAMETERS:  Pointer             - Area to be verified
 *              Length              - Size of area
 *
 * RETURN:      TRUE if readable for entire length
 *
 * DESCRIPTION: Verify that a pointer is valid for reading
 *
 *****************************************************************************/

BOOLEAN
AcpiOsReadable (
    void                    *Pointer,
    ACPI_SIZE               Length)
{
	panic("NOTIMPLEMENTED %s\n", __func__);

	return (TRUE);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsWritable
 *
 * PARAMETERS:  Pointer             - Area to be verified
 *              Length              - Size of area
 *
 * RETURN:      TRUE if writable for entire length
 *
 * DESCRIPTION: Verify that a pointer is valid for writing
 *
 *****************************************************************************/

BOOLEAN
AcpiOsWritable (
    void                    *Pointer,
    ACPI_SIZE               Length)
{
	panic("NOTIMPLEMENTED %s\n", __func__);

	return (TRUE);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsPhysicalTableOverride
 *
 * PARAMETERS:  ExistingTable       - Header of current table (probably firmware)
 *              NewAddress          - Where new table address is returned
 *                                    (Physical address)
 *              NewTableLength      - Where new table length is returned
 *
 * RETURN:      Status, address/length of new table. Null pointer returned
 *              if no table is available to override.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsPhysicalTableOverride (
    ACPI_TABLE_HEADER       *ExistingTable,
    ACPI_PHYSICAL_ADDRESS   *NewAddress,
    UINT32                  *NewTableLength)
{
	*NewAddress = 0;
	return (AE_OK);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsRedirectOutput
 *
 * PARAMETERS:  Destination         - An open file handle/pointer
 *
 * RETURN:      None
 *
 * DESCRIPTION: Causes redirect of AcpiOsPrintf and AcpiOsVprintf
 *
 *****************************************************************************/

void
AcpiOsRedirectOutput (
    void                    *Destination)
{
	panic("NOTIMPLEMENTED %s\n", __func__);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsPrintf
 *
 * PARAMETERS:  fmt, ...            Standard printf format
 *
 * RETURN:      None
 *
 * DESCRIPTION: Formatted output
 *
 *****************************************************************************/

void ACPI_INTERNAL_VAR_XFACE
AcpiOsPrintf (
    const char              *Fmt,
    ...)
{
	va_list                 Args;


	va_start (Args, Fmt);

	/* The firmware's mistakes are many and nobody's business here: they
	 * are told only to who asks (acpi_verbose=1). */
	if (acpi_verbose)
		vprintf(Fmt, Args);

	va_end (Args);
	return;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsVprintf
 *
 * PARAMETERS:  fmt                 Standard printf format
 *              args                Argument list
 *
 * RETURN:      None
 *
 * DESCRIPTION: Formatted output with argument list pointer
 *
 *****************************************************************************/

void
AcpiOsVprintf (
    const char              *Fmt,
    va_list                 Args)
{

	if (acpi_verbose)
		vprintf (Fmt, Args);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsGetLine
 *
 * PARAMETERS:  Buffer              - Where to return the command line
 *              BufferLength        - Maximum length of Buffer
 *              BytesRead           - Where the actual byte count is returned
 *
 * RETURN:      Status and actual bytes read
 *
 * DESCRIPTION: Get the next input line from the terminal. NOTE: For the
 *              AcpiExec utility, we use the acgetline module instead to
 *              provide line-editing and history support.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsGetLine (
    char                    *Buffer,
    UINT32                  BufferLength,
    UINT32                  *BytesRead)
{
	panic("NOTIMPLEMENTED %s\n", __func__);
	return 0;
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsMapMemory
 *
 * PARAMETERS:  where               Physical address of memory to be mapped
 *              length              How much memory to map
 *
 * RETURN:      Pointer to mapped memory.  Null on error.
 *
 * DESCRIPTION: Map physical memory into caller's address space
 *
 *****************************************************************************/

void *
AcpiOsMapMemory (
    ACPI_PHYSICAL_ADDRESS   where,  /* not page aligned */
    ACPI_SIZE               length) /* in bytes, not page-aligned */
{
	void *p = vm_map_phys(SELF, (void *)(vir_bytes) where, length);

	/* ACPICA knows a failure by NULL. */
	return p == MAP_FAILED ? NULL : p;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsUnmapMemory
 *
 * PARAMETERS:  where               Logical address of memory to be unmapped
 *              length              How much memory to unmap
 *
 * RETURN:      None.
 *
 * DESCRIPTION: Delete a previously created mapping.  Where and Length must
 *              correspond to a previous mapping exactly.
 *
 *****************************************************************************/

void
AcpiOsUnmapMemory (
    void                    *where,
    ACPI_SIZE               length)
{
	/* The region goes as a whole, and is known by its first page. */
	vm_unmap_phys(SELF, (void *)((vir_bytes)where & ~(vir_bytes)0xfff),
	    length);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsAllocate
 *
 * PARAMETERS:  Size                Amount to allocate, in bytes
 *
 * RETURN:      Pointer to the new allocation.  Null on error.
 *
 * DESCRIPTION: Allocate memory.  Algorithm is dependent on the OS.
 *
 *****************************************************************************/

void *
AcpiOsAllocate (
    ACPI_SIZE               size)
{
	void                    *Mem;


	Mem = (void *) malloc ((size_t) size);
	if (Mem == NULL)
		printf("AcpiOsAllocate out of memory\n");

	return Mem;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsFree
 *
 * PARAMETERS:  mem                 Pointer to previously allocated memory
 *
 * RETURN:      None.
 *
 * DESCRIPTION: Free memory allocated via AcpiOsAllocate
 *
 *****************************************************************************/

void
AcpiOsFree (
    void                    *mem)
{
	free(mem);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsCreateSemaphore
 *
 * PARAMETERS:  InitialUnits        - Units to be assigned to the new semaphore
 *              OutHandle           - Where a handle will be returned
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Create an OS semaphore
 *
 *****************************************************************************/

/*
 * This process is alone with ACPICA: there is no one to wake it out of a wait
 * but the firmware, by an interrupt (the global lock's release).  So a wait
 * for units that are not there looks at the interrupt itself until its time
 * is over; a wait without an end gets one, or a firmware that never answers
 * would take the service with it.
 */
#define FOREVER_MS	1000

struct sem {
	UINT32 units;
	UINT32 max;
};

ACPI_STATUS
AcpiOsCreateSemaphore (
    UINT32              MaxUnits,
    UINT32              InitialUnits,
    ACPI_HANDLE         *OutHandle)
{
	struct sem *s;

	if (OutHandle == NULL)
		return AE_BAD_PARAMETER;
	if ((s = malloc(sizeof(*s))) == NULL)
		return AE_NO_MEMORY;
	s->units = InitialUnits;
	s->max = MaxUnits;
	*OutHandle = s;
	return AE_OK;
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsDeleteSemaphore
 *
 * PARAMETERS:  Handle              - Handle returned by AcpiOsCreateSemaphore
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Delete an OS semaphore
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsDeleteSemaphore (
    ACPI_HANDLE         Handle)
{
	free(Handle);
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsWaitSemaphore
 *
 * PARAMETERS:  Handle              - Handle returned by AcpiOsCreateSemaphore
 *              Units               - How many units to wait for
 *              Timeout             - How long to wait
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Wait for units
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsWaitSemaphore (
    ACPI_HANDLE         Handle,
    UINT32              Units,
    UINT16              Timeout)
{
	struct sem *s = Handle;
	UINT32 ms, limit;

	if (s == NULL)
		return AE_BAD_PARAMETER;
	limit = Timeout == ACPI_WAIT_FOREVER ? FOREVER_MS : Timeout;
	for (ms = 0; s->units < Units; ms++) {
		if (ms >= limit)
			return AE_TIME;
		sci_look();
		micro_delay(1000);
	}
	s->units -= Units;
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsSignalSemaphore
 *
 * PARAMETERS:  Handle              - Handle returned by AcpiOsCreateSemaphore
 *              Units               - Number of units to send
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Send units
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsSignalSemaphore (
    ACPI_HANDLE         Handle,
    UINT32              Units)
{
	struct sem *s = Handle;

	if (s == NULL)
		return AE_BAD_PARAMETER;
	if (s->max - s->units < Units)
		return AE_LIMIT;
	s->units += Units;
	return AE_OK;
}


ACPI_STATUS
AcpiOsCreateLock (
    ACPI_SPINLOCK           *OutHandle)
{
	*OutHandle = NULL;
	return AE_OK;
}

void
AcpiOsDeleteLock (
    ACPI_SPINLOCK           Handle)
{
}


ACPI_CPU_FLAGS
AcpiOsAcquireLock (
    ACPI_HANDLE             Handle)
{
	return (0);
}


void
AcpiOsReleaseLock (
    ACPI_SPINLOCK           Handle,
    ACPI_CPU_FLAGS          Flags)
{
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsInstallInterruptHandler
 *
 * PARAMETERS:  InterruptNumber     Level handler should respond to.
 *              Isr                 Address of the ACPI interrupt handler
 *              ExceptPtr           Where status is returned
 *
 * RETURN:      Handle to the newly installed handler.
 *
 * DESCRIPTION: Install an interrupt handler.  Used to install the ACPI
 *              OS-independent handler.
 *
 *****************************************************************************/

/*
 * The SCI.  It is a level: the line stays asserted until the handler has
 * cleared the cause, so the kernel leaves it masked (no IRQ_REENABLE) and
 * sci_interrupt() opens it again once the handler has run.
 */
#define SCI_HOOK_ID	7

static ACPI_OSD_HANDLER sci_handler;
static void *sci_context;
static int sci_hook;

UINT32
AcpiOsInstallInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine,
    void                    *Context)
{
#ifdef __i386__
	printf("ACPI: no support for power interrupt yet\n");
#else
	int r, irq;

	if (sci_handler != NULL)
		return AE_ALREADY_EXISTS;
	sci_handler = ServiceRoutine;
	sci_context = Context;
	/* Without the line the events are found by looking (sci_look()). */
	sci_hook = SCI_HOOK_ID;
	irq = InterruptNumber;
	if ((r = sys_privctl(SELF, SYS_PRIV_ADD_IRQ, &irq)) != OK ||
	    (r = sys_irqsetpolicy(InterruptNumber, 0, &sci_hook)) != OK ||
	    (r = sys_irqenable(&sci_hook)) != OK) {
		printf("acpi: no interrupt %u (%d), polling\n",
		    InterruptNumber, r);
		sci_hook = -1;
	}
#endif
	return AE_OK;
}

/* Whether an interrupt of the notification's set was the SCI's; served. */
int
sci_interrupt(u64_t interrupts)
{
	if (sci_handler == NULL || sci_hook == -1 ||
	    !(interrupts & (1ULL << SCI_HOOK_ID)))
		return 0;
	sci_look();
	sys_irqenable(&sci_hook);
	return 1;
}

void
sci_look(void)
{
	if (sci_handler != NULL)
		sci_handler(sci_context);
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsRemoveInterruptHandler
 *
 * PARAMETERS:  Handle              Returned when handler was installed
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Uninstalls an interrupt handler.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsRemoveInterruptHandler (
    UINT32                  InterruptNumber,
    ACPI_OSD_HANDLER        ServiceRoutine)
{
#ifndef __i386__
	if (sci_handler != NULL && sci_hook != -1)
		sys_irqrmpolicy(&sci_hook);
#endif
	sci_handler = NULL;
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsExecute
 *
 * PARAMETERS:  Type            - Type of execution
 *              Function        - Address of the function to execute
 *              Context         - Passed as a parameter to the function
 *
 * RETURN:      Status.
 *
 * DESCRIPTION: Execute a new thread
 *
 *****************************************************************************/

/*
 * What the interrupt handler puts off - a GPE's method, a notification - is
 * done by the main loop, in the order it came: methods do not run inside
 * each other here.
 */
struct work {
	struct work *next;
	ACPI_OSD_EXEC_CALLBACK func;
	void *context;
};

static struct work *work_first, **work_last = &work_first;

ACPI_STATUS
AcpiOsExecute (
    ACPI_EXECUTE_TYPE       Type,
    ACPI_OSD_EXEC_CALLBACK  Function,
    void                    *Context)
{
	struct work *w;

	if ((w = malloc(sizeof(*w))) == NULL)
		return AE_NO_MEMORY;
	w->next = NULL;
	w->func = Function;
	w->context = Context;
	*work_last = w;
	work_last = &w->next;
	return AE_OK;
}

/* A bound: a device that raises its event anew each time it is served must
 * not keep the service from its messages. */
void
work_run(void)
{
	struct work *w;
	int n;

	for (n = 0; n < 64 && (w = work_first) != NULL; n++) {
		if ((work_first = w->next) == NULL)
			work_last = &work_first;
		w->func(w->context);
		free(w);
	}
}

int
work_left(void)
{
	return work_first != NULL;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsBreakpoint
 *
 * PARAMETERS:  Msg                 Message to print
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Print a message and break to the debugger.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsBreakpoint (
    char                    *Msg)
{
	panic("NOTIMPLEMENTED %s\n", __func__);
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsStall
 *
 * PARAMETERS:  microseconds        To sleep
 *
 * RETURN:      Blocks until sleep is completed.
 *
 * DESCRIPTION: Sleep at microsecond granularity
 *
 *****************************************************************************/

void
AcpiOsStall (
    UINT32                  microseconds)
{
	if (microseconds > 0)
		micro_delay(microseconds);
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsSleep
 *
 * PARAMETERS:  milliseconds        To sleep
 *
 * RETURN:      Blocks until sleep is completed.
 *
 * DESCRIPTION: Sleep at millisecond granularity
 *
 *****************************************************************************/

void
AcpiOsSleep (
    ACPI_INTEGER            milliseconds)
{
	clock_t ticks;

	/* A firmware that wants to rest for a minute gets five seconds. */
	if (milliseconds > 5000)
		milliseconds = 5000;
	ticks = (clock_t)(milliseconds * sys_hz() / 1000);
	if (ticks < 1)
		micro_delay((u32_t)milliseconds * 1000);
	else
		tickdelay(ticks + 1);
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsGetTimer
 *
 * PARAMETERS:  None
 *
 * RETURN:      Current time in 100 nanosecond units
 *
 * DESCRIPTION: Get the current system time
 *
 *****************************************************************************/

UINT64
AcpiOsGetTimer (void)
{
#ifdef __i386__
	struct timeval	time;

	gettimeofday (&time, NULL);
	return (((UINT64) time.tv_sec * 10000000) +
		((UINT64) time.tv_usec * 10));
#else
	u64_t tsc = 0;

	/* The clock on the wall may be set back in the middle of a wait. */
	read_tsc_64(&tsc);
	return tsc / (tsc_get_khz() / 1000 + 1) * 10;
#endif
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsValidateInterface
 *
 * PARAMETERS:  Interface           - Requested interface to be validated
 *
 * RETURN:      AE_OK if interface is supported, AE_SUPPORT otherwise
 *
 * DESCRIPTION: Match an interface string to the interfaces supported by the
 *              host. Strings originate from an AML call to the _OSI method.
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsValidateInterface (
    char                    *Interface)
{
	return (AE_SUPPORT);
}


/* TEMPORARY STUB FUNCTION */
void
AcpiOsDerivePciId(
    ACPI_HANDLE             rhandle,
    ACPI_HANDLE             chandle,
    ACPI_PCI_ID             **PciId)
{
	/* we do nothing here, we keep the PciId unchanged */
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsReadPort
 *
 * PARAMETERS:  Address             Address of I/O port/register to read
 *              Value               Where value is placed
 *              Width               Number of bits
 *
 * RETURN:      Value read from port
 *
 * DESCRIPTION: Read data from an I/O port or register
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsReadPort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  *Value,
    UINT32                  Width)
{
	*Value = 0;
	switch (Width) {
		case 8:
			sys_inb(Address, Value);
			break;
		case 16:
			sys_inw(Address, Value);
			break;
		case 32:
			sys_inl(Address, Value);
			break;
		default:
			return AE_BAD_PARAMETER;
	}
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsWritePort
 *
 * PARAMETERS:  Address             Address of I/O port/register to write
 *              Value               Value to write
 *              Width               Number of bits
 *
 * RETURN:      None
 *
 * DESCRIPTION: Write data to an I/O port or register
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsWritePort (
    ACPI_IO_ADDRESS         Address,
    UINT32                  Value,
    UINT32                  Width)
{
	switch (Width) {
		case 8:
			sys_outb(Address, Value);
			break;
		case 16:
			sys_outw(Address, Value);
			break;
		case 32:
			sys_outl(Address, Value);
			break;
		default:
			return AE_BAD_PARAMETER;
	}
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsReadMemory
 *
 * PARAMETERS:  Address             Physical Memory Address to read
 *              Value               Where value is placed
 *              Width               Number of bits
 *
 * RETURN:      Value read from physical memory address
 *
 * DESCRIPTION: Read data from a physical memory address
 *
 *****************************************************************************/

/* Registers that the FADT puts in memory.  Operation regions do not come
 * here: ACPICA maps those itself. */
static volatile void *
reg_map(ACPI_PHYSICAL_ADDRESS pa, UINT32 width)
{
	static ACPI_PHYSICAL_ADDRESS page = 1;
	static char *va;
	ACPI_PHYSICAL_ADDRESS want = pa & ~(ACPI_PHYSICAL_ADDRESS)0xfff;

	if ((pa & 0xfff) + width / 8 > 0x1000)
		return NULL;
	if (want != page) {
		if (va != NULL)
			AcpiOsUnmapMemory(va, 0x1000);
		va = AcpiOsMapMemory(want, 0x1000);
		page = va != NULL ? want : 1;
	}
	return va == NULL ? NULL : va + (pa & 0xfff);
}

ACPI_STATUS
AcpiOsReadMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  *Value,
    UINT32                  Width)
{
	volatile void *p = reg_map(Address, Width);

	*Value = 0;
	if (p == NULL)
		return AE_BAD_ADDRESS;
	switch (Width) {
	case 8:		*Value = *(volatile u8_t *)p; break;
	case 16:	*Value = *(volatile u16_t *)p; break;
	case 32:	*Value = *(volatile u32_t *)p; break;
	case 64:	*Value = *(volatile u64_t *)p; break;
	default:	return AE_BAD_PARAMETER;
	}
	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsWriteMemory
 *
 * PARAMETERS:  Address             Physical Memory Address to write
 *              Value               Value to write
 *              Width               Number of bits
 *
 * RETURN:      None
 *
 * DESCRIPTION: Write data to a physical memory address
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsWriteMemory (
    ACPI_PHYSICAL_ADDRESS   Address,
    UINT64                  Value,
    UINT32                  Width)
{
	volatile void *p = reg_map(Address, Width);

	if (p == NULL)
		return AE_BAD_ADDRESS;
	switch (Width) {
	case 8:		*(volatile u8_t *)p = (u8_t)Value; break;
	case 16:	*(volatile u16_t *)p = (u16_t)Value; break;
	case 32:	*(volatile u32_t *)p = (u32_t)Value; break;
	case 64:	*(volatile u64_t *)p = Value; break;
	default:	return AE_BAD_PARAMETER;
	}
	return AE_OK;
}


ACPI_THREAD_ID
AcpiOsGetThreadId(void)
{
    return (ACPI_THREAD_ID) 1;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsSignal
 *
 * PARAMETERS:  Function            ACPI CA signal function code
 *              Info                Pointer to function-dependent structure
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Miscellaneous functions
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsSignal (
    UINT32                  Function,
    void                    *Info)
{
	/* AML's own Fatal and Breakpoint: the firmware's trouble, not a
	 * reason to die. */
	printf("acpi: the firmware says %s\n",
	    Function == ACPI_SIGNAL_FATAL ? "Fatal" : "Breakpoint");
	return (AE_OK);
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsGetRootPointer
 *
 * PARAMETERS:  None
 *
 * RETURN:      RSDP physical address
 *
 * DESCRIPTION: Gets the root pointer (RSDP)
 *
 *****************************************************************************/

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer (
    void)
{
	return machine.acpi_rsdp;
}

/******************************************************************************
 *
 * FUNCTION:    AcpiOsReadPciConfiguration
 *
 * PARAMETERS:  PciId               Seg/Bus/Dev
 *              Register            Device Register
 *              Value               Buffer where value is placed
 *              Width               Number of bits
 *
 * RETURN:      Status
 *
 * DESCRIPTION: Read data from PCI configuration space
 *
 *****************************************************************************/

#ifdef __i386__
ACPI_STATUS
AcpiOsReadPciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Register,
    UINT64                  *Value,
    UINT32                  Width)
{
	int err;

	switch (Width) {
		case 8:
			*(u8_t *)Value = PCII_RREG8_(PciId->Bus, PciId->Device,
					PciId->Function, Register);
			break;
		case 16:
			*(u16_t *)Value = PCII_RREG16_(PciId->Bus, PciId->Device,
					PciId->Function, Register);
			break;
		case 32:
			*(u32_t *)Value = PCII_RREG32_(PciId->Bus, PciId->Device,
					PciId->Function, Register);
			break;
		default:
			panic("NOT IMPLEMENTED\n");
	}

	if (OK != (err = sys_outl(PCII_CONFADD, PCII_UNSEL)))
		printf("ACPI: warning, sys_outl failed: %d\n", err);

	return AE_OK;
}


/******************************************************************************
 *
 * FUNCTION:    AcpiOsWritePciConfiguration
 *
 * PARAMETERS:  PciId               Seg/Bus/Dev
 *              Register            Device Register
 *              Value               Value to be written
 *              Width               Number of bits
 *
 * RETURN:      Status.
 *
 * DESCRIPTION: Write data to PCI configuration space
 *
 *****************************************************************************/

ACPI_STATUS
AcpiOsWritePciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Register,
    ACPI_INTEGER            Value,
    UINT32                  Width)
{
	int err;

	switch (Width) {
		case 8:
			PCII_WREG8_(PciId->Bus, PciId->Device,
					PciId->Function, Register, Value);
			break;
		case 16:
			PCII_WREG16_(PciId->Bus, PciId->Device,
					PciId->Function, Register, Value);
			break;
		case 32:
			PCII_WREG32_(PciId->Bus, PciId->Device,
					PciId->Function, Register, Value);
			break;
		default:
			panic("NOT IMPLEMENTED\n");
	}

	if (OK != (err = sys_outl(PCII_CONFADD, PCII_UNSEL)))
		printf("ACPI: warning, sys_outl failed: %d\n", err);

	return AE_OK;
}


#else /* !__i386__ */

/*
 * By way of the PCI server: a configuration access is two port operations
 * (address, then data), and with two processes doing them side by side each
 * may get the other's register.
 */
static int
pci_dev(const ACPI_PCI_ID *id, int *devind)
{
	static int ready;

	if (!ready) {
		pci_init();
		ready = 1;
	}
	return id->Segment == 0 && pci_find_dev(id->Bus, id->Device,
	    id->Function, devind) == 1;
}

ACPI_STATUS
AcpiOsReadPciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Register,
    UINT64                  *Value,
    UINT32                  Width)
{
	int devind;

	/* As the bus answers for a device that is not there. */
	*Value = Width == 64 ? ~0ULL : (1ULL << Width) - 1;
	if (Register > 0xff || !pci_dev(PciId, &devind))
		return AE_OK;
	switch (Width) {
	case 8:		*Value = pci_attr_r8(devind, Register); break;
	case 16:	*Value = pci_attr_r16(devind, Register); break;
	case 32:	*Value = pci_attr_r32(devind, Register); break;
	default:	return AE_BAD_PARAMETER;
	}
	return AE_OK;
}

ACPI_STATUS
AcpiOsWritePciConfiguration (
    ACPI_PCI_ID             *PciId,
    UINT32                  Register,
    ACPI_INTEGER            Value,
    UINT32                  Width)
{
	int devind;

	if (Register > 0xff || !pci_dev(PciId, &devind))
		return AE_OK;
	switch (Width) {
	case 8:		pci_attr_w8(devind, Register, (u8_t)Value); break;
	case 16:	pci_attr_w16(devind, Register, (u16_t)Value); break;
	case 32:	pci_attr_w32(devind, Register, (u32_t)Value); break;
	default:	return AE_BAD_PARAMETER;
	}
	return AE_OK;
}
#endif /* !__i386__ */

/******************************************************************************
 *
 * FUNCTION:    AcpiOsWaitEventsComplete
 *
 * PARAMETERS:  None
 *
 * RETURN:      None
 *
 * DESCRIPTION: Wait for all asynchronous events to complete. This
 *              implementation does nothing.
 *
 *****************************************************************************/

void
AcpiOsWaitEventsComplete (
    void)
{
    return;
}
