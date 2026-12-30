/* Physical memory layout */

#ifndef _AMD64_MEMORY_H
#define _AMD64_MEMORY_H

/* I/O ports: a separate address space, sixteen bits wide. */
#define IO_MEMORY_BEGIN             0x0000
#define IO_MEMORY_END               0xFFFF

/* The BIOS data area and the legacy window below 1 MiB. */
#define BIOS_MEM_BEGIN             0x00000
#define BIOS_MEM_END               0x004FF
#define BASE_MEM_BEGIN             0x00000
#define BASE_MEM_TOP               0x90000
#define BASE_MEM_END               0x9FFFF
#define UPPER_MEM_BEGIN            0xA0000
#define UPPER_MEM_END              0xFFFFF
#define UMA_VIDEO_RAM_BEGIN        0xA0000
#define UMA_VIDEO_RAM_END          0xBFFFF

/*
 * How much physical memory the kernel hands on.  The limit is VM's - the
 * bitmap of free pages in servers/vm/alloc.c covers 4 GiB - and it is the
 * same one aarch64 has; see <aarch64/memory.h> there.
 */
#define VM_MAX_PHYS_MEM 0x100000000UL

#endif /* _AMD64_MEMORY_H */
