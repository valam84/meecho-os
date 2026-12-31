/*
 * Locks that live in the program's own memory: critical sections, SRW locks,
 * condition variables, one-time starts, WaitOnAddress().  A program may make
 * any of them by zeroing it, so nothing here needs more than the words
 * themselves; whoever has to wait sleeps on one of them (futex).
 */
#include "winrun.h"
#include <sys/futex.h>
#include <errno.h>
#include <string.h>
#include <time.h>

#define ERROR_TIMEOUT	1460
#define ALL		0x7fffffff

#define CAS(p, old, new)	__sync_val_compare_and_swap(p, old, new)
#define SWAP(p, v)	__atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define LOAD(p)		__atomic_load_n(p, __ATOMIC_SEQ_CST)
#define ADD(p, n)	__sync_add_and_fetch(p, n)

/* The point in time ms from now, for sleep_on(). */
static struct timespec *
until(struct timespec *t, u32 ms)
{
	if (ms == FOREVER)
		return NULL;
	clock_gettime(CLOCK_MONOTONIC, t);
	t->tv_sec += ms / 1000;
	t->tv_nsec += ms % 1000 * 1000000L;
	if (t->tv_nsec >= 1000000000) {
		t->tv_nsec -= 1000000000;
		t->tv_sec++;
	}
	return t;
}

/* Sleep while *p is val.  0: the time is over. */
static int
sleep_on(int *p, int val, const struct timespec *end)
{
	return __futex(p, FUTEX_WAIT_BITSET | FUTEX_PRIVATE_FLAG, val, end,
	    NULL, 0, FUTEX_BITSET_MATCH_ANY) == 0 || errno != ETIMEDOUT;
}

static void
wake_up(int *p, int n)
{
	(void)__futex(p, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0, 0);
}

/*
 * CRITICAL_SECTION, 40 bytes: LockCount at 8, RecursionCount at 12, the owner
 * at 16.  The word threads sleep on is where Windows has the handle of an
 * event, at 24: 0 free, 1 taken, 2 taken and somebody may be waiting.
 */
#define RECURSION(c)	FIELD(int, c, 12)
#define OWNER(c)	FIELD(u64, c, 16)
#define WORD(c)		FIELD(int, c, 24)

W void
InitializeCriticalSection(u8 *c)
{
	memset(c, 0, 40);
	FIELD(int, c, 8) = -1;
}
static W BOOL InitializeCriticalSectionAndSpinCount(u8 *c, u32 spin)
{ InitializeCriticalSection(c); return 1; }
static W BOOL InitializeCriticalSectionEx(u8 *c, u32 spin, u32 flags)
{ InitializeCriticalSection(c); return 1; }
static W u32 SetCriticalSectionSpinCount(u8 *c, u32 spin) { return 0; }

W void
EnterCriticalSection(u8 *c)
{
	int i;

	if (LOAD(&OWNER(c)) == my_id) {
		RECURSION(c)++;
		return;
	}
	if (CAS(&WORD(c), 0, 1) != 0) {
		for (i = 0; i < 40 && LOAD(&WORD(c)) == 1; i++)
			__asm volatile("pause");
		while (SWAP(&WORD(c), 2) != 0)
			sleep_on(&WORD(c), 2, NULL);
	}
	__atomic_store_n(&OWNER(c), my_id, __ATOMIC_RELAXED);
	RECURSION(c) = 1;
}

static W BOOL
TryEnterCriticalSection(u8 *c)
{
	if (LOAD(&OWNER(c)) == my_id) {
		RECURSION(c)++;
		return 1;
	}
	if (CAS(&WORD(c), 0, 1) != 0)
		return 0;
	__atomic_store_n(&OWNER(c), my_id, __ATOMIC_RELAXED);
	RECURSION(c) = 1;
	return 1;
}

W void
LeaveCriticalSection(u8 *c)
{
	if (--RECURSION(c) > 0)
		return;
	RECURSION(c) = 0;
	__atomic_store_n(&OWNER(c), 0, __ATOMIC_RELAXED);
	if (SWAP(&WORD(c), 0) == 2)
		wake_up(&WORD(c), 1);
}
static W void DeleteCriticalSection(u8 *c) { }

/* The one lock for everything winrun itself keeps: handles, modules... */
static u8 big[40];
void lock(void) { EnterCriticalSection(big); }
void unlock(const int *unused) { LeaveCriticalSection(big); }

/*
 * SRWLOCK, 8 bytes.  The low word: how many read, or that one writes; and that
 * somebody waits, which also keeps new readers out until all have gone.
 */
#define WRITER		0x40000000
#define WAITING		0x20000000

static W void InitializeSRWLock(u64 *l) { *l = 0; }

static int
srw_try(int *l, int shared)
{
	int v = LOAD(l), was;

	while (shared ? !(v & (WRITER | WAITING)) : (v & ~WAITING) == 0) {
		was = CAS(l, v, shared ? v + 1 : v | WRITER);
		if (was == v)
			return 1;
		v = was;
	}
	return 0;
}

static void
srw_take(int *l, int shared)
{
	int v;

	while (!srw_try(l, shared)) {
		v = LOAD(l);
		if ((v & ~WAITING) == 0) {
			/* Free, but marked: only a reader sees it as taken. */
			CAS(l, v, 0);
			continue;
		}
		if ((v & WAITING) || CAS(l, v, v | WAITING) == v)
			sleep_on(l, v | WAITING, NULL);
	}
}

static void
srw_give(int *l, int shared)
{
	int v = LOAD(l), was, new;

	for (;; v = was) {
		new = shared ? v - 1 : v & ~WRITER;
		if ((new & ~WAITING) == 0)
			new = 0;
		if ((was = CAS(l, v, new)) == v)
			break;
	}
	if (new == 0 && (v & WAITING))
		wake_up(l, ALL);
}

static W void AcquireSRWLockExclusive(int *l) { srw_take(l, 0); }
static W void ReleaseSRWLockExclusive(int *l) { srw_give(l, 0); }
static W u8 TryAcquireSRWLockExclusive(int *l) { return srw_try(l, 0); }
static W void AcquireSRWLockShared(int *l) { srw_take(l, 1); }
static W void ReleaseSRWLockShared(int *l) { srw_give(l, 1); }
static W u8 TryAcquireSRWLockShared(int *l) { return srw_try(l, 1); }

/*
 * CONDITION_VARIABLE, 8 bytes: a number that every wake changes, and how many
 * wait.  A waiter that has not fallen asleep yet sees the change and returns:
 * waking for nothing is allowed.
 */
static int
condition_wait(int *c, u32 ms, void (*give)(void *, int),
    void (*take)(void *, int), void *l, int how)
{
	struct timespec t, *end = until(&t, ms);
	int seen, ok;

	ADD(&c[1], 1);
	seen = LOAD(&c[0]);
	give(l, how);
	ok = sleep_on(&c[0], seen, end);
	ADD(&c[1], -1);
	take(l, how);
	return ok || fail(ERROR_TIMEOUT);
}
static void cs_give(void *c, int how) { LeaveCriticalSection(c); }
static void cs_take(void *c, int how) { EnterCriticalSection(c); }
static void rw_give(void *l, int how) { srw_give(l, how); }
static void rw_take(void *l, int how) { srw_take(l, how); }

static W BOOL SleepConditionVariableCS(int *c, u8 *cs, u32 ms)
{ return condition_wait(c, ms, cs_give, cs_take, cs, 0); }
static W BOOL SleepConditionVariableSRW(int *c, int *l, u32 ms, u32 flags)
{ return condition_wait(c, ms, rw_give, rw_take, l, flags & 1); }

static void
condition_wake(int *c, int n)
{
	if (LOAD(&c[1]) == 0)
		return;
	ADD(&c[0], 1);
	wake_up(&c[0], n);
}
static W void WakeConditionVariable(int *c) { condition_wake(c, 1); }
static W void WakeAllConditionVariable(int *c) { condition_wake(c, ALL); }

/*
 * WaitOnAddress: 1, 2, 4 or 8 bytes, and a futex is 4.  So the sleep is on a
 * number of ours for that address, which a wake changes; neighbours in the
 * table wake one another for nothing, which programs have to put up with.
 */
static struct { int number, waiting; } places[64];
#define PLACE(p)	(((u64)(p) >> 2 ^ (u64)(p) >> 9) % NELEM(places))

static W BOOL
WaitOnAddress(const void *p, const void *old, u64 size, u32 ms)
{
	size_t i = PLACE(p);
	struct timespec t, *end = until(&t, ms);
	int seen, ok = 1;

	if (size != 1 && size != 2 && size != 4 && size != 8)
		return fail(ERROR_INVALID_PARAMETER);
	ADD(&places[i].waiting, 1);
	seen = LOAD(&places[i].number);
	if (memcmp(p, old, size) == 0)
		ok = sleep_on(&places[i].number, seen, end);
	ADD(&places[i].waiting, -1);
	return ok || fail(ERROR_TIMEOUT);
}

static W void
WakeByAddressAll(const void *p)
{
	size_t i = PLACE(p);

	__sync_synchronize();
	if (LOAD(&places[i].waiting) == 0)
		return;
	ADD(&places[i].number, 1);
	wake_up(&places[i].number, ALL);
}

/*
 * INIT_ONCE, 8 bytes: 0 not begun, 1 somebody is at it, 2 done; above these
 * two bits, what the start left for everybody.
 */
static W BOOL
InitOnceBeginInitialize(u64 *once, u32 flags, BOOL *pending, void **context)
{
	u64 v;

	*pending = 0;
	while (((v = LOAD(once)) & 3) != 2) {
		if (flags & 1)			/* INIT_ONCE_CHECK_ONLY */
			return fail(31);
		if (flags & 2) {		/* INIT_ONCE_ASYNC */
			*pending = 1;
			return 1;
		}
		if (v == 0 && CAS(once, 0, 1) == 0) {
			*pending = 1;
			return 1;
		}
		if (v == 1)
			sleep_on((int *)once, 1, NULL);
	}
	if (context != NULL)
		*context = (void *)(v & ~3ULL);
	return 1;
}

static W BOOL
InitOnceComplete(u64 *once, u32 flags, void *context)
{
	u64 v = flags & 4 ? 0 : (u64)context | 2;	/* INIT_ONCE_INIT_FAILED */
	int ok = flags & 2 ? CAS(once, 0, v) == 0 : (SWAP(once, v), 1);

	wake_up((int *)once, ALL);
	return ok || fail(31);
}

static W BOOL
InitOnceExecuteOnce(u64 *once, W BOOL (*f)(u64 *, void *, void **),
    void *arg, void **context)
{
	void *left = NULL;
	BOOL mine;

	InitOnceBeginInitialize(once, 0, &mine, context);
	if (!mine)
		return 1;
	if (!f(once, arg, &left)) {
		InitOnceComplete(once, 4, NULL);
		return 0;
	}
	if (context != NULL)
		*context = left;
	return InitOnceComplete(once, 0, left);
}

/* A singly linked list with its count: 16 bytes that only these touch. */
static int list_lock;
static void
list_enter(void)
{
	while (SWAP(&list_lock, 1) != 0)
		sleep_on(&list_lock, 1, NULL);
}
static void list_leave(void) { SWAP(&list_lock, 0); wake_up(&list_lock, 1); }

static W void InitializeSListHead(u64 *h) { h[0] = h[1] = 0; }
static W void *InterlockedPushEntrySList(u64 *h, u64 *e)
{ list_enter(); e[0] = h[1]; h[1] = (u64)e; h[0]++; e = (u64 *)e[0]; list_leave(); return e; }
static W void *InterlockedPopEntrySList(u64 *h)
{
	u64 *e;

	list_enter();
	if ((e = (u64 *)h[1]) != NULL)
		h[1] = e[0], h[0]--;
	list_leave();
	return e;
}
static W void *InterlockedFlushSList(u64 *h)
{ void *e; list_enter(); e = (void *)h[1]; h[0] = h[1] = 0; list_leave(); return e; }
static W u16 QueryDepthSList(u64 *h) { return h[0]; }

const struct export lock_exports[] = {
	F(InitializeCriticalSection), F(InitializeCriticalSectionAndSpinCount),
	F(InitializeCriticalSectionEx), F(SetCriticalSectionSpinCount),
	F(EnterCriticalSection), F(TryEnterCriticalSection),
	F(LeaveCriticalSection), F(DeleteCriticalSection),
	{ "RtlInitializeCriticalSection", InitializeCriticalSection },
	{ "RtlEnterCriticalSection", EnterCriticalSection },
	{ "RtlLeaveCriticalSection", LeaveCriticalSection },
	{ "RtlDeleteCriticalSection", DeleteCriticalSection },
	F(InitializeSRWLock), F(AcquireSRWLockExclusive),
	F(ReleaseSRWLockExclusive), F(TryAcquireSRWLockExclusive),
	F(AcquireSRWLockShared), F(ReleaseSRWLockShared),
	F(TryAcquireSRWLockShared),
	{ "InitializeConditionVariable", InitializeSRWLock },
	F(SleepConditionVariableCS), F(SleepConditionVariableSRW),
	F(WakeConditionVariable), F(WakeAllConditionVariable),
	F(WaitOnAddress), F(WakeByAddressAll),
	{ "WakeByAddressSingle", WakeByAddressAll },
	{ "RtlWakeAddressAll", WakeByAddressAll },
	{ "RtlWakeAddressSingle", WakeByAddressAll },
	{ "InitOnceInitialize", InitializeSRWLock },
	F(InitOnceBeginInitialize), F(InitOnceComplete), F(InitOnceExecuteOnce),
	F(InitializeSListHead), F(InterlockedPushEntrySList),
	F(InterlockedPopEntrySList), F(InterlockedFlushSList),
	F(QueryDepthSList), { "RtlInitializeSListHead", InitializeSListHead },
	{ "RtlInterlockedPushEntrySList", InterlockedPushEntrySList },
	{ "RtlInterlockedPopEntrySList", InterlockedPopEntrySList },
	{ "RtlInterlockedFlushSList", InterlockedFlushSList },
	END
};
