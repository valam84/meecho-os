/* Processes: command lines, handles and environments that reach a child. */
#include <windows.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int bad, seen;
#define CHECK(x) do { seen++; if (!(x)) { bad++;			\
	printf("line %d: %s; error %lu\n", __LINE__, #x, GetLastError()); } } while (0)

static int
child(int argc, char **argv)
{
	int i;

	if (!strcmp(argv[2], "args")) {
		for (i = 3; i < argc; i++)
			printf("<%s>", argv[i]);
		return argc;
	}
	if (!strcmp(argv[2], "read")) {
		FILE *f = fopen(argv[3], "r");

		puts(f != NULL ? "opened" : "refused");
		return 0;
	}
	if (!strcmp(argv[2], "env")) {
		printf("%s %s", getenv("GIVEN") ? getenv("GIVEN") : "-",
		    getenv("PATH") ? "path" : "-");
		return 0;
	}
	if (!strcmp(argv[2], "cat")) {
		while ((i = getchar()) != EOF)
			putchar(i == 'a' ? 'A' : i);
		return 0;
	}
	if (!strcmp(argv[2], "write")) {	/* to a handle by number */
		DWORD n;

		return !WriteFile((HANDLE)(ULONG_PTR)_strtoui64(argv[3], NULL,
		    10), "through a handle", 16, &n, NULL);
	}
	if (!strcmp(argv[2], "share")) {	/* and into shared memory */
		char *p = MapViewOfFile((HANDLE)(ULONG_PTR)_strtoui64(argv[3],
		    NULL, 10), FILE_MAP_WRITE, 0, 0, 0);

		return p == NULL || strcmp(p, "ping") ? 1 :
		    (strcpy(p, "pong"), 0);
	}
	if (!strcmp(argv[2], "sleep"))
		Sleep(60000);
	return atoi(argv[2]);
}

/* Run a command line; its output comes back in out. */
static DWORD
run(const char *line, const char *in, char *out, void *env)
{
	SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
	STARTUPINFOA si = { sizeof(si) };
	PROCESS_INFORMATION pi;
	HANDLE r, w, r2, w2;
	DWORD n, status = 12345;
	char *copy = _strdup(line);
	size_t k = 0;

	CreatePipe(&r, &w, &sa, 0);
	CreatePipe(&r2, &w2, &sa, 0);
	SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(w2, HANDLE_FLAG_INHERIT, 0);
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = r2, si.hStdOutput = w;
	si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
	CHECK(CreateProcessA(NULL, copy, NULL, NULL, TRUE, 0, env, NULL, &si,
	    &pi));
	CloseHandle(w), CloseHandle(r2);
	WriteFile(w2, in, strlen(in), &n, NULL);
	CloseHandle(w2);
	while (ReadFile(r, out + k, 500 - k, &n, NULL) && n > 0)
		k += n;
	out[k] = '\0';
	CloseHandle(r);
	CHECK(WaitForSingleObject(pi.hProcess, 20000) == WAIT_OBJECT_0);
	CHECK(GetExitCodeProcess(pi.hProcess, &status));
	CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
	free(copy);
	return status;
}

int
main(int argc, char **argv)
{
	char out[600], line[600], me[MAX_PATH], *p, *p2;
	STARTUPINFOA si = { sizeof(si) };
	PROCESS_INFORMATION pi;
	SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
	HANDLE r, w;
	DWORD n;

	if (argc > 2 && !strcmp(argv[1], "child"))
		return child(argc, argv);

	GetModuleFileNameA(NULL, me, sizeof(me));
	setvbuf(stdout, NULL, _IONBF, 0);

	/* The rules for quotes and backslashes. */
	sprintf(line, "\"%s\" child args plain \"two words\" a\\\\b "
	    "\"a\\\\b c\\\\\" d\\\"e \"\" \"x\"\"y\" f\\\\\\\"g *.none", me);
	CHECK(run(line, "", out, NULL) == 12);
	CHECK(!strcmp(out, "<plain><two words><a\\\\b><a\\\\b c\\><d\"e><>"
	    "<x\"y><f\\\"g><*.none>"));
	printf("%s\n", out);

	sprintf(line, "\"%s\" child cat", me);
	CHECK(run(line, "banana", out, NULL) == 0 && !strcmp(out, "bAnAnA"));
	sprintf(line, "\"%s\" child env", me);
	CHECK(run(line, "", out, "GIVEN=yes\0Z=1\0") == 0 &&
	    !strcmp(out, "yes -"));
	SetEnvironmentVariableA("GIVEN", "mine");
	CHECK(run(line, "", out, NULL) == 0 && !strcmp(out, "mine path"));

	/* Exit codes, also one that has no low byte. */
	sprintf(line, "\"%s\" child 200", me);
	CHECK(run(line, "", out, NULL) == 200);
	sprintf(line, "\"%s\" child 256", me);
	CHECK(run(line, "", out, NULL) != 0);

	/* A handle the child gets by its number. */
	CreatePipe(&r, &w, &sa, 0);
	sprintf(line, "\"%s\" child write %llu", me,
	    (unsigned long long)(ULONG_PTR)w);
	CHECK(CreateProcessA(me, line, NULL, NULL, TRUE, 0, NULL, NULL, &si,
	    &pi));
	CloseHandle(w);
	CHECK(ReadFile(r, out, 100, &n, NULL) && n == 16 &&
	    !memcmp(out, "through a handle", 16));
	CHECK(!ReadFile(r, out, 100, &n, NULL) &&
	    GetLastError() == ERROR_BROKEN_PIPE);
	WaitForSingleObject(pi.hProcess, INFINITE);
	CHECK(GetExitCodeProcess(pi.hProcess, &n) && n == 0);

	r = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
	    5000, NULL);
	p = MapViewOfFile(r, FILE_MAP_WRITE, 0, 0, 0);
	p2 = MapViewOfFile(r, FILE_MAP_READ, 0, 0, 0);
	CHECK(p != NULL && p2 != NULL && p[4999] == 0);
	strcpy(p, "ping");
	CHECK(!strcmp(p2, "ping"));
	sprintf(line, "%llu", (unsigned long long)(ULONG_PTR)r);
	CHECK(_spawnl(_P_WAIT, me, "process", "child", "share", line, NULL) ==
	    0);
	CHECK(!strcmp(p2, "pong"));

	/* One that has to be ended. */
	sprintf(line, "\"%s\" child sleep", me);
	CHECK(CreateProcessA(NULL, line, NULL, NULL, FALSE, 0, NULL, NULL, &si,
	    &pi));
	CHECK(WaitForSingleObject(pi.hProcess, 100) == WAIT_TIMEOUT);
	CHECK(GetExitCodeProcess(pi.hProcess, &n) && n == STILL_ACTIVE);
	CHECK(TerminateProcess(pi.hProcess, 5));
	CHECK(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0);

	CHECK(!CreateProcessA(NULL, strcpy(line, "no-such-program"), NULL, NULL,
	    FALSE, 0, NULL, NULL, &si, &pi) &&
	    GetLastError() == ERROR_FILE_NOT_FOUND);
	CHECK(_spawnl(_P_WAIT, me, "process", "child", "33", NULL) == 33);

	printf("%d checks, %d failed\n", seen, bad);
	if (bad == 0)
		_execl(me, "process", "child", "44", NULL);
	return 1;
}
