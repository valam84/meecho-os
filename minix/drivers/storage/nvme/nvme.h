#ifndef _NVME_H
#define _NVME_H

/*
 * NVM Express: the registers, the queue entries and the few commands the
 * driver uses.  Names and numbers are those of the NVM Express Base
 * Specification, revision 1.4; everything is little-endian, as is the only
 * machine this is built for.
 */

/* Controller registers */
#define NVME_CAP	0x00		/* 64 bits */
#define   CAP_MQES(c)	((unsigned)((c) & 0xffff))	/* entries, 0-based */
#define   CAP_TO(c)	((unsigned)(((c) >> 24) & 0xff)) /* 500 ms units */
#define   CAP_DSTRD(c)	((unsigned)(((c) >> 32) & 0xf))
#define   CAP_CSS_NVM(c) (((c) >> 37) & 1)
#define   CAP_MPSMIN(c)	((unsigned)(((c) >> 48) & 0xf))	/* 4096 << n */
#define NVME_VS		0x08
#define NVME_INTMS	0x0c
#define NVME_INTMC	0x10
#define NVME_CC		0x14
#define   CC_EN		0x00000001
#define   CC_SHN_NORMAL	0x00004000
#define   CC_SHN_MASK	0x0000c000
#define   CC_IOSQES	(6 << 16)	/* 64-byte commands */
#define   CC_IOCQES	(4 << 20)	/* 16-byte completions */
#define NVME_CSTS	0x1c
#define   CSTS_RDY	0x00000001
#define   CSTS_CFS	0x00000002	/* the controller has given up */
#define   CSTS_SHST(s)	(((s) >> 2) & 3)
#define   CSTS_SHST_DONE 2
#define   CSTS_GONE	0xffffffff	/* nobody answers on the bus */
#define NVME_AQA	0x24
#define NVME_ASQ	0x28		/* 64 bits */
#define NVME_ACQ	0x30		/* 64 bits */
#define NVME_DOORBELLS	0x1000

/* A submission queue entry */
struct nvme_cmd {
	u8_t	opcode;
	u8_t	flags;
	u16_t	cid;
	u32_t	nsid;
	u64_t	reserved;
	u64_t	mptr;
	u64_t	prp1;
	u64_t	prp2;
	u32_t	cdw10;
	u32_t	cdw11;
	u32_t	cdw12;
	u32_t	cdw13;
	u32_t	cdw14;
	u32_t	cdw15;
};

/* A completion queue entry */
struct nvme_cpl {
	u32_t	result;
	u32_t	reserved;
	u16_t	sqhd;
	u16_t	sqid;
	u16_t	cid;
	u16_t	status;			/* bit 0 is the phase */
};
#define CPL_PHASE	0x0001
#define ST_CODE(s)	(((s) >> 1) & 0x7ff)	/* code and its type */
#define ST_DNR		0x8000		/* a second try would do no good */
#define   SC_NS_READONLY	0x020
#define   SC_LBA_RANGE		0x080

/* Admin commands */
#define ADM_CREATE_SQ	0x01
#define ADM_CREATE_CQ	0x05
#define ADM_IDENTIFY	0x06
#define   CNS_NAMESPACE	0
#define   CNS_CTRL	1
#define   CNS_ACTIVE	2
#define ADM_SET_FEATURES 0x09
#define   FEAT_NQUEUES	0x07
#define QUEUE_CONTIG	0x1
#define QUEUE_INTR	0x2

/* Commands to a namespace */
#define IO_FLUSH	0x00
#define IO_WRITE	0x01
#define IO_READ		0x02
#define   RW_FUA	(1U << 30)	/* cdw12: on the medium when done */
#define IO_DSM		0x09
#define   DSM_DEALLOCATE 0x4		/* cdw11 */

struct nvme_range {
	u32_t	attr;
	u32_t	nlb;
	u64_t	slba;
};

/* Identify, the controller */
#define IDC_MN		24
#define IDC_MN_LEN	40
#define IDC_MDTS	77
#define IDC_NN		516
#define IDC_ONCS	520
#define   ONCS_DSM	0x0004
#define IDC_VWC		525
#define   VWC_PRESENT	0x01

/* Identify, a namespace */
#define IDN_NSZE	0
#define IDN_FLBAS	26
#define IDN_DPS		29
#define IDN_NSATTR	99
#define   NSATTR_WP	0x01
#define IDN_LBAF	128		/* sixteen of them, 32 bits each */
#define   LBAF_MS(f)	((f) & 0xffff)
#define   LBAF_DS(f)	(((f) >> 16) & 0xff)

#endif /* _NVME_H */
