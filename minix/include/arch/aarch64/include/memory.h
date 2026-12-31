/* Physical memory layout */

#ifndef _AARCH64_MEMORY_H
#define _AARCH64_MEMORY_H

/*
 * The range the kernel is prepared to treat as RAM.
 *
 * On earm the one supported board fixes these. AArch64 boards put their
 * memory in different places - QEMU's virt machine at 0x4000_0000, the
 * BCM2711 at 0 - and the real map arrives in the device tree at boot. These
 * are therefore only the outer bounds: everything a Cortex-A72 can address,
 * which is 44 bits.
 */
#define PHYS_MEM_BEGIN 0x0UL
#define PHYS_MEM_END   0xfffffffffffUL

/*
 * How much of that the kernel is willing to hand on.
 *
 * VM's bitmap of free pages (servers/vm/alloc.c) is sized by this, and x86_64
 * hands on 64 GiB.  Here it stays at 4: every machine this port has met has
 * less, and the drivers of its SoCs give 32-bit addresses to their DMA engines
 * without asking whether the memory is within reach.  Raising it is a matter
 * of those drivers.
 */
#define VM_MAX_PHYS_MEM 0x100000000UL

#endif /* _AARCH64_MEMORY_H */
