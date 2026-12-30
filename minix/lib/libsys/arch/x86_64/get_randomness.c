#include <minix/type.h>
#include <minix/minlib.h>
#include <minix/sysutil.h>

/*
 * The low half of the cycle counter is what an interrupt's arrival time adds
 * to the pool. The i386 version reads both halves through casts of unsigned
 * long, which are 64 bits here and would leave half of each unset.
 */
void
get_randomness(struct k_randomness *rand, int source)
{
	u32_t tsc_high, tsc_low;
	int r_next;

	source %= RANDOM_SOURCES;
	if (rand->bin[source].r_size >= RANDOM_ELEMENTS)
		return;
	r_next = rand->bin[source].r_next;
	read_tsc(&tsc_high, &tsc_low);
	rand->bin[source].r_buf[r_next] = tsc_low;
	rand->bin[source].r_size++;
	rand->bin[source].r_next = (r_next + 1) % RANDOM_ELEMENTS;
}
