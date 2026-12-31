/*
 * Threads as Windows programs have them.  Counts its own failures; the same
 * program says "0 failed" under Wine and on Windows.
 */
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <process.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { failed++;			\
	printf("line %d: %s (error %lu)\n", __LINE__, #x, GetLastError()); } } while (0)

static DWORD WINAPI times_two(void *p) { return (DWORD)(intptr_t)p * 2; }
static DWORD WINAPI leaves(void *p) { ExitThread(77); }

static void
begin_and_end(void)
{
	HANDLE h[8], me;
	DWORD id, code, i;

	h[0] = CreateThread(NULL, 0, times_two, (void *)21, 0, &id);
	CHECK(h[0] != NULL && id != 0 && id != GetCurrentThreadId());
	CHECK(GetThreadId(h[0]) == id);
	CHECK(WaitForSingleObject(h[0], INFINITE) == WAIT_OBJECT_0);
	CHECK(GetExitCodeThread(h[0], &code) && code == 42);
	CHECK(WaitForSingleObject(h[0], 0) == WAIT_OBJECT_0);
	CHECK(CloseHandle(h[0]));
	h[0] = CreateThread(NULL, 0, leaves, NULL, CREATE_SUSPENDED, NULL);
	CHECK(WaitForSingleObject(h[0], 50) == WAIT_TIMEOUT);
	CHECK(GetExitCodeThread(h[0], &code) && code == STILL_ACTIVE);
	CHECK(ResumeThread(h[0]) == 1);
	CHECK(WaitForSingleObject(h[0], INFINITE) == 0);
	CHECK(GetExitCodeThread(h[0], &code) && code == 77);
	CloseHandle(h[0]);
	for (i = 0; i < 8; i++)
		h[i] = CreateThread(NULL, 65536, times_two, (void *)(intptr_t)i, 0, NULL);
	CHECK(WaitForMultipleObjects(8, h, TRUE, INFINITE) == 0);
	for (i = 0; i < 8; i++) {
		CHECK(GetExitCodeThread(h[i], &code) && code == i * 2);
		CloseHandle(h[i]);
	}
	CHECK(DuplicateHandle(GetCurrentProcess(), GetCurrentThread(),
	    GetCurrentProcess(), &me, 0, FALSE, DUPLICATE_SAME_ACCESS));
	CHECK(GetThreadId(me) == GetCurrentThreadId());
	CHECK(WaitForSingleObject(me, 0) == WAIT_TIMEOUT);
	CloseHandle(me);
}

/* ---- locks ---- */

static CRITICAL_SECTION cs;
static SRWLOCK srw = SRWLOCK_INIT;
static CONDITION_VARIABLE cv = CONDITION_VARIABLE_INIT;
static long plain, readers;
static volatile LONG at_once;
static int turn;

static unsigned __stdcall
count(void *p)
{
	int i;

	for (i = 0; i < 20000; i++) {
		EnterCriticalSection(&cs);
		EnterCriticalSection(&cs);
		plain++;
		LeaveCriticalSection(&cs);
		LeaveCriticalSection(&cs);
		if (i % 4 == 0) {
			AcquireSRWLockExclusive(&srw);
			if (InterlockedIncrement(&at_once) != 1)
				readers = -1000000;
			InterlockedDecrement(&at_once);
			ReleaseSRWLockExclusive(&srw);
		} else {
			AcquireSRWLockShared(&srw);
			InterlockedIncrement(&readers);
			ReleaseSRWLockShared(&srw);
		}
	}
	return 5;
}

/* Eight take their turns, in order. */
static unsigned __stdcall
in_turn(void *p)
{
	int i, mine = (int)(intptr_t)p;

	for (i = 0; i < 50; i++) {
		EnterCriticalSection(&cs);
		while (turn % 8 != mine)
			SleepConditionVariableCS(&cv, &cs, INFINITE);
		turn++;
		LeaveCriticalSection(&cs);
		WakeAllConditionVariable(&cv);
	}
	return 0;
}

static unsigned __stdcall
try_it(void *p)
{
	return TryEnterCriticalSection(&cs) ? 1 :
	    TryAcquireSRWLockExclusive(&srw) ? 2 :
	    TryAcquireSRWLockShared(&srw) ? 3 : 0;
}

static void
all(unsigned (__stdcall *f)(void *), int n, DWORD want)
{
	HANDLE h[16];
	DWORD code;
	int i;

	for (i = 0; i < n; i++)
		CHECK((h[i] = (HANDLE)_beginthreadex(NULL, 0, f,
		    (void *)(intptr_t)i, 0, NULL)) != NULL);
	CHECK(WaitForMultipleObjects(n, h, TRUE, INFINITE) == 0);
	for (i = 0; i < n; i++) {
		CHECK(GetExitCodeThread(h[i], &code) && code == want);
		CloseHandle(h[i]);
	}
}

static void
locks(void)
{
	ULONGLONG t;

	InitializeCriticalSection(&cs);
	all(count, 6, 5);
	CHECK(plain == 120000);
	CHECK(readers == 90000);
	all(in_turn, 8, 0);
	CHECK(turn == 400);
	EnterCriticalSection(&cs);
	AcquireSRWLockExclusive(&srw);
	all(try_it, 1, 0);
	ReleaseSRWLockExclusive(&srw);
	t = GetTickCount64();
	CHECK(!SleepConditionVariableCS(&cv, &cs, 100) &&
	    GetLastError() == ERROR_TIMEOUT);
	CHECK(GetTickCount64() - t >= 80);
	LeaveCriticalSection(&cs);
	DeleteCriticalSection(&cs);
}

/* ---- events, semaphores, mutexes ---- */

static HANDLE ping, pong, sem, mutex_;
static long in_sem, worst;

static unsigned __stdcall
answer(void *p)
{
	int i;

	for (i = 0; i < 500; i++) {
		WaitForSingleObject(ping, INFINITE);
		plain++;
		SetEvent(pong);
	}
	return 0;
}

static unsigned __stdcall
three_at_most(void *p)
{
	int i;
	LONG n;

	for (i = 0; i < 100; i++) {
		WaitForSingleObject(sem, INFINITE);
		n = InterlockedIncrement(&in_sem);
		if (n > worst)
			worst = n;
		if (i % 10 == 0)
			Sleep(1);
		InterlockedDecrement(&in_sem);
		ReleaseSemaphore(sem, 1, NULL);
	}
	return 0;
}

static unsigned __stdcall
dies_with_it(void *p)
{
	return WaitForSingleObject(mutex_, INFINITE);
}

static unsigned __stdcall
sets_later(void *p)
{
	Sleep(50);
	SetEvent(p);
	return 0;
}

static void
objects(void)
{
	HANDLE h, two[2];
	LONG was;
	int i;

	ping = CreateEvent(NULL, FALSE, FALSE, NULL);
	pong = CreateEvent(NULL, FALSE, FALSE, NULL);
	plain = 0;
	h = (HANDLE)_beginthreadex(NULL, 0, answer, NULL, 0, NULL);
	for (i = 0; i < 500; i++)
		if (SignalObjectAndWait(ping, pong, INFINITE, FALSE) != 0 ||
		    plain != i + 1)
			break;
	CHECK(i == 500);
	CHECK(WaitForSingleObject(h, INFINITE) == 0);
	CloseHandle(h);
	CHECK(WaitForSingleObject(ping, 0) == WAIT_TIMEOUT);

	sem = CreateSemaphore(NULL, 3, 3, NULL);
	all(three_at_most, 8, 0);
	CHECK(worst >= 1 && worst <= 3);
	CHECK(!ReleaseSemaphore(sem, 1, NULL) &&
	    GetLastError() == ERROR_TOO_MANY_POSTS);
	WaitForSingleObject(sem, 0);
	CHECK(ReleaseSemaphore(sem, 1, &was) && was == 2);

	mutex_ = CreateMutexA(NULL, FALSE, "threads.c");
	CHECK(GetLastError() == 0);
	h = CreateMutexA(NULL, TRUE, "threads.c");
	CHECK(h != NULL && GetLastError() == ERROR_ALREADY_EXISTS);
	CloseHandle(h);
	CHECK(!ReleaseMutex(mutex_) && GetLastError() == ERROR_NOT_OWNER);
	all(dies_with_it, 1, 0);
	CHECK(WaitForSingleObject(mutex_, INFINITE) == WAIT_ABANDONED);
	CHECK(WaitForSingleObject(mutex_, INFINITE) == 0);
	CHECK(ReleaseMutex(mutex_) && ReleaseMutex(mutex_));
	CHECK(!ReleaseMutex(mutex_));

	/* Any and all; an event that stays, and one that is taken. */
	two[0] = CreateEvent(NULL, FALSE, FALSE, NULL);
	two[1] = CreateEvent(NULL, TRUE, FALSE, NULL);
	h = (HANDLE)_beginthreadex(NULL, 0, sets_later, two[1], 0, NULL);
	CHECK(WaitForMultipleObjects(2, two, FALSE, INFINITE) == 1);
	CHECK(WaitForMultipleObjects(2, two, TRUE, 30) == WAIT_TIMEOUT);
	CHECK(WaitForSingleObject(h, INFINITE) == 0);
	SetEvent(two[0]);
	CHECK(WaitForMultipleObjects(2, two, TRUE, INFINITE) == 0);
	CHECK(WaitForMultipleObjects(2, two, FALSE, INFINITE) == 1);
	CloseHandle(h);
}

/* ---- what is each thread's own ---- */

static __thread int own = 11;
static DWORD tls, fls;
static volatile LONG called, attached;

static void WINAPI fls_end(void *p) { InterlockedAdd(&called, (LONG)(intptr_t)p); }
static void NTAPI
on_tls(void *h, DWORD reason, void *r)
{
	if (reason == DLL_THREAD_ATTACH)
		InterlockedIncrement(&attached);
}
PIMAGE_TLS_CALLBACK on_tls_ __attribute__((section(".CRT$XLF"), used)) = on_tls;

static unsigned __stdcall
apart(void *p)
{
	int n = (int)(intptr_t)p, i;

	if (own != 11 || TlsGetValue(tls) != NULL || FlsGetValue(fls) != NULL)
		return 1;
	own = n;
	TlsSetValue(tls, (void *)(intptr_t)(n + 1));
	FlsSetValue(fls, (void *)(intptr_t)(n + 1));
	for (i = 0; i < 200; i++) {
		SetLastError(n);
		errno = n;
		SwitchToThread();
		if (GetLastError() != (DWORD)n || errno != n || own != n ||
		    TlsGetValue(tls) != (void *)(intptr_t)(n + 1))
			return 2;
		SetLastError(0);
	}
	return 0;
}

static BOOL CALLBACK
once_only(PINIT_ONCE o, void *arg, void **out)
{
	Sleep(20);
	InterlockedIncrement((LONG *)arg);
	*out = (void *)0x1230;
	return TRUE;
}
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static LONG onces;

static unsigned __stdcall
starts_once(void *p)
{
	void *v = NULL;

	return InitOnceExecuteOnce(&once, once_only, &onces, &v) ? (unsigned)(intptr_t)v : 0;
}

static void
own_things(void)
{
	tls = TlsAlloc();
	fls = FlsAlloc(fls_end);
	TlsSetValue(tls, (void *)99);
	attached = 0;
	all(apart, 8, 0);
	CHECK(own == 11 && TlsGetValue(tls) == (void *)99);
	CHECK(called == 36);
	CHECK(attached == 8);
	CHECK(TlsFree(tls) && FlsFree(fls));
	all(starts_once, 6, 0x1230);
	CHECK(onces == 1);
}

/* ---- the run-time under several threads ---- */

static HANDLE done_;
static void __cdecl old_way(void *p) { plain = 1234; SetEvent(p); }

static unsigned __stdcall
busy(void *p)
{
	int n = (int)(intptr_t)p, i, k;
	char *v[16] = { 0 }, name[40], line[64];
	FILE *f;

	for (i = 0; i < 400; i++) {
		k = i % 16;
		free(v[k]);
		v[k] = malloc(i * 7 % 3000 + 1);
		memset(v[k], n, i * 7 % 3000 + 1);
	}
	for (k = 0; k < 16; k++) {
		if (v[k][0] != n)
			return 1;
		free(v[k]);
	}
	sprintf(name, "thr%d.tmp", n);
	for (i = 0; i < 10; i++) {
		if ((f = fopen(name, "w")) == NULL)
			return 2;
		fprintf(f, "file %d of %d\n", i, n);
		fclose(f);
		if ((f = fopen(name, "r")) == NULL || fgets(line, 64, f) == NULL)
			return 3;
		fclose(f);
		sprintf(name + 20, "file %d of %d\n", i, n);
		if (strcmp(line, name + 20) != 0)
			return 4;
	}
	remove(name);
	return 0;
}

static DWORD WINAPI reads_forever(void *p) { return getchar(); }
static DWORD WINAPI spins(void *p) { for (;;) ; return 0; }

/* An argument says which parts, one bit each; without one: all. */
int
main(int argc, char **argv)
{
	int parts = argc > 1 ? atoi(argv[1]) : 31;

	if (parts & 1) begin_and_end();
	if (parts & 2) locks();
	if (parts & 4) objects();
	if (parts & 8) own_things();
	if (parts & 16) all(busy, 8, 0);
	done_ = CreateEvent(NULL, TRUE, FALSE, NULL);
	CHECK(_beginthread(old_way, 0, done_) != (uintptr_t)-1);
	CHECK(WaitForSingleObject(done_, INFINITE) == 0 && plain == 1234);
	printf("%d checks, %d failed\n", checks, failed);
	/* The process ends although these two do not. */
	CreateThread(NULL, 0, reads_forever, NULL, 0, NULL);
	CreateThread(NULL, 0, spins, NULL, 0, NULL);
	Sleep(20);
	return failed != 0;
}
