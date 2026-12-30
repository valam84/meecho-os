#ifndef _X86_64_DIRECT_UTILS_H
#define _X86_64_DIRECT_UTILS_H

#include "kernel/kernel.h"

/* Output that needs nothing of the kernel but its console. */
void direct_cls(void);
void direct_print(const char *);
void direct_print_char(char);
int direct_read_char(unsigned char *);

#endif
