/*
 * The global lock: a word in the FACS that the system and the firmware's own
 * code (SMM) take in turns.  Bit 1: taken; bit 0: somebody waits, and is to
 * be told.  ACPICA's default for a system that defines nothing is to believe
 * that it always has the lock.  ACPI specification, 5.2.10.1.
 */
#ifndef _ACGLOBAL_LOCK_H
#define _ACGLOBAL_LOCK_H

static __inline__ int
acpi_lock_take(volatile unsigned int *lock)
{
	unsigned int old, new;

	do {
		old = *lock;
		new = (old & ~3U) | 2 | ((old >> 1) & 1);
	} while (!__sync_bool_compare_and_swap(lock, old, new));
	return !(new & 1);
}

/* Whether somebody waits for it. */
static __inline__ int
acpi_lock_drop(volatile unsigned int *lock)
{
	unsigned int old;

	do {
		old = *lock;
	} while (!__sync_bool_compare_and_swap(lock, old, old & ~3U));
	return old & 1;
}

#define ACPI_ACQUIRE_GLOBAL_LOCK(facs, acq) \
	((acq) = acpi_lock_take(&(facs)->GlobalLock))
#define ACPI_RELEASE_GLOBAL_LOCK(facs, pending) \
	((pending) = acpi_lock_drop(&(facs)->GlobalLock))

#endif
