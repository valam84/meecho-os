#ifndef _AMD64_BOOTARCHIVE_H
#define _AMD64_BOOTARCHIVE_H

/*
 * The boot archive: one blob with all the boot images, handed to the kernel
 * as the loader's single module.  The format is aarch64's, byte for byte, so
 * that mkbootarchive(8) serves both; why it is not cpio is told in that
 * architecture's copy of this header.
 */

#include <stdint.h>

/* The first four bytes of the blob read as "MBA1" - MINIX boot archive,
 * version 1 - in a hex dump, which is how a human identifies one. */
#define BOOT_ARCHIVE_MAGIC	0x3141424dU	/* 'M','B','A','1' LE */

#define BOOT_ARCHIVE_VERSION	1

/* Names are fixed width and NUL-padded; a name may fill the field. */
#define BOOT_ARCHIVE_NAMELEN	32

/* Images begin on a page boundary, and so does the first one. */
#define BOOT_ARCHIVE_ALIGN	4096

struct boot_archive_entry {
	uint64_t offset;	/* from the start of the archive */
	uint64_t size;		/* bytes of image */
	char name[BOOT_ARCHIVE_NAMELEN];
};

struct boot_archive_header {
	uint32_t magic;		/* BOOT_ARCHIVE_MAGIC */
	uint32_t version;	/* BOOT_ARCHIVE_VERSION */
	uint32_t count;		/* number of entries that follow */
	uint32_t reserved;	/* zero; keeps the entries 8-byte aligned */
	uint64_t total_size;	/* whole archive, header included */
	struct boot_archive_entry entry[];
};

#endif /* _AMD64_BOOTARCHIVE_H */
