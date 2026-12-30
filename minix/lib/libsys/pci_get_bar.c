/*
pci_get_bar.c
*/

#include "pci.h"
#include "syslib.h"
#include <minix/sysutil.h>

/*===========================================================================*
 *				pci_get_bar64				     *
 *===========================================================================*/
/* A BAR wherever it is: firmware may put a 64-bit one above 4 GiB. */
int
pci_get_bar64(int devind, int port, u64_t *base, u32_t *size, int *ioflag)
{
	int r;
	message m;

	m.m_type= BUSC_PCI_GET_BAR;
	m.m_lsys_pci_busc_get_bar.devind = devind;
	m.m_lsys_pci_busc_get_bar.port = port;

	r= ipc_sendrec(pci_procnr, &m);
	if (r != 0)
		panic("pci_get_bar: can't talk to PCI: %d", r);

	if (m.m_type == 0)
	{
		*base= (u64_t) m.m_pci_lsys_busc_get_bar.base_high << 32 |
		    (u32_t) m.m_pci_lsys_busc_get_bar.base;
		*size= m.m_pci_lsys_busc_get_bar.size;
		*ioflag= m.m_pci_lsys_busc_get_bar.flags;
	}
	return m.m_type;
}

/*===========================================================================*
 *				pci_get_bar				     *
 *===========================================================================*/
/* One below 4 GiB; for the rest the answer is EINVAL, as for no BAR at all. */
int
pci_get_bar(int devind, int port, u32_t *base, u32_t *size, int *ioflag)
{
	u64_t b;
	int r;

	if ((r= pci_get_bar64(devind, port, &b, size, ioflag)) != 0)
		return r;
	if (b >> 32)
		return EINVAL;
	*base= (u32_t) b;
	return 0;
}
