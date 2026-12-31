/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RTL8723BE_IO_H
#define RTL8723BE_IO_H

#include "rtl.h"

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define R8(r) d->read((r), 1)
#define R32(r) d->read((r), 4)
#define W8(r,v) d->write((r), 1, (v))
#define W16(r,v) d->write((r), 2, (v))
#define W32(r,v) d->write((r), 4, (v))
#define UPDATE8(r,clr,set) W8(r, (R8(r) & ~(clr)) | (set))
#define UPDATE32(r,clr,set) W32(r, (R32(r) & ~(clr)) | (set))

static inline void
rtl_rf_write(struct rtl *d, unsigned r, uint32_t v)
{
	W32(0x840, r << 20 | (v & 0xfffff));
	d->delay(1);
}

int rtl_radio_setup(struct rtl *, uint8_t);
void rtl_radio_release(struct rtl *);

#endif
