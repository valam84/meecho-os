/*
 * Threads.  One of a Windows program is one of libpthread's, which the kernel
 * runs like any process; what makes it a Windows thread is its own block of
 * facts (the TEB, which GS points at), its thread-local memory and the calls
 * every DLL gets when it starts and ends.
 */
#include "gui.h"
#include <machine/sysarch.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define THREAD_ATTACH	2
#define THREAD_DETACH	3
#define SMALLEST_STACK	(256UL << 10)	/* libc's printf is on it too */

struct thread the_first = { .id = 1 };
__thread struct thread *me = &the_first;
struct thread *threads = &the_first;	/* under lock() */
static int living = 1;			/* have not begun to end */
int running = 1;			/* may still wake somebody */
static u32 last_id;

typedef W u32 (*thread_main)(void *);

struct start {
	struct thread *t;
	thread_main f;
	void *arg;
};

/* The block of a thread whose stack is at stack. */
void
fill_block(struct thread *t, u8 *stack, u64 size)
{
	u8 *b = t->block;

	FIELD(u8 *, b, 0x08) = stack + size;
	FIELD(u8 *, b, 0x10) = stack;
	FIELD(u8 *, b, 0x30) = b;
	FIELD(u64, b, 0x40) = getpid();
	FIELD(u64, b, 0x48) = t->id;
	FIELD(u8 **, b, 0x58) = t->tls;
	FIELD(u8 *, b, 0x60) = peb;
	FIELD(u8 *, b, 0x1478) = stack;
	if (t->object == NULL) {
		t->object = new_object(H_THREAD);
		t->object->refs = 1;
		t->object->pid = t->id;
	}
}

void
use_block(void)
{
	void *b = me->block;

	if (sysarch(X86_64_SET_GSBASE, &b) != 0)
		die("this kernel keeps no GS base for a process");
}

/* The first thread has the number of the process. */
void
first_thread(u8 *block)
{
	the_first.id = last_id = getpid();
	the_first.block = block;
}

static void __dead
end_thread(u32 code)
{
	struct thread *t = me, **p;
	void *own = t->own_block;
	struct object *o = t->object;
	void *v;
	int i;

	/* The last one takes the process with it. */
	if (__sync_sub_and_fetch(&living, 1) == 0)
		leave(code);
	queue_ended();
	lock();
	for (i = 0; i < 64; i++)
		if ((v = t->fls[i]) != NULL && fls_callback[i] != NULL) {
			t->fls[i] = NULL;
			fls_callback[i](v);
		}
	notify_thread(THREAD_DETACH);
	for (p = &threads; *p != t; p = &(*p)->next)
		;
	*p = t->next;
	free_tls(t);
	unlock(NULL);
	thread_ended(o, code, t->id);
	lock();
	let_go(o);
	if (t->closes_itself != NULL)
		close_handle(t->closes_itself);
	unlock(NULL);
	free(own);
	if (t != &the_first)
		free(t);
	pthread_exit(NULL);
}

static void *
begin(void *p)
{
	struct start s = *(struct start *)p;
	pthread_attr_t a;
	void *stack = NULL;
	size_t size = 0;

	free(p);
	me = s.t;
	if (pthread_getattr_np(pthread_self(), &a) == 0) {
		pthread_attr_getstack(&a, &stack, &size);
		pthread_attr_destroy(&a);
	}
	FIELD(u8 *, teb, 0x08) = (u8 *)stack + size;
	FIELD(u8 *, teb, 0x10) = FIELD(u8 *, teb, 0x1478) = stack;
	use_block();
	wait_resumed(me->object);
	lock();
	notify_thread(THREAD_ATTACH);
	unlock(NULL);
	end_thread(s.f(s.arg));
}

/* flags: 4, begin suspended; 0x10000, the size is the reservation. */
static HANDLE
new_thread(u64 stack, thread_main f, void *arg, u32 flags, u32 *id, int own)
{
	struct start *s = malloc(sizeof(*s));
	struct thread *t = calloc(1, sizeof(*t));
	u64 usual = FIELD(u64, the_program->base,
	    FIELD(u32, the_program->base, 0x3c) + 24 + 72);
	pthread_attr_t a;
	pthread_t thread;
	HANDLE h;
	u32 tid;
	int r;

	if (s == NULL || t == NULL ||
	    posix_memalign(&t->own_block, PAGE, 0x2000) != 0)
		return fail(ERROR_NOT_ENOUGH_MEMORY), NULL;
	memset(t->own_block, 0, 0x2000);
	t->block = t->own_block;
	if (stack == 0 || (!(flags & 0x10000) && stack < usual))
		stack = usual;
	if (stack < SMALLEST_STACK)
		stack = SMALLEST_STACK;
	*s = (struct start){ t, f, arg };

	lock();
	tid = t->id = ++last_id;
	fill_block(t, NULL, 0);
	t->object->suspended = (flags & 4) != 0;
	make_tls(t);
	t->next = threads;
	threads = t;
	h = new_handle(t->object);
	if (own)
		t->closes_itself = h;
	__sync_add_and_fetch(&living, 1);
	__sync_add_and_fetch(&running, 1);
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, ROUND(stack, PAGE));
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	r = pthread_create(&thread, &a, begin, s);
	pthread_attr_destroy(&a);
	TRACE("thread %u: %s", tid, r == 0 ? "starts" : strerror(r));
	if (r != 0) {
		threads = t->next;
		__sync_sub_and_fetch(&living, 1);
		__sync_sub_and_fetch(&running, 1);
		close_handle(h);
		let_go(t->object);
		free_tls(t);
		free(t->own_block);
		free(t);
		free(s);
		h = NULL;
	}
	unlock(NULL);
	if (r != 0)
		return fail(win_error(r)), NULL;
	if (id != NULL)
		*id = tid;
	return h;
}

static W HANDLE
CreateThread(void *sa, u64 stack, thread_main f, void *arg, u32 flags, u32 *id)
{
	return new_thread(stack, f, arg, flags, id, 0);
}
W void ExitThread(u32 code) { end_thread(code); }

/* The C run-time's: 0 and errno for a failure; _beginthread() says -1. */
static W u64
c_beginthreadex(void *sa, u32 stack, thread_main f, void *arg, u32 flags,
    u32 *id)
{
	HANDLE h = new_thread(stack, f, arg, flags, id, 0);

	if (h == NULL)
		crt_errno = 11;
	return (u64)h;
}

static W i64
c_beginthread(thread_main f, u32 stack, void *arg)
{
	HANDLE h = new_thread(stack, f, arg, 0, NULL, 1);

	if (h == NULL)
		crt_errno = 11;
	return h != NULL ? (i64)h : -1;
}
static W void c_endthread(void) { end_thread(0); }

static W BOOL
QueueUserWorkItem(thread_main f, void *arg, u32 flags)
{
	return new_thread(0, f, arg, 0, NULL, 1) != NULL;
}

static W HANDLE GetCurrentThread(void) { return THIS_THREAD; }
static W u32 GetCurrentThreadId(void) { return me->id; }
static W u32
GetThreadId(HANDLE h)
{
	struct object *o = object_of(h, H_THREAD);

	return o != NULL ? o->pid : 0;
}

static W HANDLE
OpenThread(u32 access, BOOL inherit, u32 id)
{
	struct thread *t;
	LOCKED;

	for (t = threads; t != NULL; t = t->next)
		if (t->id == id)
			return new_handle(t->object);
	return fail(ERROR_INVALID_PARAMETER), NULL;
}

static W BOOL
GetExitCodeThread(HANDLE h, u32 *code)
{
	struct object *o = object_of(h, H_THREAD);

	if (o == NULL)
		return 0;
	*code = o->done ? o->status : 259;	/* STILL_ACTIVE */
	return 1;
}

/* Which threads go first is the system's business so far. */
static W BOOL SetThreadPriority(HANDLE h, int p) { return 1; }
static W int GetThreadPriority(HANDLE h) { return 0; }
static W BOOL SetThreadPriorityBoost(HANDLE h, BOOL off) { return 1; }
static W u64 SetThreadAffinityMask(HANDLE h, u64 mask)
{ return (1ULL << processors()) - 1; }
static W u32 SetThreadDescription(HANDLE h, const wc *name) { return 0; }
static W u32 SetThreadIdealProcessor(HANDLE h, u32 n) { return 0; }
static W BOOL SwitchToThread(void) { return sched_yield() == 0; }
static W u32 GetCurrentProcessorNumber(void) { return 0; }

static W BOOL
GetThreadTimes(HANDLE h, u64 *made, u64 *ended, u64 *kernel, u64 *user)
{
	if (object_of(h, H_THREAD) == NULL)
		return 0;
	*made = *ended = *kernel = *user = 0;
	return 1;
}

static W BOOL
DisableThreadLibraryCalls(HANDLE h)
{
	struct module *m = module_at(h);

	if (m != NULL)
		m->no_thread_calls = 1;
	return m != NULL;
}

/* ---- thread and fibre slots ---- */

static u64 tls_taken, fls_taken;
fls_end fls_callback[64];

#define TLS(t)	(&FIELD(void *, (t)->block, 0x1480))

/* A slot is NULL in every thread when somebody gets it. */
static u32
take_slot(u64 *taken, int fibre)
{
	struct thread *t;
	u32 i;

	for (i = 0; i < 64; i++)
		if (!(*taken >> i & 1)) {
			*taken |= 1ULL << i;
			for (t = threads; t != NULL; t = t->next)
				(fibre ? t->fls : TLS(t))[i] = NULL;
			return i;
		}
	fail(ERROR_NOT_ENOUGH_MEMORY);
	return 0xffffffff;
}

static W u32 TlsAlloc(void) { LOCKED; return take_slot(&tls_taken, 0); }
static W u32
FlsAlloc(fls_end callback)
{
	u32 i;
	LOCKED;

	if ((i = take_slot(&fls_taken, 1)) < 64)
		fls_callback[i] = callback;
	return i;
}

static void *
get_slot(void **slots, u32 i)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER), NULL;
	last_error = 0;
	return slots[i];
}
static W void *TlsGetValue(u32 i) { return get_slot(TLS(me), i); }
static W void *FlsGetValue(u32 i) { return get_slot(me->fls, i); }

static BOOL
set_slot(void **slots, u32 i, void *v)
{
	if (i >= 64)
		return fail(ERROR_INVALID_PARAMETER);
	slots[i] = v;
	return 1;
}
static W BOOL TlsSetValue(u32 i, void *v) { return set_slot(TLS(me), i, v); }
static W BOOL FlsSetValue(u32 i, void *v) { return set_slot(me->fls, i, v); }

static W BOOL
TlsFree(u32 i)
{
	LOCKED;

	if (i >= 64 || !(tls_taken >> i & 1))
		return fail(ERROR_INVALID_PARAMETER);
	tls_taken &= ~(1ULL << i);
	return 1;
}

static W BOOL
FlsFree(u32 i)
{
	struct thread *t;
	void *v;
	LOCKED;

	if (i >= 64 || !(fls_taken >> i & 1))
		return fail(ERROR_INVALID_PARAMETER);
	for (t = threads; t != NULL && fls_callback[i] != NULL; t = t->next)
		if ((v = t->fls[i]) != NULL) {
			t->fls[i] = NULL;
			fls_callback[i](v);
		}
	fls_callback[i] = NULL;
	fls_taken &= ~(1ULL << i);
	return 1;
}

/* There is no interface for reading another LWP's register state. */
static W BOOL
GetThreadContext(HANDLE h, void *ctx)
{
	if (!ctx)
		return fail(ERROR_INVALID_PARAMETER);
	if (h != (HANDLE)-2 && !object_of(h, H_THREAD))
		return fail(ERROR_INVALID_HANDLE);
	return fail(ERROR_NOT_SUPPORTED);
}

const struct export thread_exports[] = {
	F(GetThreadContext),
	F(CreateThread), F(ExitThread), F(QueueUserWorkItem),
	{ "_beginthread", c_beginthread }, { "_beginthreadex", c_beginthreadex },
	{ "_endthread", c_endthread }, { "_endthreadex", ExitThread },
	{ "RtlExitUserThread", ExitThread },
	F(GetCurrentThread), F(GetCurrentThreadId), F(GetThreadId),
	F(OpenThread), F(GetExitCodeThread), F(SetThreadPriority),
	F(GetThreadPriority), F(SetThreadPriorityBoost),
	F(SetThreadAffinityMask), F(SetThreadDescription),
	F(SetThreadIdealProcessor), F(SwitchToThread),
	F(GetCurrentProcessorNumber), F(GetThreadTimes),
	F(DisableThreadLibraryCalls),
	F(TlsAlloc), F(TlsGetValue), F(TlsSetValue), F(TlsFree),
	F(FlsAlloc), F(FlsGetValue), F(FlsSetValue), F(FlsFree),
	END
};
