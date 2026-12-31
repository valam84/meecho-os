#include <sys/cdefs.h>
#include "namespace.h"
#include <lib.h>

#include <string.h>
#include <unistd.h>

#ifdef _REENTRANT
/* The fork() that programs call is in lib/libc/gen/pthread_atfork.c. */
pid_t __fork(void);

pid_t __fork(void)
#else
#ifdef __weak_alias
__weak_alias(fork, _fork)
#endif

pid_t fork(void)
#endif
{
  message m;

  memset(&m, 0, sizeof(m));
  return(_syscall(PM_PROC_NR, PM_FORK, &m));
}
