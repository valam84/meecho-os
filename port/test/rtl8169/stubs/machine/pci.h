#ifndef STUB_PCI_H
#define STUB_PCI_H
#include <minix/drivers.h>
#define PCI_CR 4
#define PCI_CR_IO_EN 1
#define PCI_CR_MEM_EN 2
#define PCI_CR_MAST_EN 4
#define PCI_BAR 0x10
#define PCI_ILR 0x3c
void pci_init(void);
int pci_first_dev(int *d, u16_t *v, u16_t *i);
int pci_next_dev(int *d, u16_t *v, u16_t *i);
void pci_reserve(int d);
int pci_get_bar64(int d, int port, u64_t *base, u32_t *size, int *io);
u8_t pci_attr_r8(int d, int p);
u16_t pci_attr_r16(int d, int p);
u32_t pci_attr_r32(int d, int p);
void pci_attr_w16(int d, int p, u16_t v);
#endif
