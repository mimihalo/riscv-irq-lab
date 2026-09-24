/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LATENCY_STATS_H
#define LATENCY_STATS_H
/* Included after kernel types (or equivalent test types). Caller holds lock.
 * limit is validated as 1..MAX_SAMPLES by init. With delta <=5 ms, the
 * maximum sum of squares is 2.5e18, which fits in u64.
 */
#define HIST_BUCKETS 128
#define HIST_BUCKET_NS 100
#define MAX_SAMPLES 100000

struct latency_stats {
	u64 min_cycles, max_cycles, sum_cycles, sum_sq_cycles, count;
	u64 warmup_remaining;
	u64 *samples;
	u64 histogram[HIST_BUCKETS];
};

static inline void latency_record(struct latency_stats *s, u64 delta, int limit)
{
	unsigned int bucket;
	if (delta > 5000000ULL || s->count >= (u64)limit) return;
	if (s->warmup_remaining) { s->warmup_remaining--; return; }
	if (!s->count || delta < s->min_cycles) s->min_cycles = delta;
	if (delta > s->max_cycles) s->max_cycles = delta;
	s->samples[s->count++] = delta;
	s->sum_cycles += delta;
	s->sum_sq_cycles += delta * delta;
	bucket = (unsigned int)delta / HIST_BUCKET_NS;
	if (bucket >= HIST_BUCKETS) bucket = HIST_BUCKETS - 1;
	s->histogram[bucket]++;
}
#endif
