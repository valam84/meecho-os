/*	sys/ioc_disk.h - Disk ioctl() command codes.	Author: Kees J. Bot
 *								23 Nov 2002
 *
 */

#ifndef _S_I_DISK_H
#define _S_I_DISK_H

#include <minix/ioctl.h>
#include <stdint.h>

/* DIOCDISCARD: a byte range of the device nobody will read again. */
struct disk_discard {
	uint64_t dd_pos;
	uint64_t dd_len;
};

#define DIOCSETP	_IOW('d', 3, struct part_geom)
#define DIOCGETP	_IOR('d', 4, struct part_geom)
#define DIOCEJECT	_IO ('d', 5)
#define DIOCTIMEOUT	_IOWR('d', 6, int)
#define DIOCOPENCT	_IOR('d', 7, int)
#define DIOCFLUSH	_IO ('d', 8)
#define DIOCSETWC	_IOW('d', 9, int)
#define DIOCGETWC	_IOR('d', 10, int)
#define DIOCDISCARD	_IOW('d', 11, struct disk_discard)
/* The bytes in a block of the device, by which partition tables count.  A
 * driver that does not answer has blocks of 512 bytes.
 */
#define DIOCBLKSIZE	_IOR('d', 12, int)

#endif /* _S_I_DISK_H */
