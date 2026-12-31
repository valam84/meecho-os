/* IBM device driver utility functions.			Author: Kees J. Bot
 *								7 Dec 1995
 * Entry point:
 *   partition:	partition a disk to the partition table(s) on it.
 *   partition_lba: the same, for a disk with blocks of any size, and with
 *		either kind of table, the old one (MBR) or GPT.
 */

#include <minix/blockdriver.h>
#include <minix/drvlib.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

/* Extended partition? */
#define ext_part(s)	((s) == 0x05 || (s) == 0x0F)

static void parse_part_table(struct blockdriver *bdp, int device,
	int style, unsigned int lba, u8_t *tmp_buf);

static void extpartition(struct blockdriver *bdp, int extdev,
	unsigned long extbase, unsigned int lba, u8_t *tmp_buf);

static int get_part_table(struct blockdriver *bdp, int device,
	unsigned long offset, struct part_entry *table, unsigned int lba,
	u8_t *tmp_buf);

static void sort(struct part_entry *table);

/*============================================================================*
 *				partition				      *
 *============================================================================*/
void partition(
	struct blockdriver *bdp,	/* device dependent entry points */
	int device,             	/* device to partition */
	int style,              	/* partitioning style: floppy, primary, sub. */
	int atapi               	/* atapi device */
)
{
/* This routine is called on first open to initialize the partition tables
 * of a device.
 */
  u8_t *tmp_buf;

  if ((*bdp->bdr_part)(device) == NULL)
	return;

  /* For multithreaded drivers, multiple partition() calls may be made on
   * different devices in parallel. Hence we need a separate temporary buffer
   * for each request.
   */
  if (!(tmp_buf = alloc_contig(CD_SECTOR_SIZE, AC_ALIGN4K, NULL)))
	panic("partition: unable to allocate temporary buffer");

  parse_part_table(bdp, device, style, SECTOR_SIZE, tmp_buf);

  free_contig(tmp_buf, CD_SECTOR_SIZE);
}

/*============================================================================*
 *				GPT					      *
 *============================================================================*/
/*
 * The partition table of UEFI, which every PC of the last ten years has.  A
 * header in the second block of the disk (and a spare in the last one) names
 * an array of entries; both carry a checksum.  The first block holds an old
 * table with one partition of type 0xEE across the disk, so that a system
 * that knows no GPT does not take the disk for an empty one.
 *
 * Partition 1 ... 4 are p0 ... p3, as in the old table, and the next sixteen
 * take the places of the subpartitions, p0s0 to p3s3: there are no other
 * minor numbers to give them.
 */
#define GPT_PROTECTIVE	0xEE
#define GPT_MAX		(NR_PARTITIONS + SUB_PER_DRIVE)

struct gpt_header {
  char		sig[8];			/* "EFI PART" */
  u32_t		revision;
  u32_t		size;
  u32_t		crc;			/* of the header, this as zero */
  u32_t		reserved;
  u64_t		self, other;
  u64_t		first, last;		/* what partitions may use */
  u8_t		disk[16];
  u64_t		table;
  u32_t		entries;
  u32_t		entry_size;
  u32_t		table_crc;
};
#define GPT_HEADER_SIZE	92

struct gpt_entry {
  u8_t		type[16];		/* zeroes: not in use */
  u8_t		id[16];
  u64_t		first, last;		/* the last is part of it */
};

static u32_t crc32_add(u32_t crc, const u8_t *p, size_t n)
{
  int i;

  for (; n > 0; n--) {
	crc ^= *p++;
	for (i = 0; i < 8; i++)
		crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
  }
  return crc;
}

static int read_buf(struct blockdriver *bdp, int device, u64_t position,
	u8_t *tmp_buf)
{
  iovec_t iovec1;

  iovec1.iov_addr = (vir_bytes) tmp_buf;
  iovec1.iov_size = CD_SECTOR_SIZE;
  return (*bdp->bdr_transfer)(device, FALSE /*do_write*/, position, SELF,
	&iovec1, 1, BDEV_NOFLAGS) == CD_SECTOR_SIZE;
}

/* Go through the entries, twice: the first time only for the checksum, so
 * that a damaged table gives no partitions rather than some.
 */
static int gpt_entries(struct blockdriver *bdp, int device,
	const struct gpt_header *hdr, unsigned int lba, u8_t *tmp_buf)
{
  struct gpt_entry ent;
  struct device *dv;
  u32_t i, crc;
  size_t off, bytes, n;
  u64_t base;
  int pass, minor;
  static const u8_t unused[16];

  bytes = (size_t)hdr->entries * hdr->entry_size;
  base = (*bdp->bdr_part)(device)->dv_base;

  for (pass = 0, crc = ~0U; pass < 2; pass++) {
	for (off = 0, i = 0; off < bytes; off += n) {
		n = bytes - off < CD_SECTOR_SIZE ? bytes - off :
			CD_SECTOR_SIZE;
		if (!read_buf(bdp, device, hdr->table * lba + off, tmp_buf))
			return FALSE;
		if (pass == 0) {
			crc = crc32_add(crc, tmp_buf, n);
			continue;
		}
		for (; (size_t)(i + 1) * hdr->entry_size <= off + n; i++) {
			if (i == GPT_MAX) return TRUE;
			memcpy(&ent, tmp_buf + i * hdr->entry_size - off,
				sizeof(ent));
			if (!memcmp(ent.type, unused, sizeof(unused)))
				continue;
			if (ent.first < hdr->first || ent.last > hdr->last ||
				ent.first > ent.last)
				continue;
			minor = i < NR_PARTITIONS ? device + 1 + (int)i :
				MINOR_d0p0s0 + device / DEV_PER_DRIVE *
				SUB_PER_DRIVE + (int)i - NR_PARTITIONS;
			if ((dv = (*bdp->bdr_part)(minor)) == NULL) continue;
			dv->dv_base = base + ent.first * lba;
			dv->dv_size = (ent.last - ent.first + 1) * lba;
		}
	}
	if (pass == 0 && ~crc != hdr->table_crc)
		return FALSE;
  }
  return TRUE;
}

static int gpt_partition(struct blockdriver *bdp, int device, u64_t where,
	u64_t blocks, unsigned int lba, u8_t *tmp_buf)
{
  struct gpt_header hdr;
  u32_t crc;
  u64_t position, skip;

  /* The last block may be smaller than what is read at once. */
  position = where * lba;
  skip = 0;
  if (position + CD_SECTOR_SIZE > blocks * lba) {
	skip = position + CD_SECTOR_SIZE - blocks * lba;
	position -= skip;
  }
  if (!read_buf(bdp, device, position, tmp_buf))
	return FALSE;
  memcpy(&hdr, tmp_buf + skip, GPT_HEADER_SIZE);
  if (memcmp(hdr.sig, "EFI PART", sizeof(hdr.sig)) || hdr.self != where ||
	hdr.size < GPT_HEADER_SIZE || hdr.size > SECTOR_SIZE)
	return FALSE;
  memset(tmp_buf + skip + offsetof(struct gpt_header, crc), 0, sizeof(crc));
  crc = ~crc32_add(~0U, tmp_buf + skip, hdr.size);
  if (crc != hdr.crc)
	return FALSE;

  /* The checksum says that it is what was written, not that it is sane. */
  if (hdr.entry_size < 128 || hdr.entry_size > CD_SECTOR_SIZE ||
	(hdr.entry_size & (hdr.entry_size - 1)) || hdr.entries > 1024 ||
	hdr.last >= blocks || hdr.table >= blocks)
	return FALSE;

  return gpt_entries(bdp, device, &hdr, lba, tmp_buf);
}

/*============================================================================*
 *				partition_lba				      *
 *============================================================================*/
void partition_lba(
	struct blockdriver *bdp,	/* device dependent entry points */
	int device,             	/* device to partition */
	unsigned int lba		/* bytes in the blocks tables count */
)
{
/* Partition a hard disk, one that may be larger or newer than the tables that
 * partition() knows.  A disk whose GPT is damaged gets no partitions: what
 * the protective table offers in its place is the disk under another name.
 */
  struct part_entry table[NR_PARTITIONS];
  struct device *dv;
  u64_t blocks;
  u8_t *tmp_buf;
  int i, gpt = FALSE;

  if ((dv = (*bdp->bdr_part)(device)) == NULL || dv->dv_size == 0)
	return;
  blocks = dv->dv_size / lba;

  if (!(tmp_buf = alloc_contig(CD_SECTOR_SIZE, AC_ALIGN4K, NULL)))
	panic("partition: unable to allocate temporary buffer");

  if (get_part_table(bdp, device, 0L, table, lba, tmp_buf)) {
	for (i = 0; i < NR_PARTITIONS; i++)
		if (table[i].sysind == GPT_PROTECTIVE) gpt = TRUE;
	if (!gpt)
		parse_part_table(bdp, device, P_PRIMARY, lba, tmp_buf);
	else if (!gpt_partition(bdp, device, 1, blocks, lba, tmp_buf)) {
		printf("partition: the partition table (GPT) is damaged%s\n",
			gpt_partition(bdp, device, blocks - 1, blocks, lba,
			tmp_buf) ? ", using the spare" : ", no partitions");
	}
  }

  free_contig(tmp_buf, CD_SECTOR_SIZE);
}

/*============================================================================*
 *				parse_part_table			      *
 *============================================================================*/
static void parse_part_table(
	struct blockdriver *bdp,	/* device dependent entry points */
	int device,             	/* device to partition */
	int style,              	/* partitioning style: floppy, primary, sub. */
	unsigned int lba,		/* what the table counts in */
	u8_t *tmp_buf           	/* temporary buffer */
)
{
/* This routine reads and parses a partition table.  It may be called
 * recursively.  It makes sure that each partition falls safely within the
 * device's limits.  Depending on the partition style we are either making
 * floppy partitions, primary partitions or subpartitions.  Only primary
 * partitions are sorted, because they are shared with other operating
 * systems that expect this.
 */
  struct part_entry table[NR_PARTITIONS], *pe;
  int disk, par;
  struct device *dv;
  unsigned long base, limit, part_limit;

  /* Get the geometry of the device to partition */
  if ((dv = (*bdp->bdr_part)(device)) == NULL
				|| dv->dv_size == 0) return;
  base = (unsigned long)(dv->dv_base / lba);
  limit = base + (unsigned long)(dv->dv_size / lba);

  /* Read the partition table for the device. */
  if(!get_part_table(bdp, device, 0L, table, lba, tmp_buf)) {
	  return;
  }

  /* Compute the device number of the first partition. */
  switch (style) {
  case P_FLOPPY:
	device += MINOR_fd0p0;
	break;
  case P_PRIMARY:
	sort(table);		/* sort a primary partition table */
	device += 1;
	break;
  case P_SUB:
	disk = device / DEV_PER_DRIVE;
	par = device % DEV_PER_DRIVE - 1;
	device = MINOR_d0p0s0 + (disk * NR_PARTITIONS + par) * NR_PARTITIONS;
  }

  /* Find an array of devices. */
  if ((dv = (*bdp->bdr_part)(device)) == NULL) return;

  /* Set the geometry of the partitions from the partition table. */
  for (par = 0; par < NR_PARTITIONS; par++, dv++) {
	/* Shrink the partition to fit within the device. */
	pe = &table[par];
	part_limit = pe->lowsec + pe->size;
	if (part_limit < pe->lowsec) part_limit = limit;
	if (part_limit > limit) part_limit = limit;
	if (pe->lowsec < base) pe->lowsec = base;
	if (part_limit < pe->lowsec) part_limit = pe->lowsec;

	dv->dv_base = (u64_t)pe->lowsec * lba;
	dv->dv_size = (u64_t)(part_limit - pe->lowsec) * lba;

	if (style == P_PRIMARY) {
		/* Each Minix primary partition can be subpartitioned. */
		if (pe->sysind == MINIX_PART)
			parse_part_table(bdp, device + par, P_SUB, lba,
				tmp_buf);

		/* An extended partition has logical partitions. */
		if (ext_part(pe->sysind))
			extpartition(bdp, device + par, pe->lowsec, lba,
				tmp_buf);
	}
  }
}

/*============================================================================*
 *				extpartition				      *
 *============================================================================*/
static void extpartition(
	struct blockdriver *bdp,	/* device dependent entry points */
	int extdev,             	/* extended partition to scan */
	unsigned long extbase,  	/* sector offset of the base ext. partition */
	unsigned int lba,		/* what the table counts in */
	u8_t *tmp_buf           	/* temporary buffer */
)
{
/* Extended partitions cannot be ignored alas, because people like to move
 * files to and from DOS partitions.  Avoid reading this code, it's no fun.
 */
  struct part_entry table[NR_PARTITIONS], *pe;
  int subdev, disk, par;
  struct device *dv;
  unsigned long offset, nextoffset;

  disk = extdev / DEV_PER_DRIVE;
  par = extdev % DEV_PER_DRIVE - 1;
  subdev = MINOR_d0p0s0 + (disk * NR_PARTITIONS + par) * NR_PARTITIONS;

  offset = 0;
  do {
	if (!get_part_table(bdp, extdev, offset, table, lba,
		tmp_buf)) return;
	sort(table);

	/* The table should contain one logical partition and optionally
	 * another extended partition.  (It's a linked list.)
	 */
	nextoffset = 0;
	for (par = 0; par < NR_PARTITIONS; par++) {
		pe = &table[par];
		if (ext_part(pe->sysind)) {
			nextoffset = pe->lowsec;
		} else
		if (pe->sysind != NO_PART) {
			if ((dv = (*bdp->bdr_part)(subdev)) == NULL) return;

			dv->dv_base = (u64_t)(extbase + offset + pe->lowsec) *
								lba;
			dv->dv_size = (u64_t)pe->size * lba;

			/* Out of devices? */
			if (++subdev % NR_PARTITIONS == 0) return;
		}
	}
  } while ((offset = nextoffset) != 0);
}

/*============================================================================*
 *				get_part_table				      *
 *============================================================================*/
static int get_part_table(
	struct blockdriver *bdp,
	int device,
	unsigned long offset,    	/* sector offset to the table */
	struct part_entry *table,	/* four entries */
	unsigned int lba,		/* bytes in a sector */
	u8_t *tmp_buf)           	/* temporary buffer */
{
/* Read the partition table for the device, return true iff there were no
 * errors.
 */
  iovec_t iovec1;
  u64_t position;
  int r;

  position = (u64_t)offset * lba;
  iovec1.iov_addr = (vir_bytes) tmp_buf;
  iovec1.iov_size = CD_SECTOR_SIZE;
  r = (*bdp->bdr_transfer)(device, FALSE /*do_write*/, position, SELF,
	&iovec1, 1, BDEV_NOFLAGS);
  if (r != CD_SECTOR_SIZE) {
	return 0;
  }
  if (tmp_buf[510] != 0x55 || tmp_buf[511] != 0xAA) {
	/* Invalid partition table. */
	return 0;
  }
  memcpy(table, (tmp_buf + PART_TABLE_OFF), NR_PARTITIONS * sizeof(table[0]));
  return 1;
}

/*===========================================================================*
 *				sort					     *
 *===========================================================================*/
static void sort(struct part_entry *table)
{
/* Sort a partition table. */
  struct part_entry *pe, tmp;
  int n = NR_PARTITIONS;

  do {
	for (pe = table; pe < table + NR_PARTITIONS-1; pe++) {
		if (pe[0].sysind == NO_PART
			|| (pe[0].lowsec > pe[1].lowsec
					&& pe[1].sysind != NO_PART)) {
			tmp = pe[0]; pe[0] = pe[1]; pe[1] = tmp;
		}
	}
  } while (--n > 0);
}
