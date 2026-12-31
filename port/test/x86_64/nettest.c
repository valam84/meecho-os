/*
 * The guest's half of qemu-net.py: take so many bytes from a server and give
 * them back.  The server's bytes follow from their position, so a lost,
 * repeated or damaged piece is seen on either side.
 *
 *	nettest address port megabytes
 */
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define BYTE(i)	((unsigned char)((i) ^ ((i) >> 8) * 7 ^ ((i) >> 16) * 13))

static double now(void)
{
	struct timeval t;

	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

int main(int argc, char **argv)
{
	static unsigned char buf[65536];
	struct sockaddr_in a = { .sin_family = AF_INET };
	size_t i, total, want;
	ssize_t n, k;
	double t;
	int s;

	if (argc != 4)
		errx(2, "usage: nettest address port megabytes");
	a.sin_port = htons(atoi(argv[2]));
	a.sin_addr.s_addr = inet_addr(argv[1]);
	want = (size_t)atoi(argv[3]) << 20;
	if ((s = socket(AF_INET, SOCK_STREAM, 0)) < 0 ||
	    connect(s, (struct sockaddr *)&a, sizeof(a)) < 0)
		err(1, "connect");

	t = now();
	for (total = 0; total < want; total += n) {
		if ((n = read(s, buf, sizeof(buf))) <= 0)
			err(1, "read at %zu", total);
		for (k = 0; k < n; k++)
			if (buf[k] != BYTE(total + k))
				errx(1, "wrong byte at %zu", total + k);
	}
	printf("in %.1f MB/s\n", want / 1e6 / (now() - t));

	t = now();
	for (total = 0; total < want; total += n) {
		for (i = 0; i < sizeof(buf); i++)
			buf[i] = BYTE(total + i);
		if ((n = write(s, buf, want - total < sizeof(buf) ?
		    want - total : sizeof(buf))) <= 0)
			err(1, "write at %zu", total);
	}
	/* The server's word that all of it came, and whole. */
	if (read(s, buf, 1) != 1 || buf[0] != 'k')
		errx(1, "the server saw something else");
	printf("out %.1f MB/s\nnet ok\n", want / 1e6 / (now() - t));
	return 0;
}
