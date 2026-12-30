#ifndef _AMD64_MULTIBOOT_H
#define _AMD64_MULTIBOOT_H

/*
 * What the boot loader hands over, and what the kernel makes of it.
 *
 * Two loader protocols are understood: Multiboot 1, which is what QEMU's
 * -kernel speaks, and Multiboot 2, which a UEFI machine needs, because only
 * its information block carries the ACPI root pointer and a framebuffer with
 * a 64-bit address.  Both enter the kernel in 32-bit protected mode with the
 * magic in eax and the information block's physical address in ebx.
 *
 * The mb1_ and mb2_ structures are the loaders' and have the loaders' layout.
 * multiboot_module_t and multiboot_memory_map_t are the kernel's own - struct
 * kinfo is made of them, on every architecture - and have 64-bit addresses.
 */

#define MB1_HEADER_MAGIC	0x1BADB002
#define MB1_BOOTLOADER_MAGIC	0x2BADB002
#define MB1_HEADER_PAGE_ALIGN	0x00000001
#define MB1_HEADER_MEMORY_INFO	0x00000002
#define MB1_HEADER_ADDRESSES	0x00010000

#define MB1_INFO_CMDLINE	0x00000004
#define MB1_INFO_MODS		0x00000008
#define MB1_INFO_MMAP		0x00000040

#define MB2_HEADER_MAGIC	0xE85250D6
#define MB2_BOOTLOADER_MAGIC	0x36D76289

#define MB2_TAG_END		0
#define MB2_TAG_CMDLINE		1
#define MB2_TAG_MODULE		3
#define MB2_TAG_MMAP		6
#define MB2_TAG_FRAMEBUFFER	8
#define MB2_TAG_ACPI_OLD	14
#define MB2_TAG_ACPI_NEW	15

#define MULTIBOOT_MEMORY_AVAILABLE	1
#define MULTIBOOT_MEMORY_RESERVED	2

#define MULTIBOOT_PARAM_BUF_SIZE 1024

#define MULTIBOOT_MAX_MODS	20

#ifndef __ASSEMBLY__

#include <sys/types.h>

struct mb1_info {
	u32_t flags;
	u32_t mem_lower;
	u32_t mem_upper;
	u32_t boot_device;
	u32_t cmdline;
	u32_t mods_count;
	u32_t mods_addr;
	u32_t syms[4];
	u32_t mmap_length;
	u32_t mmap_addr;
};

struct mb1_module {
	u32_t mod_start;
	u32_t mod_end;
	u32_t cmdline;
	u32_t reserved;
};

/* size does not count itself, so the next entry is size + 4 bytes on. */
struct mb1_mmap_entry {
	u32_t size;
	u64_t addr;
	u64_t len;
	u32_t type;
} __attribute__((packed));

struct mb2_info {
	u32_t total_size;
	u32_t reserved;
	/* tags follow, each aligned to 8 bytes */
};

struct mb2_tag {
	u32_t type;
	u32_t size;
};

struct mb2_tag_string {
	struct mb2_tag tag;
	char string[];
};

struct mb2_tag_module {
	struct mb2_tag tag;
	u32_t mod_start;
	u32_t mod_end;
	char cmdline[];
};

struct mb2_mmap_entry {
	u64_t addr;
	u64_t len;
	u32_t type;
	u32_t reserved;
};

struct mb2_tag_mmap {
	struct mb2_tag tag;
	u32_t entry_size;
	u32_t entry_version;
	struct mb2_mmap_entry entries[];
};

struct mb2_tag_framebuffer {
	struct mb2_tag tag;
	u64_t addr;
	u32_t pitch;
	u32_t width;
	u32_t height;
	u8_t bpp;
	u8_t type;		/* 1: direct RGB, the masks below are valid */
	u16_t reserved;
	u8_t red_pos, red_size;
	u8_t green_pos, green_size;
	u8_t blue_pos, blue_size;
};

struct mb2_tag_acpi {
	struct mb2_tag tag;
	u8_t rsdp[];
};

/* The kernel's own. */
struct multiboot_mod_list {
	/* Memory used goes from bytes 'mod_start' to 'mod_end-1' inclusive */
	u64_t mod_start;
	u64_t mod_end;
	u32_t cmdline;
	u32_t pad;
};
typedef struct multiboot_mod_list multiboot_module_t;

struct multiboot_mmap_entry {
	u32_t size;
	u64_t mm_base_addr;
	u64_t mm_length;
	u32_t type;
};
typedef struct multiboot_mmap_entry multiboot_memory_map_t;

/*
 * What struct kinfo keeps of the information block itself, whichever of the
 * two protocols it came in.  Zero means the loader did not say.
 */
struct multiboot_info {
	u32_t mi_mods_count;
	u32_t mi_fb_width;	/* the loader's framebuffer: pixels, */
	u32_t mi_fb_height;
	u32_t mi_fb_pitch;	/* bytes per line, */
	u32_t mi_fb_bpp;	/* bits per pixel, */
	u8_t mi_fb_red_pos, mi_fb_red_size;
	u8_t mi_fb_green_pos, mi_fb_green_size;
	u8_t mi_fb_blue_pos, mi_fb_blue_size;
	u64_t mi_fb_addr;	/* and its physical address */
	u64_t mi_acpi_rsdp;	/* physical address of a copy of the RSDP */
};
typedef struct multiboot_info multiboot_info_t;

#endif /* __ASSEMBLY__ */
#endif /* _AMD64_MULTIBOOT_H */
