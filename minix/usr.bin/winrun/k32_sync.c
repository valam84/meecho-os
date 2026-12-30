/*
 * kernel32: waiting, locks, slots, time.  A program has one thread so far, so
 * a lock is free whenever it is asked for, and waiting for something only
 * another thread could bring is said aloud instead of waited for.
 */
#include "winrun.h"
#include <sys/time.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EPOCH		116444736000000000LL
#define FOREVER		0xffffffff
#define TIMEOUT		258
#define WAIT_FAILED	0xffffffff

/* CRITICAL_SECTION: 40 bytes; LockCount at 8, RecursionCount, owner. */
static W void
InitializeCriticalSection(u8 *c)
{
	memset(c, 0, 40);
	FIELD(int, c, 8) = -1;
}
static W BOOL InitializeCriticalSectionAndSpinCount(u8 *c, u32 spin)
{ InitializeCriticalSection(c); return 1; }
static W BOOL InitializeCriticalSectionEx(u8 *c, u32 spin, u32 flags)
{ InitializeCriticalSection(c); return 1; }

static W void
EnterCriticalSection(u8 *c)
{
	FIELD(int, c, 12)++;
	FIELD(u64, c, 16) = FIELD(u64, teb, 0x48);
}
static W BOOL TryEnterCriticalSection(u8 *c)
{ EnterCriticalSection(c); return 1; }

static W void
LeaveCriticalSection(u8 *c)
{
	if (--FIELD(int, c, 12) == 0)
		FIELD(u64, c, 16) = 0;
}
static W void DeleteCriticalSection(u8 *c) { }

static W void InitializeSRWLock(u64 *l) { *l = 0; }
static W void AcquireSRWLock(u64 *l)
{
	if (*l != 0)
		unsupported("a lock that this thread already holds");
	*l = 1;
}
static W void ReleaseSRWLock(u64 *l) { *l = 0; }
static W u8 TryAcquireSRWLock(u64 *l) { return *l == 0 && (*l = 1); }
/* Readers share, and nobody else can be writing. */
static W void AcquireSRWLockShared(u64 *l) { }
static W void ReleaseSRWLockShared(u64 *l) { }
static W void WakeNobody(void *c) { }

static W BOOL
InitOnceExecuteOnce(u64 *once, W BOOL (*f)(u64 *, void *, void **),
    void *arg, void **context)
{
	if (*once != 2) {
		if (!f(once, arg, context))
			return 0;
		*once = 2;
	}
	return 1;
}

/* A singly linked list with its count: no other thread, no trick. */
static W void InitializeSListHead(u64 *h) { h[0] = h[1] = 0; }
static W void *InterlockedPushEntrySList(u64 *h, u64 *e)
{ e[0] = h[1]; h[1] = (u64)e; h[0]++; return (void *)e[0]; }
static W void *InterlockedFlushSList(u64 *h)
{ void *e = (void *)h[1]; h[0] = h[1] = 0; return e; }

/* ---- thread and fibre slots ---- */

static u64 tls_taken, fls_taken;
static void *fls[64];

static u32
take_slot(u64 *taken, void **slots)
{
	u32 i;

	for (i = 0; i < 64; i++)
		if (!(*taken >> i & 1)) {
			*taken |= 1ULL << i;
			slots[i] = NULL;
			return i;
		}
	fail(ERROR_NOT_ENOUGH_MEMORY);
	return 0xffffffff;
}

#define tls_values	(&FIELD(void *, teb, 0x1480))

static W u32 TlsAlloc(void) { return take_slot(&tls_taken, tls_values); }
static W u32 FlsAlloc(void *callback) { return take_slot(&fls_taken, fls); }

static W void *
TlsGetValue(u32 i)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	last_error = 0;
	return tls_values[i];
}

static W BOOL
TlsSetValue(u32 i, void *v)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER);
	tls_values[i] = v;
	return 1;
}

static W BOOL
TlsFree(u32 i)
{
	if (i >= 64 || !(tls_taken >> i & 1))
		return fail(ERROR_INVALID_PARAMETER);
	tls_taken &= ~(1ULL << i);
	return 1;
}

static W void *
FlsGetValue(u32 i)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	last_error = 0;
	return fls[i];
}

static W BOOL
FlsSetValue(u32 i, void *v)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER);
	fls[i] = v;
	return 1;
}

static W BOOL
FlsFree(u32 i)
{
	if (i >= 64 || !(fls_taken >> i & 1))
		return fail(ERROR_INVALID_PARAMETER);
	fls_taken &= ~(1ULL << i);
	return 1;
}

/* ---- events, mutexes, semaphores ---- */

static HANDLE
sync_object(enum kind kind, int manual, int signalled, int limit)
{
	struct object *o = new_object(kind);

	o->manual = manual;
	o->signalled = signalled;
	o->limit = limit;
	last_error = 0;
	return new_handle(o);
}

static W HANDLE CreateEventA(void *sa, BOOL manual, BOOL on, const char *name)
{ return sync_object(H_EVENT, manual, on != 0, 1); }
static W HANDLE CreateEventW(void *sa, BOOL manual, BOOL on, const wc *name)
{ return sync_object(H_EVENT, manual, on != 0, 1); }
/*
 * A mutex one thread asks for is that thread's: always ready.  The limit is
 * how many times it holds it.
 */
static W HANDLE CreateMutexA(void *sa, BOOL own, const char *name)
{ return sync_object(H_MUTEX, 1, 1, own != 0); }
static W HANDLE CreateMutexW(void *sa, BOOL own, const wc *name)
{ return sync_object(H_MUTEX, 1, 1, own != 0); }
static W HANDLE CreateSemaphoreA(void *sa, int n, int max, const char *name)
{ return sync_object(H_SEMAPHORE, 0, n, max); }
static W HANDLE CreateSemaphoreW(void *sa, int n, int max, const wc *name)
{ return sync_object(H_SEMAPHORE, 0, n, max); }

static BOOL
set_event(HANDLE h, int on)
{
	struct object *o = object_of(h, H_EVENT);

	if (o == NULL)
		return 0;
	o->signalled = on;
	return 1;
}
static W BOOL SetEvent(HANDLE h) { return set_event(h, 1); }
static W BOOL ResetEvent(HANDLE h) { return set_event(h, 0); }

static W BOOL
ReleaseMutex(HANDLE h)
{
	struct object *o = object_of(h, H_MUTEX);

	if (o == NULL)
		return 0;
	if (o->limit == 0)
		return fail(288);		/* ERROR_NOT_OWNER */
	o->limit--;
	return 1;
}

static W BOOL
ReleaseSemaphore(HANDLE h, int n, int *before)
{
	struct object *o = object_of(h, H_SEMAPHORE);

	if (o == NULL)
		return 0;
	if (n <= 0 || n > o->limit - o->signalled)
		return fail(298);		/* ERROR_TOO_MANY_POSTS */
	if (before != NULL)
		*before = o->signalled;
	o->signalled += n;
	return 1;
}

/* Is it ready?  -1: nothing in this process will ever make it so. */
static int
ready(struct object *o)
{
	struct pollfd p = { o->fd, POLLIN, 0 };

	switch (o->kind) {
	case H_PROCESS:	return reap(o, 0);
	case H_FILE:	return (o->fd == 0 && key_waits()) ||
			    poll(&p, 1, 0) != 0;
	case H_EVENT: case H_MUTEX: case H_SEMAPHORE:
		return o->signalled > 0 ? 1 : -1;
	default:	return 1;
	}
}

static void
take(struct object *o)
{
	if ((o->kind == H_EVENT || o->kind == H_SEMAPHORE) && !o->manual)
		o->signalled--;
	if (o->kind == H_MUTEX)
		o->limit++;
}

static u64
milliseconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static W u32
WaitForMultipleObjects(u32 n, const HANDLE *h, BOOL all, u32 ms)
{
	u64 start = milliseconds();
	struct object *o[64];
	useconds_t nap = 1000;
	u32 i, good, hopeless;

	if (n == 0 || n > NELEM(o)) {
		fail(ERROR_INVALID_PARAMETER);
		return WAIT_FAILED;
	}
	for (i = 0; i < n; i++)
		if ((o[i] = object_of(h[i], 0)) == NULL)
			return WAIT_FAILED;
	if (n == 1 && ms == FOREVER && o[0]->kind == H_PROCESS)
		return reap(o[0], 1) ? 0 : WAIT_FAILED;
	for (;;) {
		for (i = good = hopeless = 0; i < n; i++) {
			int r = ready(o[i]);

			good += r > 0;
			hopeless += r < 0;
			if (r > 0 && !all) {
				take(o[i]);
				return i;
			}
		}
		if (good == n) {
			for (i = 0; i < n; i++)
				take(o[i]);
			return 0;
		}
		if (ms != FOREVER && milliseconds() - start >= ms)
			return TIMEOUT;
		if (ms == FOREVER && (hopeless == n || (all && hopeless)))
			unsupported("waiting for another thread");
		usleep(nap);
		if (nap < 20000)
			nap *= 2;
	}
}

static W u32
WaitForSingleObject(HANDLE h, u32 ms)
{
	return WaitForMultipleObjects(1, &h, 0, ms);
}
static W u32 WaitForSingleObjectEx(HANDLE h, u32 ms, BOOL alert)
{ return WaitForMultipleObjects(1, &h, 0, ms); }
static W u32 WaitForMultipleObjectsEx(u32 n, const HANDLE *h, BOOL all, u32 ms, BOOL alert)
{ return WaitForMultipleObjects(n, h, all, ms); }

static W void
Sleep(u32 ms)
{
	struct timespec t = { ms / 1000, ms % 1000 * 1000000L };

	if (ms == FOREVER)
		for (;;)
			pause();
	while (nanosleep(&t, &t) != 0 && errno == EINTR)
		;
}
static W u32 SleepEx(u32 ms, BOOL alert) { Sleep(ms); return 0; }
static W BOOL SwitchToThread(void) { return 0; }

/* ---- time ---- */

static u64
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_REALTIME, &t);
	return filetime_of(&t);
}

static W void GetSystemTimeAsFileTime(u64 *ft) { u64 t = now(); memcpy(ft, &t, 8); }
static W u32 GetTickCount(void) { return milliseconds(); }
static W u64 GetTickCount64(void) { return milliseconds(); }

static W BOOL
QueryPerformanceCounter(i64 *out)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	*out = (i64)t.tv_sec * 10000000 + t.tv_nsec / 100;
	return 1;
}
static W BOOL QueryPerformanceFrequency(i64 *out) { *out = 10000000; return 1; }

/* SYSTEMTIME: year, month, weekday, day, hour, minute, second, ms. */
static void
put_time(u16 *st, const struct tm *tm, u32 ms)
{
	st[0] = tm->tm_year + 1900;
	st[1] = tm->tm_mon + 1;
	st[2] = tm->tm_wday;
	st[3] = tm->tm_mday;
	st[4] = tm->tm_hour;
	st[5] = tm->tm_min;
	st[6] = tm->tm_sec;
	st[7] = ms;
}

static i64
seconds_of(u64 ft)
{
	i64 v = (i64)ft - EPOCH;

	return v >= 0 ? v / 10000000 : -((9999999 - v) / 10000000);
}

static W BOOL
FileTimeToSystemTime(const u64 *ft, u16 *st)
{
	u64 v;
	time_t t;
	struct tm tm;

	memcpy(&v, ft, 8);
	t = seconds_of(v);
	if ((i64)v < 0 || gmtime_r(&t, &tm) == NULL)
		return fail(ERROR_INVALID_PARAMETER);
	put_time(st, &tm, v / 10000 % 1000);
	return 1;
}

static W BOOL
SystemTimeToFileTime(const u16 *st, u64 *ft)
{
	struct tm tm;
	u64 v;

	if (st[1] < 1 || st[1] > 12 || st[3] < 1 || st[3] > 31 ||
	    st[0] < 1601 || st[4] > 23 || st[5] > 59 || st[6] > 59)
		return fail(ERROR_INVALID_PARAMETER);
	memset(&tm, 0, sizeof(tm));
	tm.tm_year = st[0] - 1900;
	tm.tm_mon = st[1] - 1;
	tm.tm_mday = st[3];
	tm.tm_hour = st[4];
	tm.tm_min = st[5];
	tm.tm_sec = st[6];
	v = (i64)timegm(&tm) * 10000000 + EPOCH + st[7] * 10000;
	memcpy(ft, &v, 8);
	return 1;
}

static W void
GetSystemTime(u16 *st)
{
	u64 t = now();

	FileTimeToSystemTime(&t, st);
}

static W void
GetLocalTime(u16 *st)
{
	u64 v = now();
	time_t t = seconds_of(v);

	put_time(st, localtime(&t), v / 10000 % 1000);
}

/* Windows shifts by today's offset, not by that of the time in question. */
static i64
offset(void)
{
	time_t t = time(NULL);

	return (i64)localtime(&t)->tm_gmtoff * 10000000;
}

static W BOOL
FileTimeToLocalFileTime(const u64 *in, u64 *out)
{
	u64 v;

	memcpy(&v, in, 8);
	v += offset();
	memcpy(out, &v, 8);
	return 1;
}

static W BOOL
LocalFileTimeToFileTime(const u64 *in, u64 *out)
{
	u64 v;

	memcpy(&v, in, 8);
	v -= offset();
	memcpy(out, &v, 8);
	return 1;
}

static W int
CompareFileTime(const u64 *a, const u64 *b)
{
	u64 x, y;

	memcpy(&x, a, 8);
	memcpy(&y, b, 8);
	return x < y ? -1 : x > y;
}

static W BOOL
FileTimeToDosDateTime(const u64 *ft, u16 *date, u16 *clock_)
{
	u16 st[8];

	if (!FileTimeToSystemTime(ft, st) || st[0] < 1980 || st[0] > 2107)
		return fail(ERROR_INVALID_PARAMETER);
	*date = (st[0] - 1980) << 9 | st[1] << 5 | st[3];
	*clock_ = st[4] << 11 | st[5] << 5 | st[6] / 2;
	return 1;
}

static W BOOL
DosDateTimeToFileTime(u16 date, u16 clock_, u64 *ft)
{
	u16 st[8] = { (date >> 9) + 1980, date >> 5 & 15, 0, date & 31,
	    clock_ >> 11, clock_ >> 5 & 63, (clock_ & 31) * 2, 0 };

	return SystemTimeToFileTime(st, ft);
}

/* TIME_ZONE_INFORMATION: 172 bytes, the bias in minutes west of Greenwich. */
static W u32
GetTimeZoneInformation(u8 *z)
{
	time_t t = time(NULL);
	struct tm *tm = localtime(&t);
	const char *name = tm->tm_zone != NULL ? tm->tm_zone : "UTC";

	memset(z, 0, 172);
	FIELD(int, z, 0) = -(int)(tm->tm_gmtoff / 60);
	to16(name, strlen(name) + 1, (wc *)(z + 4), 32);
	to16(name, strlen(name) + 1, (wc *)(z + 88), 32);
	return 0;
}

static W HANDLE
no_thread(void *sa, u64 stack, void *f, void *arg, u32 flags, u32 *id)
{
	unsupported("CreateThread: programs with several threads do not run yet");
}

const struct export sync_exports[] = {
	F(InitializeCriticalSection), F(InitializeCriticalSectionAndSpinCount),
	F(InitializeCriticalSectionEx), F(EnterCriticalSection),
	F(TryEnterCriticalSection), F(LeaveCriticalSection),
	F(DeleteCriticalSection), F(InitializeSRWLock),
	{ "AcquireSRWLockExclusive", AcquireSRWLock },
	{ "ReleaseSRWLockExclusive", ReleaseSRWLock },
	{ "TryAcquireSRWLockExclusive", TryAcquireSRWLock },
	F(AcquireSRWLockShared), F(ReleaseSRWLockShared),
	{ "InitializeConditionVariable", InitializeSRWLock },
	{ "WakeConditionVariable", WakeNobody },
	{ "WakeAllConditionVariable", WakeNobody },
	F(InitOnceExecuteOnce), F(InitializeSListHead),
	F(InterlockedPushEntrySList), F(InterlockedFlushSList),
	F(TlsAlloc), F(TlsGetValue), F(TlsSetValue), F(TlsFree),
	F(FlsAlloc), F(FlsGetValue), F(FlsSetValue), F(FlsFree),
	F(CreateEventA), F(CreateEventW), F(CreateMutexA), F(CreateMutexW),
	F(CreateSemaphoreA), F(CreateSemaphoreW), F(SetEvent), F(ResetEvent),
	F(ReleaseMutex), F(ReleaseSemaphore), F(WaitForMultipleObjects),
	F(WaitForSingleObject), F(WaitForSingleObjectEx),
	F(WaitForMultipleObjectsEx), F(Sleep), F(SleepEx), F(SwitchToThread),
	F(GetSystemTimeAsFileTime),
	{ "GetSystemTimePreciseAsFileTime", GetSystemTimeAsFileTime },
	F(GetTickCount), F(GetTickCount64), F(QueryPerformanceCounter),
	F(QueryPerformanceFrequency), F(FileTimeToSystemTime),
	F(SystemTimeToFileTime), F(GetSystemTime), F(GetLocalTime),
	F(FileTimeToLocalFileTime), F(LocalFileTimeToFileTime),
	F(CompareFileTime), F(FileTimeToDosDateTime), F(DosDateTimeToFileTime),
	F(GetTimeZoneInformation), { "CreateThread", no_thread },
	END
};
