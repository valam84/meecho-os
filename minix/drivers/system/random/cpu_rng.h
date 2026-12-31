/*
cpu_rng.h

Randomness from the processor itself, for a PC (x86_64).
*/

#ifndef CPU_RNG_H
#define CPU_RNG_H

/* Seed the pool, or say why not.  On any other machine: ENODEV, silently. */
int cpurng_init(void);

/* A little more; nothing where there is no source. */
void cpurng_feed(void);

#endif /* CPU_RNG_H */
