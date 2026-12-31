/* parttab - the partition table of a PC's disk.
 *
 * Shows what is on a disk, finds a partition by its number, and makes the
 * table of a disk that an installation takes as a whole.  See parttab.8.
 *
 * The drivers read the table on the first open of a disk that nobody has
 * open (libblockdriver, partition_lba()), so a new one is in force as soon as
 * this program is done.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/ioc_disk.h>
#include <minix/partition.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SECTOR		512
#define MIB		(1024 * 1024 / SECTOR)	/* in sectors */
#define ENTRIES		128
#define ENTRY_SIZE	128
#define TABLE_SECTORS	(ENTRIES * ENTRY_SIZE / SECTOR)
#define MAX_BLOCK	4096

/* What a new disk is divided into, in sectors.  The first two starts are
 * known to releasetools/amd64_diskimage.sh as well: GRUB's own files carry
 * the sector they lie at.
 */
#define LOADER_START	(1 * MIB)
#define ESP_START	(2 * MIB)
#define BOOT_START	(ESP_START + 64 * MIB)
#define ROOT_START	(BOOT_START + 512 * MIB)
#define MIN_DISK	(2ULL * 1024 * MIB)
/* MFS counts its blocks of 4 KB in 32 bits. */
#define MAX_ROOT	(8ULL * 1024 * 1024 * MIB)

struct header {
	char sig[8];
	uint32_t revision, size, crc, reserved;
	uint64_t self, other, first, last;
	uint8_t disk[16];
	uint64_t table;
	uint32_t entries, entry_size, table_crc;
} __packed;

struct entry {
	uint8_t type[16], id[16];
	uint64_t first, last, attributes;
	uint16_t name[36];
} __packed;

struct disk {
	const char *name;
	int fd;
	uint64_t bytes;
	unsigned int block;		/* bytes in a block */
	struct header hdr;		/* when there is a sound GPT ... */
	uint8_t *table;			/* ... and its entries, or NULL */
};

/* Partition types, as they are written in text. */
#define T_ESP	"c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
#define T_BIOS	"21686148-6449-6e6f-744e-656564454649"
#define T_MBOOT	"0bd6b6b3-9f4e-4c2b-8c9a-6d6565630001"
#define T_MROOT	"0bd6b6b3-9f4e-4c2b-8c9a-6d6565630002"
static const struct {
	const char *type, *what;
} types[] = {
	{ T_ESP,	"boot files (EFI)" },
	{ T_BIOS,	"boot loader" },
	{ T_MBOOT,	"MEECHO, kernel" },
	{ T_MROOT,	"MEECHO, system" },
	{ "e3c9e316-0b5c-4db8-817d-f92df00215ae", "Windows, reserved" },
	{ "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "Windows or data" },
	{ "de94bba4-06d1-4d40-a16a-bfd50179d6ac", "Windows, recovery" },
	{ "0fc63daf-8483-4772-8e79-3d69d8477de4", "Linux" },
	{ "4f68bce3-e8cd-4db1-96e7-fbcaf984b709", "Linux" },
	{ "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", "Linux, swap" },
	{ "e6d6d379-f507-44c2-a23c-238f2a3df928", "Linux, LVM" },
	{ "7c3457ef-0000-11aa-aa11-00306543ecac", "Apple" },
};

static void
usage(void)
{
	fprintf(stderr, "usage: %s list | show disk | check disk | "
	    "write disk |\n    inodes partition | find id\n", getprogname());
	exit(2);
}

static uint32_t
crc32(const void *data, size_t n)
{
	const uint8_t *p = data;
	uint32_t crc = ~0U;
	int i;

	while (n-- > 0) {
		crc ^= *p++;
		for (i = 0; i < 8; i++)
			crc = (crc >> 1) ^ (0xedb88320 & -(crc & 1));
	}
	return ~crc;
}

/* A number as people write it, the first three groups of it backwards. */
static const uint8_t guid_order[16] =
    { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };

static const char *
guid_text(const uint8_t *id)
{
	static char text[40];
	char *p = text;
	int i;

	for (i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			*p++ = '-';
		p += snprintf(p, 3, "%02x", id[guid_order[i]]);
	}
	return text;
}

static void
guid_parse(const char *text, uint8_t *id)
{
	unsigned int v;
	int i;

	for (i = 0; i < 16; i++) {
		if (*text == '-')
			text++;
		if (sscanf(text, "%2x", &v) != 1)
			errx(2, "not a partition number");
		id[guid_order[i]] = v;
		text += 2;
	}
}

/* Read or write all of it; no is an answer, half is not. */
static int
get(const struct disk *d, uint64_t at, void *buf, size_t n)
{
	return pread(d->fd, buf, n, (off_t)at) == (ssize_t)n;
}

static void
put(const struct disk *d, uint64_t at, const void *buf, size_t n)
{
	if (pwrite(d->fd, buf, n, (off_t)at) != (ssize_t)n)
		err(1, "%s: cannot write", d->name);
}

static int
read_table(struct disk *d, uint64_t where)
{
	uint8_t buf[MAX_BLOCK];
	struct header *h = &d->hdr;
	uint64_t blocks = d->bytes / d->block;
	uint32_t crc;
	size_t n;

	if (!get(d, where * d->block, buf, d->block))
		return 0;
	memcpy(h, buf, sizeof(*h));
	if (memcmp(h->sig, "EFI PART", 8) != 0 || h->self != where ||
	    h->size < sizeof(*h) || h->size > d->block)
		return 0;
	crc = h->crc;
	memset(buf + offsetof(struct header, crc), 0, sizeof(crc));
	if (crc32(buf, h->size) != crc)
		return 0;
	if (h->entry_size < sizeof(struct entry) || h->entry_size > 4096 ||
	    h->entries == 0 || h->entries > 1024 || h->table >= blocks)
		return 0;

	n = (size_t)h->entries * h->entry_size;
	if ((d->table = malloc(n)) == NULL)
		err(1, NULL);
	if (get(d, h->table * d->block, d->table, n) &&
	    crc32(d->table, n) == h->table_crc)
		return 1;
	free(d->table);
	d->table = NULL;
	return 0;
}

static int
disk_open(struct disk *d, const char *name, int flags)
{
	struct part_geom geom;
	int block;

	memset(d, 0, sizeof(*d));
	d->name = name;
	if ((d->fd = open(name, flags)) < 0)
		return 0;
	if (ioctl(d->fd, DIOCGETP, &geom) != 0 || geom.size == 0) {
		close(d->fd);
		errno = ENXIO;
		return 0;
	}
	d->bytes = geom.size;
	d->block = SECTOR;
	if (ioctl(d->fd, DIOCBLKSIZE, &block) == 0 && block >= SECTOR &&
	    block <= MAX_BLOCK)
		d->block = block;
	if (!read_table(d, 1))
		(void)read_table(d, d->bytes / d->block - 1);
	return 1;
}

static void
disk_close(struct disk *d)
{
	free(d->table);
	close(d->fd);
}

static const struct entry *
entry(const struct disk *d, unsigned int i)
{
	static const uint8_t unused[16];
	const struct entry *e;

	e = (const void *)(d->table + (size_t)i * d->hdr.entry_size);
	return memcmp(e->type, unused, sizeof(unused)) != 0 ? e : NULL;
}

/* The device names there can be: two controllers with eight disks each. */
#define NR_NAMES	16
static const char *
disk_name(int i)
{
	static char name[20];

	snprintf(name, sizeof(name), "/dev/c%dd%d", i / 8, i % 8);
	return name;
}

static int
list(void)
{
	struct disk d;
	int i, found = 0;

	for (i = 0; i < NR_NAMES; i++) {
		if (!disk_open(&d, disk_name(i), O_RDONLY))
			continue;
		printf("%s\n", d.name);
		found = 1;
		disk_close(&d);
	}
	return !found;
}

static int
find(const char *text)
{
	const struct entry *e;
	struct disk d;
	uint8_t id[16];
	unsigned int i;
	int n;

	guid_parse(text, id);
	for (n = 0; n < NR_NAMES; n++) {
		if (!disk_open(&d, disk_name(n), O_RDONLY))
			continue;
		/* The names libblockdriver has for the first twenty. */
		for (i = 0; d.table != NULL && i < d.hdr.entries && i < 20;
		    i++) {
			if ((e = entry(&d, i)) == NULL ||
			    memcmp(e->id, id, sizeof(id)) != 0)
				continue;
			if (i < 4)
				printf("%sp%u\n", d.name, i);
			else
				printf("%sp%us%u\n", d.name, (i - 4) / 4,
				    (i - 4) % 4);
			return 0;
		}
		disk_close(&d);
	}
	return 1;
}

/* As disks are sold: in powers of ten. */
static const char *
size_text(uint64_t bytes)
{
	static char text[24];
	const char *unit = "MB";
	uint64_t tenths = bytes / 100000;

	if (tenths >= 10000) {
		tenths /= 1000;
		unit = "GB";
	}
	if (tenths >= 10000) {
		tenths /= 1000;
		unit = "TB";
	}
	if (tenths < 100)
		snprintf(text, sizeof(text), "%u.%u %s",
		    (unsigned int)tenths / 10, (unsigned int)tenths % 10, unit);
	else
		snprintf(text, sizeof(text), "%u %s",
		    (unsigned int)tenths / 10, unit);
	return text;
}

/* What the first blocks of a partition, or of a disk without any, say. */
static const char *
contents(const struct disk *d, uint64_t at)
{
	uint8_t b[4096];

	if (!get(d, at, b, sizeof(b)))
		return NULL;
	if (memcmp(b + 3, "NTFS    ", 8) == 0)
		return "Windows (NTFS)";
	if (memcmp(b + 3, "-FVE-FS-", 8) == 0)
		return "Windows (BitLocker)";
	if (memcmp(b + 3, "EXFAT   ", 8) == 0)
		return "files (exFAT)";
	if (memcmp(b + 82, "FAT32", 5) == 0 || memcmp(b + 54, "FAT1", 4) == 0)
		return "files (FAT)";
	if (b[1080] == 0x53 && b[1081] == 0xef)
		return "Linux (ext)";
	if (memcmp(b, "LUKS", 4) == 0)
		return "Linux (encrypted)";
	return NULL;
}

static void
show_part(const struct disk *d, unsigned int n, uint64_t first, uint64_t count,
    const char *type)
{
	const char *what = contents(d, first * d->block);

	/* An EFI partition is a FAT one; the type says more. */
	if (what == NULL || (type != NULL && strstr(type, "EFI") != NULL))
		what = type != NULL ? type : "unknown";
	printf("     %u: %s, %s\n", n, size_text(count * d->block), what);
}

static int
show(const char *name)
{
	const struct entry *e;
	const char *what;
	struct disk d;
	uint8_t mbr[SECTOR];
	uint32_t first, count;
	unsigned int i, k, found = 0;

	if (!disk_open(&d, name, O_RDONLY))
		err(1, "%s", name);
	printf("%s, %s\n", d.name, size_text(d.bytes));
	if (d.table != NULL) {
		for (i = 0; i < d.hdr.entries; i++) {
			if ((e = entry(&d, i)) == NULL || e->last < e->first)
				continue;
			what = NULL;
			for (k = 0; k < sizeof(types) / sizeof(types[0]); k++)
				if (!strcmp(types[k].type, guid_text(e->type)))
					what = types[k].what;
			show_part(&d, i + 1, e->first, e->last - e->first + 1,
			    what);
			found = 1;
		}
	} else if (get(&d, 0, mbr, sizeof(mbr)) && mbr[510] == 0x55 &&
	    mbr[511] == 0xaa && contents(&d, 0) == NULL) {
		for (i = 0; i < 4; i++) {
			memcpy(&first, mbr + 446 + i * 16 + 8, 4);
			memcpy(&count, mbr + 446 + i * 16 + 12, 4);
			k = mbr[446 + i * 16 + 4];
			if (k == 0 || count == 0)
				continue;
			show_part(&d, i + 1, first, count,
			    k == 0x83 ? "Linux" : k == 0x82 ? "Linux, swap" :
			    k == 0x81 ? "MEECHO or MINIX" :
			    k == 5 || k == 15 ? "more partitions" : NULL);
			found = 1;
		}
	}
	if (!found)
		printf("     no partitions%s%s\n",
		    contents(&d, 0) != NULL ? "; " : "",
		    contents(&d, 0) != NULL ? contents(&d, 0) : "");
	disk_close(&d);
	return 0;
}

/* Open a disk to be written to, or end with the reason why not. */
static void
open_target(struct disk *d, const char *name)
{
	int count;

	if (!disk_open(d, name, O_RDWR)) {
		if (errno == EACCES || errno == EROFS)
			errx(1, "%s may only be read (disk_ro=1?)", name);
		err(1, "%s", name);
	}
	if (d->block != SECTOR)
		errx(1, "%s has blocks of %u bytes; only disks with blocks "
		    "of %d can be started from yet", name, d->block, SECTOR);
	if (d->bytes / SECTOR < MIN_DISK)
		errx(1, "%s is too small: 2 GB is the least", name);
	if (ioctl(d->fd, DIOCOPENCT, &count) == 0 && count > 1)
		errx(1, "%s is in use", name);
}

static int
check(const char *name)
{
	struct disk d;

	open_target(&d, name);
	disk_close(&d);
	return 0;
}

static void
new_guid(uint8_t *id)
{
	arc4random_buf(id, 16);
	id[7] = (id[7] & 0x0f) | 0x40;		/* made at random */
	id[8] = (id[8] & 0x3f) | 0x80;
}

static int
write_table(const char *name)
{
	static union {
		struct entry e[ENTRIES];
		uint8_t b[TABLE_SECTORS * SECTOR];
	} table;
	uint8_t buf[SECTOR];
	struct header h;
	struct disk d;
	uint64_t total, last, root_end;
	uint32_t n;
	unsigned int i, k;

	open_target(&d, name);
	total = d.bytes / SECTOR;
	last = total - TABLE_SECTORS - 2;	/* what partitions may use */
	root_end = (last + 1) / MIB * MIB;
	if (root_end - ROOT_START > MAX_ROOT)
		root_end = ROOT_START + MAX_ROOT;

	const struct {
		const char *type, *name;
		uint64_t start, end;
	} parts[4] = {
		{ T_BIOS,  "boot loader",	LOADER_START,	ESP_START },
		{ T_ESP,   "EFI system",	ESP_START,	BOOT_START },
		{ T_MBOOT, "MEECHO boot",	BOOT_START,	ROOT_START },
		{ T_MROOT, "MEECHO",		ROOT_START,	root_end },
	};
	for (i = 0; i < 4; i++) {
		guid_parse(parts[i].type, table.e[i].type);
		new_guid(table.e[i].id);
		table.e[i].first = parts[i].start;
		table.e[i].last = parts[i].end - 1;
		for (k = 0; parts[i].name[k] != '\0'; k++)
			table.e[i].name[k] = parts[i].name[k];
	}

	/* The old kind of table first, without the code a BIOS would run: a
	 * disk that is half done must not start.  Its one partition is the
	 * whole disk, for systems that know no GPT to keep off it.  The
	 * second is none - type 0, sector 0 - but is marked active: there are
	 * BIOSes that start no disk without the mark, and UEFI wants it off
	 * the first.
	 */
	memset(buf, 0, sizeof(buf));
	buf[446 + 2] = 2;			/* cylinder 0, head 0, ... */
	buf[446 + 4] = 0xee;
	memset(buf + 446 + 5, 0xff, 3);
	n = 1;
	memcpy(buf + 446 + 8, &n, 4);
	n = total - 1 > 0xffffffff ? 0xffffffff : (uint32_t)(total - 1);
	memcpy(buf + 446 + 12, &n, 4);
	buf[446 + 16] = 0x80;
	n = 1;
	memcpy(buf + 446 + 16 + 12, &n, 4);
	buf[510] = 0x55;
	buf[511] = 0xaa;
	put(&d, 0, buf, sizeof(buf));

	memset(&h, 0, sizeof(h));
	memcpy(h.sig, "EFI PART", 8);
	h.revision = 0x10000;
	h.size = sizeof(h);
	h.first = TABLE_SECTORS + 2;
	h.last = last;
	new_guid(h.disk);
	h.entries = ENTRIES;
	h.entry_size = ENTRY_SIZE;
	h.table_crc = crc32(table.b, sizeof(table.b));

	/* The spare at the end of the disk, then the one that counts. */
	for (i = 0; i < 2; i++) {
		h.self = i == 0 ? total - 1 : 1;
		h.other = i == 0 ? 1 : total - 1;
		h.table = i == 0 ? last + 1 : 2;
		h.crc = 0;
		h.crc = crc32(&h, sizeof(h));
		memset(buf, 0, sizeof(buf));
		memcpy(buf, &h, sizeof(h));
		put(&d, h.table * SECTOR, table.b, sizeof(table.b));
		put(&d, h.self * SECTOR, buf, sizeof(buf));
	}
	if (fsync(d.fd) != 0)
		err(1, "%s", name);
	sync();
	/* Not every driver has a cache to empty. */
	(void)ioctl(d.fd, DIOCFLUSH);
	disk_close(&d);

	/* Read back what the disk has now, not what was meant. */
	if (!disk_open(&d, name, O_RDONLY) || d.table == NULL ||
	    d.hdr.self != 1 ||
	    memcmp(d.table, table.b, sizeof(table.b)) != 0)
		errx(1, "%s did not keep the new partition table", name);
	disk_close(&d);
	printf("%s\n", guid_text(table.e[3].id));
	return 0;
}

/* How many files a root of this size gets: one for every 16 KB, and no more
 * than two million.  mkfs.mfs(1) would give a large disk so many that writing
 * them all out as free took longer than the rest of the installation.
 */
static int
inodes(const char *name)
{
	struct disk d;
	uint64_t n;

	if (!disk_open(&d, name, O_RDONLY))
		err(1, "%s", name);
	n = d.bytes / 16384;
	printf("%u\n", n > 2097152 ? 2097152 : (unsigned int)(n & ~31ULL));
	disk_close(&d);
	return 0;
}

int
main(int argc, char **argv)
{
	setprogname(argv[0]);

	if (argc == 2 && !strcmp(argv[1], "list"))
		return list();
	if (argc != 3)
		usage();
	if (!strcmp(argv[1], "find"))
		return find(argv[2]);
	if (!strcmp(argv[1], "show"))
		return show(argv[2]);
	if (!strcmp(argv[1], "check"))
		return check(argv[2]);
	if (!strcmp(argv[1], "inodes"))
		return inodes(argv[2]);
	if (!strcmp(argv[1], "write"))
		return write_table(argv[2]);
	usage();
}
