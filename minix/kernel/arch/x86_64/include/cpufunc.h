#ifndef _X86_64_KERNEL_CPUFUNC_H
#define _X86_64_KERNEL_CPUFUNC_H

#include <sys/types.h>
#include <machine/vm.h>

#define barrier()	__asm__ volatile("mfence" ::: "memory")

static inline u64_t read_cr0(void)
{ u64_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline void write_cr0(u64_t v)
{ __asm__ volatile("mov %0, %%cr0" :: "r"(v) : "memory"); }
static inline u64_t read_cr2(void)
{ u64_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
static inline u64_t read_cr3(void)
{ u64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
/* Also drops every TLB entry that is not global. */
static inline void write_cr3(u64_t v)
{ __asm__ volatile("mov %0, %%cr3" :: "r"(v) : "memory"); }
static inline u64_t read_cr4(void)
{ u64_t v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
static inline void write_cr4(u64_t v)
{ __asm__ volatile("mov %0, %%cr4" :: "r"(v) : "memory"); }
static inline void clts(void)
{ __asm__ volatile("clts"); }

static inline void refresh_tlb(void)
{ write_cr3(read_cr3()); }

static inline u64_t rdmsr(u32_t msr)
{
	u32_t lo, hi;

	__asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
	return ((u64_t)hi << 32) | lo;
}

static inline void wrmsr(u32_t msr, u64_t v)
{
	__asm__ volatile("wrmsr" :: "c"(msr), "a"((u32_t)v),
	    "d"((u32_t)(v >> 32)) : "memory");
}

static inline void cpuid_count(u32_t leaf, u32_t sub, u32_t r[4])
{
	__asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]),
	    "=d"(r[3]) : "a"(leaf), "c"(sub));
}

/* Ordered against what precedes it, so that an interval is an interval. */
static inline u64_t rdtsc_ordered(void)
{
	u32_t lo, hi;

	__asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
	return ((u64_t)hi << 32) | lo;
}

static inline void stac(void) { __asm__ volatile("stac" ::: "memory"); }
static inline void clac(void) { __asm__ volatile("clac" ::: "memory"); }

#endif
