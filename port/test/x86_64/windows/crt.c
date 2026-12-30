/*
 * The C library of winrun, seen from a Windows program.  Everything printed
 * is the same on Windows; run.py compares it with expected/crt.txt.
 */
#include <ctype.h>
#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <wchar.h>

static int by_int(const void *a, const void *b)
{ return *(const int *)a - *(const int *)b; }

static void bye(void) { printf("atexit\n"); }
static void bye2(void) { printf("atexit, the later one first\n"); }
static jmp_buf env;
static volatile double keep;
static void on_signal(int s) { printf("signal %d\n", s); }

static void
jump(int n)
{
	keep = n + 1.5;
	if (n > 0)
		jump(n - 1);
	else
		longjmp(env, 42);
}

static void
numbers(void)
{
	char *end;
	unsigned u;
	int i, n, a[] = { 5, 3, 9, 1, 7 }, key = 7;
	long long ll;
	double d;
	char s[20], t[20];

	printf("[%5d|%-5d|%05d|%+d|% d|%x|%#X|%o]\n", 42, 42, 42, 42, 42, 255,
	    255, 8);
	printf("[%lld|%llx|%zu|%hd|%hhu]\n",
	    5000000000LL, 0xdeadbeefcafeULL, (size_t)7, 70000, 300);
	printf("[%f|%.3f|%10.2f|%-10.2f|%e|%g|%g|%G]\n", 3.5, 2.0 / 3, 1234.567,
	    1.5, 12345.678, 0.0001, 1e20, 1e-10);
	printf("[%s|%10s|%-10s|%.2s|%c|%%|%*d|%.*f]\n", "abc", "right", "left",
	    "cut", 'z', 6, 7, 2, 3.14159);
	printf("[%ld|%lu|%ls]\n", -1L, ULONG_MAX, L"wide");
	wprintf(L"[%ls|%d]\n", L"wprintf", 5);
	n = snprintf(s, 5, "%s", "123456789");
	printf("snprintf %d %s\n", n, s);
	n = _snprintf(s, 9, "%s", "123456789");
	printf("_snprintf %d %.9s\n", n, s);

	errno = 0;
	i = strtol("99999999999", &end, 10);
	printf("strtol %d errno %d rest '%s'\n", i, errno, end);
	i = strtol("-0x1Fz", &end, 0);
	printf("strtol %d rest '%s'\n", i, end);
	u = strtoul("4294967295", NULL, 10);
	printf("strtoul %u, long has %d bytes\n", u, (int)sizeof(long));
	printf("atoi %d, strtod %.4f\n", atoi(" 12x"), strtod("1e3kg", &end));
	printf("scan %d", sscanf("12 abc 3.5 ff", "%d %s %lf %x", &i, s, &d,
	    &u));
	printf(" %d %s %.1f %u\n", i, s, d, u);
	printf("scan %d", sscanf("9000000000 [a-b] 7", "%lld [%[^]]] %n", &ll,
	    t, &n));
	printf(" %lld %s %d\n", ll, t, n);
	printf("%s %s %s\n", _itoa(-255, s, 10), _itoa(255, t, 16),
	    _ultoa(7, t + 10, 2));

	qsort(a, 5, sizeof(int), by_int);
	for (i = 0; i < 5; i++)
		printf("%d ", a[i]);
	printf("found at %d\n",
	    (int)((int *)bsearch(&key, a, 5, sizeof(int), by_int) - a));
	srand(1);
	printf("rand %d %d", rand(), rand());
	srand(7);
	printf(" %d\n", rand());
	printf("%.6f %.6f %.6f %.6f\n", sin(1), pow(2, 0.5), fmod(7.5, 2),
	    atan2(1, -1));
}

static void
strings(void)
{
	char b[64], *p;
	wchar_t w[32];
	int n;

	strcpy(b, "one,two;three");
	for (p = strtok(b, ",;"); p != NULL; p = strtok(NULL, ",;"))
		printf("<%s>", p);
	printf("\n%d %d %d\n", _stricmp("Hello", "hELLO"),
	    _strnicmp("abcX", "ABCy", 3), strcmp("a", "b") < 0);
	strcpy(b, "MiXed");
	printf("%s ", _strupr(b));
	printf("%s\n", _strlwr(b));
	printf("%d %d %d %d\n", !!isalpha('x'), !!isdigit('x'), !!isspace('\t'),
	    toupper('q'));
	n = mbstowcs(w, "plain", 32);
	printf("%d %d %ls %d\n", n, (int)wcslen(w), w, (int)sizeof(wchar_t));
	printf("%d %d\n", wcscmp(L"a", L"b") < 0, (int)wcstol(L"77", NULL, 8));
	printf("%s|", strerror(ENOENT));
	printf("%s\n", strerror(EEXIST));
	printf("%s\n", setlocale(LC_ALL, NULL));
	_putenv("WINTEST=a value");
	printf("%s", getenv("wintest"));
	_putenv("WINTEST=");
	printf(" %d\n", getenv("WINTEST") == NULL);
}

static void
files(void)
{
	char b[64];
	FILE *f = fopen("crt.tmp", "wb");
	struct _stat st;
	int fd, n;

	fputs("line 1\r\nline 2\r\n", f);
	printf("at %ld", ftell(f));
	fclose(f);
	f = fopen("crt.tmp", "r");
	fgets(b, sizeof(b), f);
	printf(" %d '%.6s' ", (int)strlen(b), b);
	printf("%c", getc(f));
	ungetc('L', f);
	printf("%d", fscanf(f, "%s %d", b, &n));
	printf(" %s %d", b, n);
	getc(f);
	n = getc(f);
	printf(" %d %d\n", n, !!feof(f));
	fseek(f, 5, SEEK_SET);
	printf("%d\n", getc(f));
	fclose(f);
	f = fopen("crt.tmp", "rb");
	printf("%d\n", (int)fread(b, 1, 64, f));
	fclose(f);
	fd = _open("CRT.TMP", _O_RDWR | _O_BINARY);
	printf("%d", (int)_lseek(fd, -3, SEEK_END));
	printf(" %d", (int)_filelength(fd));
	n = _read(fd, b, 10);
	printf(" %d %d %d\n", n, b[0], b[1]);
	_close(fd);
	_stat("crt.tmp", &st);
	printf("%d %d\n", (int)st.st_size, !!(st.st_mode & _S_IFREG));
	fd = _open("crt.tmp", _O_CREAT | _O_EXCL | _O_WRONLY, _S_IWRITE);
	printf("%d %d\n", fd, errno);
	_mkdir("crtdir");
	n = _mkdir("crtdir");
	printf("%d %d\n", n, errno);
	_chdir("crtdir");
	_getcwd(b, sizeof(b));
	printf("%s\n", strrchr(b, '\\'));
	printf("%d\n", _access("..\\crt.tmp", 0));
	_chdir("..");
	printf("%d", _rmdir("crtdir"));
	printf("%d", remove("crt.tmp"));
	n = remove("crt.tmp");
	printf(" %d %d\n", n, errno);
	f = fopen("no\\such\\file", "r");
	printf("%d %d\n", f == NULL, errno);
	/* A pipe to a command, and its output line by line. */
	f = _popen("echo piped", "r");
	b[0] = '\0';
	fgets(b, sizeof(b), f);
	n = _pclose(f);
	printf("%.5s %d\n", b, n);
	printf("%d\n", system("exit 3"));
}

static void
times(void)
{
	time_t t = 1000000000;
	struct tm tm = *gmtime(&t);
	char b[64];

	strftime(b, sizeof(b), "%Y-%m-%d %H:%M:%S %j %a", &tm);
	printf("%s %d\n", b, (int)sizeof(struct tm));
	tm.tm_mday += 40;
	printf("%lld\n", (long long)_mkgmtime(&tm));
	printf("%d\n", time(NULL) > 1700000000 && clock() < 60000);
}

int
main(int argc, char **argv)
{
	int r;

	atexit(bye);
	atexit(bye2);
	numbers();
	strings();
	files();
	times();
	if ((r = setjmp(env)) == 0)
		jump(5);
	printf("longjmp %d %.1f\n", r, keep);
	signal(SIGTERM, on_signal);
	raise(SIGTERM);
	fprintf(stderr, "to the error output\n");
	return 9;
}
