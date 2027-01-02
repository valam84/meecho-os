/*
 * kernel32: events, mutexes, semaphores, waiting for them and for threads,
 * processes and files; time.  A wait that nothing can end, because no other
 * thread is left, is said aloud instead of waited for.
 */
#include "winrun.h"
#include <sys/time.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EPOCH		116444736000000000LL
#define TIMEOUT		258
#define WAIT_FAILED	0xffffffff

/*
 * Everything a thread can wait for is an object, and whoever waits for some of
 * them hangs a note on each.  One lock for all of it: these are the slow ways
 * to wait, and programs that are in a hurry use the locks of lock.c.
 */
struct note {
	struct note *next;
	pthread_cond_t *bell;
};

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

/* The object has changed: let those who wait for it look again. */
static void
ring(struct object *o)
{
	struct note *n;

	for (n = o->notes; n != NULL; n = n->next)
		pthread_cond_signal(n->bell);
}

static HANDLE
sync_object(enum kind kind, const char *name, int manual, int signalled,
    int limit)
{
	struct object *o;
	HANDLE h;
	LOCKED;

	if (name != NULL && (o = named_object(name)) != NULL) {
		if (o->kind != kind)
			return fail(ERROR_INVALID_HANDLE), NULL;
		h = new_handle(o);
		last_error = ERROR_ALREADY_EXISTS;
		return h;
	}
	o = new_object(kind);
	o->manual = manual;
	o->signalled = signalled;
	o->limit = limit;
	if (kind == H_MUTEX && signalled) {
		o->owner = my_id;
		o->signalled = 1;
	}
	if (name != NULL && (o->name = strdup(name)) == NULL)
		die("out of memory");
	last_error = 0;
	return new_handle(o);
}

static HANDLE
sync_object16(enum kind kind, const wc *name, int manual, int on, int limit)
{
	char *n = name != NULL ? dup8(name) : NULL;
	HANDLE h = sync_object(kind, n, manual, on, limit);

	free(n);
	return h;
}

/* Names are this process' own: no other one finds the object by them. */
static W HANDLE CreateEventA(void *sa, BOOL manual, BOOL on, const char *name)
{ return sync_object(H_EVENT, name, manual, on != 0, 1); }
static W HANDLE CreateEventW(void *sa, BOOL manual, BOOL on, const wc *name)
{ return sync_object16(H_EVENT, name, manual, on != 0, 1); }
static W HANDLE CreateEventExW(void *sa, const wc *name, u32 flags, u32 access)
{ return sync_object16(H_EVENT, name, flags & 1, flags >> 1 & 1, 1); }
static W HANDLE CreateMutexA(void *sa, BOOL own, const char *name)
{ return sync_object(H_MUTEX, name, 0, own != 0, 1); }
static W HANDLE CreateMutexW(void *sa, BOOL own, const wc *name)
{ return sync_object16(H_MUTEX, name, 0, own != 0, 1); }
static W HANDLE CreateMutexExW(void *sa, const wc *name, u32 flags, u32 access)
{ return sync_object16(H_MUTEX, name, 0, flags & 1, 1); }

static W HANDLE
CreateSemaphoreA(void *sa, int n, int max, const char *name)
{
	if (max <= 0 || n < 0 || n > max)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	return sync_object(H_SEMAPHORE, name, 0, n, max);
}
static W HANDLE
CreateSemaphoreW(void *sa, int n, int max, const wc *name)
{
	if (max <= 0 || n < 0 || n > max)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	return sync_object16(H_SEMAPHORE, name, 0, n, max);
}
static W HANDLE CreateSemaphoreExW(void *sa, int n, int max, const wc *name,
    u32 flags, u32 access)
{ return CreateSemaphoreW(sa, n, max, name); }

static BOOL
set_event(HANDLE h, int on)
{
	struct object *o = object_of(h, H_EVENT);

	if (o == NULL)
		return 0;
	pthread_mutex_lock(&mutex);
	o->signalled = on;
	if (on)
		ring(o);
	pthread_mutex_unlock(&mutex);
	return 1;
}
/* For user32: something to wait for that says "look again". */
HANDLE make_event(void) { return sync_object(H_EVENT, NULL, 1, 0, 1); }
void ring_event(HANDLE h, int on) { set_event(h, on); }

static W BOOL SetEvent(HANDLE h) { return set_event(h, 1); }
static W BOOL ResetEvent(HANDLE h) { return set_event(h, 0); }

static W BOOL
ReleaseMutex(HANDLE h)
{
	struct object *o = object_of(h, H_MUTEX);
	int mine;

	if (o == NULL)
		return 0;
	pthread_mutex_lock(&mutex);
	mine = o->signalled > 0 && o->owner == my_id;
	if (mine && --o->signalled == 0) {
		o->owner = 0;
		ring(o);
	}
	pthread_mutex_unlock(&mutex);
	return mine || fail(288);		/* ERROR_NOT_OWNER */
}

static W BOOL
ReleaseSemaphore(HANDLE h, int n, int *before)
{
	struct object *o = object_of(h, H_SEMAPHORE);
	int was, ok;

	if (o == NULL)
		return 0;
	if (n <= 0)
		return fail(ERROR_INVALID_PARAMETER);
	pthread_mutex_lock(&mutex);
	was = o->signalled;
	if ((ok = n <= o->limit - was)) {
		o->signalled += n;
		ring(o);
	}
	pthread_mutex_unlock(&mutex);
	if (!ok)
		return fail(298);		/* ERROR_TOO_MANY_POSTS */
	if (before != NULL)
		*before = was;
	return 1;
}

/* Called by a thread that ends, with its number: what it held is free. */
static void
abandon(struct object *o, void *id)
{
	if (o->kind == H_MUTEX && o->signalled > 0 &&
	    o->owner == *(const u32 *)id) {
		o->signalled = o->owner = 0;
		o->abandoned = 1;
		ring(o);
	}
}

void
thread_ended(struct object *o, u32 code, u32 id)
{
	lock();
	pthread_mutex_lock(&mutex);
	each_object(abandon, &id);
	o->status = code;
	o->done = 1;
	running--;
	ring(o);
	pthread_mutex_unlock(&mutex);
	unlock(NULL);
}

/* A new thread, before anything else: CREATE_SUSPENDED? */
void
wait_resumed(struct object *o)
{
	pthread_cond_t bell = PTHREAD_COND_INITIALIZER;
	struct note n = { NULL, &bell }, **p;

	pthread_mutex_lock(&mutex);
	n.next = o->notes;
	o->notes = &n;
	while (o->suspended > 0)
		pthread_cond_wait(&bell, &mutex);
	for (p = &o->notes; *p != &n; p = &(*p)->next)
		;
	*p = n.next;
	o->started = 1;
	pthread_mutex_unlock(&mutex);
	pthread_cond_destroy(&bell);
}

static W u32
ResumeThread(HANDLE h)
{
	struct object *o = object_of(h, H_THREAD);
	int was;

	if (o == NULL)
		return 0xffffffff;
	pthread_mutex_lock(&mutex);
	if ((was = o->suspended) > 0 && --o->suspended == 0)
		ring(o);
	pthread_mutex_unlock(&mutex);
	return was;
}

/* Only one that has not begun can be held back. */
static W u32
SuspendThread(HANDLE h)
{
	struct object *o = object_of(h, H_THREAD);
	int was;

	if (o == NULL)
		return 0xffffffff;
	pthread_mutex_lock(&mutex);
	if (o->started)
		unsupported("SuspendThread: stopping a thread that runs");
	was = o->suspended++;
	pthread_mutex_unlock(&mutex);
	return was;
}

/*
 * Is it ready?  -1: only another thread could make it so.  Processes and
 * files do not ring: whoever waits for one looks again from time to time.
 */
static int
ready(struct object *o)
{
	struct pollfd p = { o->fd, POLLIN, 0 };

	switch (o->kind) {
	case H_PROCESS:	return reap(o, 0);
	case H_FILE:	return (o->fd == 0 && key_waits()) ||
			    poll(&p, 1, 0) != 0;
	case H_THREAD:	return o->done ? 1 : -1;
	case H_MUTEX:	return o->signalled == 0 || o->owner == my_id ? 1 : -1;
	case H_EVENT: case H_SEMAPHORE:
		return o->signalled > 0 ? 1 : -1;
	default:	return 1;
	}
}

/* Take it.  True for a mutex whose owner ended without giving it back. */
static int
take(struct object *o)
{
	int abandoned = o->abandoned;

	if ((o->kind == H_EVENT || o->kind == H_SEMAPHORE) && !o->manual)
		o->signalled--;
	if (o->kind == H_MUTEX) {
		o->owner = my_id;
		o->signalled++;
	}
	o->abandoned = 0;
	return abandoned;
}

static u64
milliseconds(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (u64)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* One look at all of them: what the wait answers, or -1 for "not yet". */
static int
look(struct object **o, u32 n, int all, int *hopeless)
{
	int abandoned = 0;
	u32 i, good, bad;

	for (i = good = bad = 0; i < n; i++) {
		int r = ready(o[i]);

		if (r > 0 && !all)
			return take(o[i]) ? 0x80 + i : i;
		good += r > 0;
		bad += r < 0;
	}
	*hopeless = bad == n || (all && bad > 0);
	if (good < n)
		return -1;
	for (i = 0; i < n; i++)
		abandoned |= take(o[i]);
	return abandoned ? 0x80 : 0;
}

W u32
WaitForMultipleObjects(u32 n, const HANDLE *h, BOOL all, u32 ms)
{
	u64 end = milliseconds() + ms, now_, nap = 1, pause_;
	struct object *o[64];
	struct note notes[64], **p;
	pthread_cond_t bell;
	pthread_condattr_t a;
	struct timespec t;
	int r, hopeless, polled = 0;
	u32 i;

	if (n == 0 || n > NELEM(o)) {
		fail(ERROR_INVALID_PARAMETER);
		return WAIT_FAILED;
	}
	lock();
	for (i = 0; i < n; i++) {
		if ((o[i] = object_of(h[i], 0)) == NULL) {
			while (i-- > 0)
				let_go(o[i]);
			unlock(NULL);
			return WAIT_FAILED;
		}
		o[i]->refs++;
		polled |= o[i]->kind == H_PROCESS || o[i]->kind == H_FILE;
	}
	unlock(NULL);
	if (n == 1 && ms == FOREVER && o[0]->kind == H_PROCESS &&
	    running == 1) {
		r = reap(o[0], 1) ? 0 : WAIT_FAILED;
		goto out;
	}

	pthread_mutex_lock(&mutex);
	if ((r = look(o, n, all, &hopeless)) >= 0 || ms == 0) {
		pthread_mutex_unlock(&mutex);
		r = r >= 0 ? r : TIMEOUT;
		goto out;
	}
	pthread_condattr_init(&a);
	pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
	pthread_cond_init(&bell, &a);
	pthread_condattr_destroy(&a);
	for (i = 0; i < n; i++) {
		notes[i] = (struct note){ o[i]->notes, &bell };
		o[i]->notes = &notes[i];
	}
	do {
		if (ms == FOREVER && hopeless && running == 1)
			unsupported("waiting for something that nobody is "
			    "left to bring");
		now_ = milliseconds();
		if (ms != FOREVER && now_ >= end) {
			r = TIMEOUT;
			break;
		}
		pause_ = ms != FOREVER ? end - now_ : 1000000;
		if (polled && pause_ > nap)
			pause_ = nap;
		if (nap < 20)
			nap *= 2;
		/* From this very moment: the clock is finer than now_. */
		clock_gettime(CLOCK_MONOTONIC, &t);
		t.tv_sec += pause_ / 1000;
		t.tv_nsec += pause_ % 1000 * 1000000;
		if (t.tv_nsec >= 1000000000) {
			t.tv_nsec -= 1000000000;
			t.tv_sec++;
		}
		pthread_cond_timedwait(&bell, &mutex, &t);
	} while ((r = look(o, n, all, &hopeless)) < 0);
	for (i = 0; i < n; i++) {
		for (p = &o[i]->notes; *p != &notes[i]; p = &(*p)->next)
			;
		*p = notes[i].next;
	}
	pthread_mutex_unlock(&mutex);
	pthread_cond_destroy(&bell);
out:
	lock();
	for (i = 0; i < n; i++)
		let_go(o[i]);
	unlock(NULL);
	return r;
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

static W u32
SignalObjectAndWait(HANDLE give, HANDLE h, u32 ms, BOOL alert)
{
	struct object *o = object_of(give, 0);

	if (o == NULL || !(o->kind == H_EVENT ? SetEvent(give) :
	    o->kind == H_MUTEX ? ReleaseMutex(give) :
	    o->kind == H_SEMAPHORE ? ReleaseSemaphore(give, 1, NULL) :
	    fail(ERROR_INVALID_HANDLE)))
		return WAIT_FAILED;
	return WaitForMultipleObjects(1, &h, 0, ms);
}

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

static W BOOL
SystemTimeToTzSpecificLocalTime(const u8 *tz, const u16 *in, u16 *out)
{
	struct tm tm;
	u64 ft;
	time_t t;

	if (!in || !out || !SystemTimeToFileTime(in, &ft))
		return fail(ERROR_INVALID_PARAMETER);
	if (tz) {
		if (FIELD(u16, tz, 70) || FIELD(u16, tz, 154))
			return fail(ERROR_NOT_SUPPORTED); /* custom DST transition rules */
		ft -= (i64)FIELD(int, tz, 0) * 600000000LL;
		return FileTimeToSystemTime(&ft, out);
	}
	t = seconds_of(ft);
	if (!localtime_r(&t, &tm))
		return fail(ERROR_INVALID_PARAMETER);
	put_time(out, &tm, in[7]);
	return 1;
}

/* Windows format runs and quoted literals. The only installed locale is
 * en-US. A size query includes the terminator. */
static int
format_date(int date, u32 flags, const u16 *in, const wc *fmt, wc *out, int room)
{
	static const char *const months[] = { "January", "February", "March",
	    "April", "May", "June", "July", "August", "September", "October",
	    "November", "December" };
	static const char *const days[] = { "Sunday", "Monday", "Tuesday",
	    "Wednesday", "Thursday", "Friday", "Saturday" };
	u16 st[8];
	u64 ft;
	int n = 0, quote = 0;

	if (room < 0 || (room && !out) || (date && fmt && flags))
		return fail(ERROR_INVALID_PARAMETER);
	if (!in)
		GetLocalTime(st);
	else {
		memcpy(st, in, sizeof(st));
		if (date) {
			memset(st + 4, 0, 8);
			if (!SystemTimeToFileTime(st, &ft) || !FileTimeToSystemTime(&ft, st) ||
			    st[3] != in[3])
				return fail(ERROR_INVALID_PARAMETER);
		} else if (st[4] > 23 || st[5] > 59 || st[6] > 59)
			return fail(ERROR_INVALID_PARAMETER);
	}
	if (!fmt && date)
		fmt = flags & 2 ? u"dddd, MMMM d, yyyy" :
		    flags & 8 ? u"MMMM yyyy" : u"M/d/yyyy";
	if (!fmt)
		fmt = flags & 8 ? u"HH:mm:ss" : u"h:mm:ss tt";
	while (*fmt) {
		int c = *fmt++, run = 1, v = -1, i;
		char buf[24];
		const char *text = NULL;

		if (c == '\'' && *fmt != '\'') {
			quote = !quote;
			continue;
		}
		if (c == '\'')
			fmt++;
		if (quote || c > 127 || !strchr(date ? "dMy" : "hHmst", c)) {
			if (n < room)
				out[n] = c;
			n++;
			continue;
		}
		while (*fmt == c) {
			fmt++;
			run++;
		}
		if (!date && ((c == 'm' && (flags & 1)) ||
		    (c == 's' && (flags & 3)) || (c == 't' && (flags & 12)))) {
			if (n)
				n--;
			continue;
		}
		switch (c) {
		case 'y': v = run <= 2 ? st[0] % 100 : st[0]; break;
		case 'M':
			if (run >= 3)
				text = months[st[1] - 1];
			v = st[1];
			break;
		case 'd':
			if (run >= 3)
				text = days[st[2]];
			v = st[3];
			break;
		case 'H': v = st[4]; break;
		case 'h': v = flags & 8 ? st[4] : (st[4] + 11) % 12 + 1; break;
		case 'm': v = st[5]; break;
		case 's': v = st[6]; break;
		case 't': text = st[4] < 12 ? "AM" : "PM"; break;
		}
		if (!text) {
			snprintf(buf, sizeof(buf), "%0*d", run > 4 ? 4 : run, v);
			text = buf;
		}
		for (i = 0; text[i] && !(run == 3 && c != 'y' && i == 3) &&
		    !(c == 't' && run == 1 && i == 1); i++) {
			if (n < room)
				out[n] = text[i];
			n++;
		}
	}
	if (room && room <= n)
		return fail(ERROR_INSUFFICIENT_BUFFER);
	if (room)
		out[n] = 0;
	return n + 1;
}
static W int
GetDateFormatW(u32 id, u32 flags, const u16 *st, const wc *fmt, wc *out, int n)
{ return format_date(1, flags, st, fmt, out, n); }
static W int
GetTimeFormatW(u32 id, u32 flags, const u16 *st, const wc *fmt, wc *out, int n)
{ return format_date(0, flags, st, fmt, out, n); }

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

const struct export sync_exports[] = {
	F(CreateEventA), F(CreateEventW), F(CreateEventExW), F(SetEvent),
	F(ResetEvent), F(CreateMutexA), F(CreateMutexW), F(CreateMutexExW),
	F(ReleaseMutex), F(CreateSemaphoreA), F(CreateSemaphoreW),
	F(CreateSemaphoreExW), F(ReleaseSemaphore), F(ResumeThread),
	F(SuspendThread), F(WaitForMultipleObjects),
	F(WaitForMultipleObjectsEx), F(WaitForSingleObject),
	F(WaitForSingleObjectEx), F(SignalObjectAndWait), F(Sleep), F(SleepEx),
	F(GetDateFormatW), F(GetTimeFormatW), F(SystemTimeToTzSpecificLocalTime),
	F(GetSystemTimeAsFileTime),
	{ "GetSystemTimePreciseAsFileTime", GetSystemTimeAsFileTime },
	F(GetTickCount), F(GetTickCount64), F(QueryPerformanceCounter),
	F(QueryPerformanceFrequency), F(FileTimeToSystemTime),
	F(SystemTimeToFileTime), F(GetSystemTime), F(GetLocalTime),
	F(FileTimeToLocalFileTime), F(LocalFileTimeToFileTime),
	F(CompareFileTime), F(FileTimeToDosDateTime), F(DosDateTimeToFileTime),
	F(GetTimeZoneInformation),
	END
};
