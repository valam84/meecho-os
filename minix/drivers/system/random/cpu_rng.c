/*
 * Randomness from the processor itself, for a PC.
 *
 * A PC has no generator to find in a device tree, and the times of its
 * interrupts fill the pool in hours, not seconds; until then /dev/random
 * answers EAGAIN and whatever wants keys fails.  Two sources, both used:
 *
 * - RDRAND, where the processor has it (Intel since 2012, AMD since 2015).
 *   Some AMD processors answer the same number for ever after a suspend, so
 *   one that repeats itself is not used.
 *
 * - How long a short walk through memory takes, in ticks of the TSC, over
 *   and over.  It is never twice the same: caches, refresh of the memory,
 *   the other processors and interrupts all have a hand in it.  This is all
 *   that older processors have, the test laptop's among them (A10-5745M).
 *
 * The times are given to the pool as samples (random_update), which counts
 * one bit for each and drops those that follow from the ones before; they
 * go round all pools, of which the first alone counts towards the seed.
 * RDRAND's words count in full.  Neither goes out as it came: what is read
 * from /dev/random is the pool's.
 */

#include <minix/drivers.h>

#include "random.h"
#include "cpu_rng.h"

#ifdef __x86_64__

#include <string.h>

#define WALK_SIZE	(64 * 1024)	/* more than a first-level cache */
#define WALK_STEPS	64
#define SAMPLES		256		/* times taken in one go */
#define SEED_SECS	2		/* no longer than this for a first seed */
#define RDRAND_WORDS	4		/* 256 bits */

static int have_rdrand, have_times;
static volatile u8_t walk[WALK_SIZE];

static int
rdrand(u64_t *v)
{
	unsigned char ok;
	int i;

	/* Empty for the moment is allowed; ten times in a row is not. */
	for (i = 0; i < 10; i++) {
		__asm__ volatile("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok) :
		    : "cc");
		if (ok)
			return 1;
	}
	return 0;
}

static int
rdrand_present(void)
{
	u32_t a = 1, b, c = 0, d;
	u64_t v, last;
	int i, same;

	__asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
	if (!(c & (1U << 30)) || !rdrand(&last))
		return 0;
	for (i = same = 0; i < 4; i++) {
		if (!rdrand(&v))
			return 0;
		same += v == last;
		last = v;
	}
	return same == 0;
}

static u64_t
ticks(void)
{
	u32_t lo, hi;

	__asm__ volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) : :
	    "memory");
	return (u64_t)hi << 32 | lo;
}

/*
 * Take SAMPLES times and give them to the pool.  Returns how many differ
 * from the one before: a processor (or an emulator) on which they do not is
 * a clock, not a source.
 */
static int
take_times(void)
{
	static rand_t t[SAMPLES];
	static u32_t at;
	u64_t start, end;
	int i, j, differ;

	start = ticks();
	for (i = differ = 0; i < SAMPLES; i++) {
		for (j = 0; j < WALK_STEPS; j++) {
			walk[at]++;
			at = (at * 5 + 12345 + (u32_t)start) % WALK_SIZE;
		}
		end = ticks();
		t[i] = (rand_t)(end - start);
		start = end;
		if (i > 0 && t[i] != t[i - 1])
			differ++;
	}
	if (differ >= SAMPLES / 2)
		random_update(RND_CPU, t, SAMPLES);
	memset(t, 0, sizeof(t));
	return differ;
}

void
cpurng_feed(void)
{
	u64_t v[RDRAND_WORDS];
	int i;

	if (have_times)
		(void)take_times();
	if (have_rdrand) {
		for (i = 0; i < RDRAND_WORDS; i++)
			if (!rdrand(&v[i]))
				return;
		random_putbytes(v, sizeof(v));
		memset(v, 0, sizeof(v));
	}
}

int
cpurng_init(void)
{
	clock_t start, now;
	int n;

	have_rdrand = rdrand_present();
	have_times = take_times() >= SAMPLES / 2;

	/* The times first, so that they are in the seed whatever RDRAND is. */
	start = now = getticks();
	for (n = 0; have_times && !random_isseeded() &&
	    now - start < SEED_SECS * sys_hz(); n++) {
		(void)take_times();
		now = getticks();
	}
	cpurng_feed();

	printf("random: %s, %s, %d times in %u ms%s\n",
	    have_rdrand ? "RDRAND" : "no RDRAND",
	    have_times ? "memory timing" : "memory timing is constant",
	    n * SAMPLES, (unsigned)((now - start) * 1000 / sys_hz()),
	    random_isseeded() ? "" : "; not seeded yet");
	return have_rdrand || have_times ? OK : ENODEV;
}

#else /* !__x86_64__ */

int cpurng_init(void) { return ENODEV; }
void cpurng_feed(void) { }

#endif
