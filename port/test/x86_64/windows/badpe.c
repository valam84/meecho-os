/*
 * Damaged Windows programs: every 32-bit word of the headers of a sound one
 * is replaced by values that hurt, one at a time, and the file is cut short.
 * winrun may refuse it or start it; it must not crash or hang before that.
 *
 *	badpe program.exe [step]
 */
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned char *good, *bad;
static size_t size;
static int runs, refused, started, failed;

static void
attempt(size_t n, const char *what, size_t at, unsigned value)
{
	char out[8192];
	int fd, status, i;
	ssize_t k;
	pid_t pid;

	fd = open("bad.exe", O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd < 0 || write(fd, bad, n) != (ssize_t)n)
		perror("bad.exe"), exit(1);
	close(fd);
	fflush(stdout);
	if ((pid = fork()) == 0) {
		alarm(20);
		fd = open("bad.out", O_RDWR | O_CREAT | O_TRUNC, 0644);
		dup2(fd, 1);
		dup2(fd, 2);
		fd = open("/dev/null", O_RDONLY);
		dup2(fd, 0);
		execl("/usr/bin/winrun", "winrun", "-t", "bad.exe", NULL);
		_exit(99);
	}
	waitpid(pid, &status, 0);
	/* One that started may crash on its own; two thousand of its dumps
	 * would fill the disk. */
	sprintf(out, "core.%d", (int)pid);
	unlink(out);
	fd = open("bad.out", O_RDONLY);
	for (i = 0; (k = read(fd, out + i, sizeof(out) - 1 - i)) > 0; )
		i += k;
	out[i] = '\0';
	close(fd);
	runs++;
	if (strstr(out, "winrun: starts") != NULL)
		started++;
	else if (WIFEXITED(status) && WEXITSTATUS(status) == 126)
		refused++;
	else {
		failed++;
		printf("%s at %#zx, %#x: status %#x\n%s", what, at, value,
		    status, out);
	}
}

int
main(int argc, char **argv)
{
	static const unsigned hurts[] = { 0, 1, 0x1000, 0x7fffffff, 0xfffff000,
	    0xffffffff };
	size_t at, step = argc > 2 ? atoi(argv[2]) : 4, i, headers;
	int fd = open(argv[1], O_RDONLY);

	size = lseek(fd, 0, SEEK_END);
	good = malloc(size);
	bad = malloc(size);
	if (pread(fd, good, size, 0) != (ssize_t)size)
		perror(argv[1]), exit(1);
	memcpy(&i, good + 0x3c, 4);
	headers = *(unsigned *)(good + (unsigned)i + 24 + 60);
	for (at = 0; at < headers && at < size; at += step)
		for (i = 0; i < sizeof(hurts) / sizeof(hurts[0]); i++) {
			memcpy(bad, good, size);
			memcpy(bad + at, &hurts[i], 4);
			if (memcmp(bad, good, size) != 0)
				attempt(size, "word", at, hurts[i]);
		}
	memcpy(bad, good, size);
	for (at = 0; at < size; at += size / 60 + 1)
		attempt(at, "cut", at, 0);
	/* The words of the import and relocation sections. */
	for (at = headers; at < size; at += 512 + 4 * (at / 512 % 64))
		for (i = 0; i < sizeof(hurts) / sizeof(hurts[0]); i++) {
			memcpy(bad, good, size);
			memcpy(bad + at, &hurts[i], 4);
			attempt(size, "data", at, hurts[i]);
		}
	unlink("bad.exe");
	unlink("bad.out");
	printf("%d files: %d refused, %d started, %d failed\n", runs, refused,
	    started, failed);
	return failed != 0;
}
