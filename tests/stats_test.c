#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64;
#include "../src/latency-profiler/latency_stats.h"
int main(void)
{
    u64 *samples = calloc(MAX_SAMPLES, sizeof(u64));
    assert(samples);
    struct latency_stats s = {.samples=samples, .warmup_remaining=1};
    latency_record(&s, 5000001, 3);
    assert(s.warmup_remaining == 1);
    latency_record(&s, 99, 3);
    latency_record(&s, 0, 3);
    latency_record(&s, 100, 3);
    latency_record(&s, 200, 3);
    for (int i=0; i<MAX_SAMPLES+10; i++) latency_record(&s, 5000000, 3);
    assert(s.count == 3 && s.min_cycles == 0 && s.max_cycles == 200);
    assert(s.sum_cycles == 300 && s.sum_sq_cycles == 50000);
    assert(s.histogram[0] == 1 && s.histogram[1] == 1 && s.histogram[2] == 1);
    assert(samples[0] == 0 && samples[1] == 100 && samples[2] == 200);
    memset(&s, 0, sizeof(s)); s.samples=samples;
    for (int i=0; i<MAX_SAMPLES+10; i++) latency_record(&s, 5000000, MAX_SAMPLES);
    assert(s.count == MAX_SAMPLES);
    assert(s.sum_sq_cycles == 2500000000000000000ULL);
    free(samples);
    puts("PASS: warmup, cap, raw/aggregate/histogram population and overflow bound");
}
