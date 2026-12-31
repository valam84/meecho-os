/*
 * The first C code to run: what the loader said, turned into what the kernel
 * and VM want to know.  head.S has already moved to the upper half and maps
 * the first 4 GiB there, so physical addresses are read through phys2vir()
 * from the first line on.
 *
 * Everything the loader left - its information block, the command line, the
 * memory map - lies in memory the map calls free.  So all of it is read and
 * copied before the first page is allocated.
 */

#include "kernel/kernel.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <minix/board.h>
#include <minix/com.h>
#include <minix/const.h>
#include <minix/type.h>

#include <machine/bootarchive.h>
#include <machine/memory.h>
#include <machine/multiboot.h>
#include <machine/vm.h>

#include "archconst.h"
#include "arch_proto.h"

/* Section boundaries from kernel.lds. */
extern char __kernel_start[], __kernel_end[];

static kinfo_t boot_kinfo;

/* The module that holds the boot images. */
static phys_bytes archive_start, archive_end;

/* Another module, if the loader brought one: what an installation is made of
 * (releasetools/amd64_diskimage.sh).  The kernel only keeps it out of free
 * memory and says where it is; the memory driver makes it /dev/boot. */
static phys_bytes extra_start, extra_end;

/* The firmware's ACPI root pointer; the loader's copy will not survive. */
static u8_t rsdp_copy[36] __aligned(16);

#define boot_ptr(pa)	((void *)phys2vir(pa))

/*===========================================================================*
 *				set_param				     *
 *===========================================================================*/
/*
 * Put name=value into the parameter buffer, which is a run of NUL-terminated
 * strings closed by an empty one. An existing entry with the same name is
 * removed first, so that the last setting of a variable wins - the kernel's
 * env_get() returns the first match.
 */
static void
set_param(kinfo_t *cbi, const char *name, const char *value)
{
	char *p = cbi->param_buf;
	char *bufend = cbi->param_buf + MULTIBOOT_PARAM_BUF_SIZE;
	size_t namelen = strlen(name);
	size_t valuelen = strlen(value);

	/* Variables this level acts on itself. */
	if (!strcmp(name, SERVARNAME))
		cbi->do_serial_debug = 1;
	if (!strcmp(name, SERBAUDVARNAME))
		cbi->serial_debug_baud = atoi(value);

	while (*p) {
		if (!strncmp(p, name, namelen) && p[namelen] == '=') {
			char *q = p;

			while (*q) q++;		/* end of this entry */
			for (q++; q < bufend; q++, p++)
				*p = *q;
			break;
		}
		while (*p++)
			;
		p++;
	}

	/* First free spot: two NULs in a row, or the start of an empty buffer. */
	for (p = cbi->param_buf; p < bufend && (*p || *(p + 1)); p++)
		;
	if (p > cbi->param_buf)
		p++;

	if (p + namelen + valuelen + 3 > bufend) {
		printf("boot parameter buffer full, dropping %s\n", name);
		return;
	}

	strcpy(p, name);
	p[namelen] = '=';
	strcpy(p + namelen + 1, value);
	p[namelen + valuelen + 1] = '\0';
	p[namelen + valuelen + 2] = '\0';
}

/*===========================================================================*
 *				parse_bootargs				     *
 *===========================================================================*/
/*
 * Split /chosen/bootargs into name=value pairs. The property is one string of
 * space-separated assignments, the same shape the boot monitor hands the
 * 32-bit ports.
 */
static void
parse_bootargs(kinfo_t *cbi, const char *args, unsigned len)
{
	static char var[128], value[256];
	unsigned i = 0;

	while (i < len && args[i] != '\0') {
		unsigned v = 0;

		while (i < len && args[i] == ' ')
			i++;
		if (i >= len || args[i] == '\0')
			break;

		while (i < len && args[i] != '\0' && args[i] != '=' &&
		    args[i] != ' ' && v < sizeof(var) - 1)
			var[v++] = args[i++];
		var[v] = '\0';

		if (i >= len || args[i] != '=') {
			/* Not an assignment; skip to the next word. */
			while (i < len && args[i] != '\0' && args[i] != ' ')
				i++;
			continue;
		}
		i++;

		v = 0;
		while (i < len && args[i] != '\0' && args[i] != ' ' &&
		    v < sizeof(value) - 1)
			value[v++] = args[i++];
		value[v] = '\0';

		set_param(cbi, var, value);
	}
}

/*===========================================================================*
 *				the boot archive			     *
 *===========================================================================*/
/*
 * An archive name against a boot image name. The field is fixed width and
 * NUL-padded, and a name is allowed to fill it, so this is not strcmp.
 */
static int
name_is(const struct boot_archive_entry *e, const char *want)
{
	unsigned i;

	for (i = 0; i < BOOT_ARCHIVE_NAMELEN; i++) {
		if (e->name[i] != want[i])
			return 0;
		if (want[i] == '\0')
			return 1;
	}

	/*
	 * Thirty-two bytes matched and none of them was a terminator, so the
	 * field is full; want matches only if it ends exactly there.
	 */
	return want[BOOT_ARCHIVE_NAMELEN] == '\0';
}

/*
 * Turn the loader's one range into the module list.
 *
 * The images are not copied and not moved. They stay where the loader put
 * them, their range is already cut out of free memory, and the linear map
 * covers it; what the list holds is
 * physical addresses, which is what the generic kernel and VM both expect.
 * arch_boot_proc() reads VM's image straight out of the archive, and hands
 * the memory back when it is done with it.
 *
 * Images are matched by name rather than taken in order. Order is what the
 * 32-bit ports use, because a boot monitor loads their modules in the order
 * its own configuration lists them, and the two lists are maintained
 * together. Here the archive is built by a separate program from arguments a
 * build script writes, and one transposed argument would load pm's image as
 * sched and leave nothing to say so. The names are already in the boot image
 * table; using them costs a string compare per module and turns that mistake
 * into a message.
 */
static void
load_boot_archive(kinfo_t *cbi, phys_bytes start, phys_bytes end)
{
	const struct boot_archive_header *hdr;
	const struct boot_archive_entry *ent;
	phys_bytes total, avail;
	unsigned count, i, m;

	if (end <= start)
		panic("no boot archive: the loader passed no module, and "
		    "there is nowhere else the boot images can come from");

	avail = end - start;

	/* Every field in it is naturally aligned, if it is itself. */
	if (start % 8 != 0)
		panic("boot archive at %016lx is not 8-byte aligned", start);

	if (avail < sizeof(*hdr))
		panic("boot archive at %016lx is %lu bytes, shorter than its "
		    "own header", start, (unsigned long)avail);

	hdr = boot_ptr(start);

	if (hdr->magic != BOOT_ARCHIVE_MAGIC)
		panic("no boot archive at %016lx: first word %08x, expected "
		    "%08x", start, hdr->magic, BOOT_ARCHIVE_MAGIC);
	if (hdr->version != BOOT_ARCHIVE_VERSION)
		panic("boot archive is version %u, this kernel reads %u",
		    hdr->version, BOOT_ARCHIVE_VERSION);

	count = hdr->count;
	total = (phys_bytes)hdr->total_size;

	if (total > avail)
		panic("boot archive says %lu bytes, the loader left %lu",
		    (unsigned long)total, (unsigned long)avail);
	if (count == 0 || count > MULTIBOOT_MAX_MODS)
		panic("boot archive holds %u images", count);
	if (sizeof(*hdr) + (phys_bytes)count * sizeof(*ent) > total)
		panic("boot archive index of %u entries does not fit in %lu "
		    "bytes", count, (unsigned long)total);

	ent = hdr->entry;

	for (m = 0; m < NR_BOOT_MODULES; m++) {
		const char *want = image[NR_TASKS + m].proc_name;

		for (i = 0; i < count; i++)
			if (name_is(&ent[i], want))
				break;
		if (i == count)
			panic("boot archive has no image named %s", want);

		if (ent[i].offset > total ||
		    ent[i].size > total - ent[i].offset)
			panic("boot image %s runs past the end of the archive",
			    want);
		if (ent[i].size == 0)
			panic("boot image %s is empty", want);

		cbi->module_list[m].mod_start =
		    start + (phys_bytes)ent[i].offset;
		cbi->module_list[m].mod_end =
		    start + (phys_bytes)(ent[i].offset + ent[i].size);
	}

	cbi->mbi.mi_mods_count = NR_BOOT_MODULES;

	printf("boot archive %016lx-%016lx, %u images\n", start, start + total,
	    count);
}

static phys_bytes max_ram = VM_MAX_PHYS_MEM;

/* maxmem=N: leave what is above N MiB alone. */
static void
set_max_ram(kinfo_t *cbi)
{
	char *value = get_value(cbi->param_buf, "maxmem");
	unsigned mib = value != NULL ? (unsigned)atoi(value) : 0;

	if (mib != 0)
		max_ram = (phys_bytes)MAX(mib, 128) << 20;
}

/*===========================================================================*
 *				add_ram					     *
 *===========================================================================*/
/*
 * A range of RAM the kernel may map and, as far as anyone knows, use.  The
 * first megabyte is left out whatever the map says: the firmware's data, the
 * video memory and the ROMs are there, and firmware does not always own up
 * to all it keeps.  It is mapped separately; see get_parameters().
 */
static void
add_ram(kinfo_t *cbi, u64_t addr, u64_t len)
{
	u64_t end = addr + len;

	if (end < addr)
		return;
#ifdef CONFIG_SMP
	ap_low_ram(addr, end);
#endif
	if (addr < UPPER_MEM_END + 1)
		addr = UPPER_MEM_END + 1;
	end = MIN(end, max_ram);
	if (addr >= end)
		return;

	pg_add_ram(addr, end - addr);
	add_memmap(cbi, addr, end - addr);
}

static void
add_module(phys_bytes start, phys_bytes end)
{
	const u32_t *magic = boot_ptr(start);

	if (end - start < sizeof(*magic))
		return;
	if (*magic != BOOT_ARCHIVE_MAGIC) {
		extra_start = start;
		extra_end = end;
		return;
	}

	archive_start = start;
	archive_end = end;
}

/*===========================================================================*
 *				scan_mb1				     *
 *===========================================================================*/
static void
scan_mb1(kinfo_t *cbi, phys_bytes pa)
{
	const struct mb1_info *mbi = boot_ptr(pa);
	const struct mb1_module *mod;
	phys_bytes p, end;
	unsigned i;

	if (!(mbi->flags & MB1_INFO_MMAP))
		panic("the boot loader gave no memory map");

	if (mbi->flags & MB1_INFO_CMDLINE)
		parse_bootargs(cbi, boot_ptr(mbi->cmdline),
		    MULTIBOOT_PARAM_BUF_SIZE);
	set_max_ram(cbi);

	p = mbi->mmap_addr;
	end = p + mbi->mmap_length;
	while (p < end) {
		const struct mb1_mmap_entry *e = boot_ptr(p);

		if (e->type == MULTIBOOT_MEMORY_AVAILABLE)
			add_ram(cbi, e->addr, e->len);
		p += e->size + sizeof(e->size);
	}

	if (mbi->flags & MB1_INFO_MODS) {
		mod = boot_ptr(mbi->mods_addr);
		for (i = 0; i < mbi->mods_count; i++)
			add_module(mod[i].mod_start, mod[i].mod_end);
	}
}

/*===========================================================================*
 *				scan_mb2				     *
 *===========================================================================*/
static void
scan_mb2(kinfo_t *cbi, phys_bytes pa)
{
	const struct mb2_info *info = boot_ptr(pa);
	phys_bytes p = pa + sizeof(*info), end = pa + info->total_size;

	/* The command line first: it may say how much memory to use. */
	while (p + sizeof(struct mb2_tag) <= end) {
		const struct mb2_tag *tag = boot_ptr(p);

		if (tag->type == MB2_TAG_END || tag->size < sizeof(*tag))
			break;
		if (tag->type == MB2_TAG_CMDLINE)
			parse_bootargs(cbi,
			    ((const struct mb2_tag_string *)tag)->string,
			    tag->size - sizeof(*tag));
		p += (tag->size + 7) & ~7U;
	}
	set_max_ram(cbi);

	p = pa + sizeof(*info);
	while (p + sizeof(struct mb2_tag) <= end) {
		const struct mb2_tag *tag = boot_ptr(p);

		if (tag->type == MB2_TAG_END || tag->size < sizeof(*tag))
			break;

		switch (tag->type) {
		case MB2_TAG_MODULE: {
			const struct mb2_tag_module *m = (const void *)tag;

			add_module(m->mod_start, m->mod_end);
			break;
		}

		case MB2_TAG_MMAP: {
			const struct mb2_tag_mmap *m = (const void *)tag;
			unsigned off;

			for (off = sizeof(*m); m->entry_size != 0 &&
			    off + m->entry_size <= tag->size;
			    off += m->entry_size) {
				const struct mb2_mmap_entry *e =
				    (const void *)((const char *)m + off);

				if (e->type == MULTIBOOT_MEMORY_AVAILABLE)
					add_ram(cbi, e->addr, e->len);
			}
			break;
		}

		case MB2_TAG_FRAMEBUFFER: {
			const struct mb2_tag_framebuffer *f =
			    (const void *)tag;

			if (f->type != 1)
				break;		/* text, or a palette */
			cbi->mbi.mi_fb_addr = f->addr;
			cbi->mbi.mi_fb_width = f->width;
			cbi->mbi.mi_fb_height = f->height;
			cbi->mbi.mi_fb_pitch = f->pitch;
			cbi->mbi.mi_fb_bpp = f->bpp;
			cbi->mbi.mi_fb_red_pos = f->red_pos;
			cbi->mbi.mi_fb_red_size = f->red_size;
			cbi->mbi.mi_fb_green_pos = f->green_pos;
			cbi->mbi.mi_fb_green_size = f->green_size;
			cbi->mbi.mi_fb_blue_pos = f->blue_pos;
			cbi->mbi.mi_fb_blue_size = f->blue_size;
			break;
		}

		/* The new root pointer extends the old: take either, prefer
		 * the longer. */
		case MB2_TAG_ACPI_OLD:
			if (cbi->mbi.mi_acpi_rsdp != 0)
				break;
			/* FALLTHROUGH */
		case MB2_TAG_ACPI_NEW:
			memset(rsdp_copy, 0, sizeof(rsdp_copy));
			memcpy(rsdp_copy,
			    ((const struct mb2_tag_acpi *)tag)->rsdp,
			    MIN(tag->size - sizeof(*tag), sizeof(rsdp_copy)));
			cbi->mbi.mi_acpi_rsdp = vir2phys(rsdp_copy);
			break;
		}

		p += (tag->size + 7) & ~7U;
	}
}

/*===========================================================================*
 *				get_parameters				     *
 *===========================================================================*/
static void
get_parameters(kinfo_t *cbi, u32_t magic, phys_bytes info)
{
	phys_bytes kern_start = vir2phys(__kernel_start);
	phys_bytes kern_end = vir2phys(__kernel_end);
	int k;

	memset(cbi, 0, sizeof(*cbi));

	cbi->kmessages = &kmessages;
	cbi->do_serial_debug = 1;
	cbi->serial_debug_baud = 115200;

	cbi->user_sp = (vir_bytes)USR_STACKTOP;
	cbi->user_end = (vir_bytes)USR_DATATOP;
	cbi->vir_kern_start = (vir_bytes)__kernel_start;

	/* No memory was set aside for a bootstrap phase. */
	cbi->bootstrap_start = 0;
	cbi->bootstrap_len = 0;
	cbi->kernel_allocated_bytes = kern_end - kern_start;

	/* Mapped, so that sys_readbios() can read it, but never free. */
	pg_add_ram(BASE_MEM_BEGIN, UPPER_MEM_END + 1);

	if (magic == MB1_BOOTLOADER_MAGIC)
		scan_mb1(cbi, info);
	else if (magic == MB2_BOOTLOADER_MAGIC)
		scan_mb2(cbi, info);
	else
		panic("started by something that is not a Multiboot loader "
		    "(eax was 0x%x)", magic);

	fbcon_init(cbi);
	acpi_init(cbi->mbi.mi_acpi_rsdp);

	if (cbi->mmap_size == 0)
		panic("the boot loader describes no memory");

	set_param(cbi, BOARDVARNAME, (char *)get_board_name(BOARD_ID_PC));
	set_param(cbi, ARCHVARNAME, (char *)get_board_arch_name(BOARD_ID_PC));

	cut_memmap(cbi, kern_start, kern_end);
	if (archive_end > archive_start)
		cut_memmap(cbi, archive_start, archive_end);
	if (extra_end > extra_start) {
		char where[32];

		cut_memmap(cbi, extra_start, extra_end);
		snprintf(where, sizeof(where), "0x%lx:0x%lx", extra_start,
		    extra_end - extra_start);
		set_param(cbi, "bootmod", where);
	}

	printf(OS_NAME "/x86_64: memory ");
	print_memmap(cbi);

	load_boot_archive(cbi, archive_start, archive_end);

	/* The kernel counts as the last module, so that VM keeps off it. */
	k = cbi->mbi.mi_mods_count;
	assert(k < MULTIBOOT_MAX_MODS);
	cbi->module_list[k].mod_start = kern_start;
	cbi->module_list[k].mod_end = kern_end;
	cbi->mods_with_kernel = k + 1;
	cbi->kern_mod = k;
}

/*===========================================================================*
 *				pre_init				     *
 *===========================================================================*/
void
pre_init(u32_t magic, phys_bytes info)
{
	u32_t r[4];

	serial_init();
	kinfo.do_serial_debug = 1;
	kernel_may_alloc = 1;

	/* A mistake from here on is a message, not a reset. */
	prot_cpu_init(0);

	get_parameters(&boot_kinfo, magic, info);

	/* head.S turned EFER.NXE on by the same bit. */
	cpuid_count(0x80000001, 0, r);
	cpu_nx = (r[3] & (1U << 20)) != 0;

	pg_mapkernel(&boot_kinfo);

	kmain(&boot_kinfo);
	panic("kmain returned");
}
