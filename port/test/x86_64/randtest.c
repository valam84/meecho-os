/*
 * /dev/random on a PC: it answers at once after the boot, and what it gives
 * is not obviously wrong.  These measures can only reject; what the pool is
 * worth follows from what goes into it (minix/drivers/system/random).
 *
 *	qemu-run.py -c "kmsg | grep random:" randtest.c
 *	QEMU_CPU=max,-rdrand qemu-run.py randtest.c	(an older processor)
 */
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define N	(64 * 1024)

int main(void)
{
	static unsigned char b[N], c[N];
	double chi = 0, e = N / 256.0;
	int n[256] = { 0 }, ones = 0, i, fd;

	if ((fd = open("/dev/random", O_RDONLY)) < 0)
		err(1, "/dev/random");
	if (read(fd, b, N) != N)
		err(1, "read");
	if (read(fd, c, N) != N)
		err(1, "read");
	for (i = 0; i < N; i++) {
		n[b[i]]++;
		ones += __builtin_popcount(b[i]);
	}
	for (i = 0; i < 256; i++)
		chi += (n[i] - e) * (n[i] - e) / e;
	printf("ones %.4f, chi-square %.0f (255 +- 23), first %02x%02x%02x%02x\n",
	    ones / (N * 8.0), chi, b[0], b[1], b[2], b[3]);
	if (chi > 370 || chi < 160 || ones < N * 4 * .99 ||
	    ones > N * 4 * 1.01 || !memcmp(b, c, N))
		errx(1, "this is not random");
	printf("random ok\n");
	return 0;
}
