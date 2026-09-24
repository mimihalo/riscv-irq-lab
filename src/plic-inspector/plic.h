/* SPDX-License-Identifier: MIT */
/*
 * plic.h — PLIC register layout and accessor macros
 *
 * Offsets per RISC-V Platform-Level Interrupt Controller Specification v1.0.0
 * All accesses are 32-bit word-aligned MMIO reads/writes.
 */

#ifndef PLIC_H
#define PLIC_H

#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Register offsets                                                     */
/* ------------------------------------------------------------------ */

/* Source priority: one 32-bit word per source (bits [2:0] used, 0 = disabled) */
#define PLIC_PRIORITY_OFF(src)     ((src) * 4)

/* Pending bits: 1 bit per source, packed into 32-bit words */
#define PLIC_PENDING_OFF(word)     (0x001000 + (word) * 4)

/*
 * Interrupt enable: 1 bit per source per context, packed into 32-bit words.
 * Context numbering is platform-specific; use DT interrupts-extended order.
 * Each context occupies 0x80 bytes (enough for 1024 sources).
 */
#define PLIC_ENABLE_OFF(ctx, word) (0x002000 + (ctx) * 0x80 + (word) * 4)

/*
 * Priority threshold per context: interrupts with priority <= threshold
 * are masked for that context.
 */
#define PLIC_THRESHOLD_OFF(ctx)    (0x200000 + (ctx) * 0x1000)

/*
 * Claim/complete register per context.
 * READ  → highest-priority pending+enabled IRQ (0 if none — spurious)
 * WRITE → complete: clear pending bit, re-enable source for future delivery
 *
 * WARNING: reading claim atomically claims the interrupt. plic-inspector
 * does NOT read this register during normal display to avoid consuming
 * pending interrupts. Only write-back (complete) path touches it.
 */
#define PLIC_CLAIM_OFF(ctx)        (0x200004 + (ctx) * 0x1000)

/* ------------------------------------------------------------------ */
/* Register accessors (requires mmapped PLIC base)                     */
/* ------------------------------------------------------------------ */

static inline uint32_t plic_read(const volatile void *base, uint32_t off)
{
	return *((const volatile uint32_t *)((const char *)base + off));
}

static inline void plic_write(volatile void *base, uint32_t off, uint32_t val)
{
	*((volatile uint32_t *)((char *)base + off)) = val;
}

/* ------------------------------------------------------------------ */
/* Helper: test/set/clear individual bits in PLIC bit-arrays           */
/* ------------------------------------------------------------------ */

static inline int plic_pending(const volatile void *base, int src)
{
	uint32_t word = plic_read(base, PLIC_PENDING_OFF(src / 32));
	return (word >> (src % 32)) & 1;
}

static inline int plic_enabled(const volatile void *base, int ctx, int src)
{
	uint32_t word = plic_read(base, PLIC_ENABLE_OFF(ctx, src / 32));
	return (word >> (src % 32)) & 1;
}

static inline uint32_t plic_priority(const volatile void *base, int src)
{
	return plic_read(base, PLIC_PRIORITY_OFF(src));
}

static inline void plic_set_priority(volatile void *base, int src, uint32_t prio)
{
	plic_write(base, PLIC_PRIORITY_OFF(src), prio & 0x7);
}

static inline uint32_t plic_threshold(const volatile void *base, int ctx)
{
	return plic_read(base, PLIC_THRESHOLD_OFF(ctx));
}

static inline void plic_set_threshold(volatile void *base, int ctx, uint32_t thr)
{
	plic_write(base, PLIC_THRESHOLD_OFF(ctx), thr & 0x7);
}

/* ------------------------------------------------------------------ */
/* Board presets                                                        */
/* ------------------------------------------------------------------ */

#define PLIC_MAX_SOURCES  1023
#define PLIC_MAX_CONTEXTS 16
#define PLIC_MAX_HARTS    8
#define PLIC_MMAP_SIZE    (4 * 1024 * 1024)   /* 4 MB covers all registers */

struct plic_board {
	const char *name;
	uint64_t    base;
	int         num_harts;
	int         num_sources;
	int         hart_ids[PLIC_MAX_HARTS];
	int         smode_contexts[PLIC_MAX_HARTS];
};

static const struct plic_board plic_boards[] = {
	{ "milkvmars",   0x0C000000, 4, 136, {1,2,3,4}, {2,4,6,8} },
	{ "qemu",        0x0C000000, 4, 127, {0,1,2,3}, {1,3,5,7} },
	{ "orangepirv2", 0xe0000000, 8, 159, {0,1,2,3,4,5,6,7}, {1,3,5,7,9,11,13,15} },  /* K1: 159 sources, 16 contexts (8 harts×2 modes) */
	/*
	 * T-HEAD TH1520 (Lichee Pi 4A): 4× C910 cores, PLIC at 0xE4000000.
	 * C910 is OoO; use this board for AIA vs PLIC latency comparison.
	 * Ref: TH1520 datasheet §12.2
	 */
	{ "th1520",      0xE4000000, 4, 64, {0,1,2,3}, {1,3,5,7} },
	{ .name = NULL }
};

/* Preset positions are not Linux CPU IDs. Verify against the running DT. */
static inline int plic_smode_ctx(const struct plic_board *board, int index)
{
    return index >= 0 && index < board->num_harts ? board->smode_contexts[index] : -1;
}

#endif /* PLIC_H */
