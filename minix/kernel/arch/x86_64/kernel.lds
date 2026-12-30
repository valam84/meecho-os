/*
 * Link script for the x86_64 kernel.
 *
 * Linked at its address in the upper half, loaded at the physical one; the
 * distance is KERNEL_VA_OFFSET and comes from Makefile.inc.  The entry point
 * is a virtual address too: GRUB looks for the segment that holds it by
 * virtual address and works out the physical one, where it jumps.
 *
 * The file is also usable flattened (objcopy -O binary): that is how QEMU's
 * Multiboot 1 loader takes it, which refuses 64-bit ELF files.  So sections
 * are contiguous in physical memory and the header carries the addresses.
 */
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

_kern_phys_base = KERNEL_LINK_BASE;
_kern_vir_base = _kern_phys_base + KERNEL_VA_OFFSET;
_kern_offset = KERNEL_VA_OFFSET;

ENTRY(_start)

PHDRS
{
	text	PT_LOAD FLAGS(5);
	rodata	PT_LOAD FLAGS(4);
	data	PT_LOAD FLAGS(6);
}

SECTIONS
{
	. = _kern_vir_base;
	__kernel_start = .;

	__text_start = .;
	.text : AT(ADDR(.text) - KERNEL_VA_OFFSET) {
		KEEP(*(.text.head))	/* the loaders' headers come first */
		*(.text .text.*)
	} :text
	. = ALIGN(4096);
	__text_end = .;
	_etext = .;

	__rodata_start = .;
	.rodata : AT(ADDR(.rodata) - KERNEL_VA_OFFSET) {
		*(.rodata .rodata.*)
	} :rodata
	. = ALIGN(4096);
	__rodata_end = .;

	/* Pages VM maps into every process; see arch_phys_map(). */
	usermapped_start = .;
	.usermapped_glo : AT(ADDR(.usermapped_glo) - KERNEL_VA_OFFSET) {
		*(.usermapped_glo)
	} :data
	. = ALIGN(4096);
	usermapped_nonglo_start = .;
	.usermapped : AT(ADDR(.usermapped) - KERNEL_VA_OFFSET) {
		*(.usermapped)
	} :data
	. = ALIGN(4096);
	usermapped_end = .;

	.data : AT(ADDR(.data) - KERNEL_VA_OFFSET) {
		*(.data .data.*)
		*(.got .got.plt)
		*(.init_array .init_array.*)
		*(.ctors .ctors.*)
		/* Inside the section, so that the flat file reaches _edata:
		 * the Multiboot 1 header promises that many bytes. */
		. = ALIGN(4096);
	} :data
	_edata = .;

	__bss_start = .;
	.bss : AT(ADDR(.bss) - KERNEL_VA_OFFSET) {
		*(.bss .bss.*)
		*(COMMON)
	} :data
	. = ALIGN(4096);
	__bss_end = .;
	__kernel_end = .;
	_end = .;
	_kern_size = . - _kern_vir_base;

	/DISCARD/ : {
		*(.comment)
		*(.note .note.*)
		*(.eh_frame .eh_frame_hdr)
	}
}
