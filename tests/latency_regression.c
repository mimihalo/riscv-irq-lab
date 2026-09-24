/* Guest-only regression module. Uses smoke mode, never requests a hardware IRQ. */
#include <linux/module.h>
#undef module_init
#undef module_exit
#define module_init(fn) static int (*subject_init)(void) = fn
#define module_exit(fn) static void (*subject_exit)(void) = fn
/* Exercise cleanup from init; retain that code in .text for this test module. */
#undef __exit
#define __exit
#include "../src/latency-profiler/plic_latency.c"

#define CHECK(test) do { if (!(test)) { pr_err("IRQ-LAB-TEST FAIL: %s\n", #test); ret=-EINVAL; goto out; } } while (0)
int __init init_module(void)
{
    struct seq_file m = {};
    char *before = NULL;
    size_t before_size;
    int ret, i;
    irq_num = 0;
    num_samples = 0;
    if (subject_init() != -EINVAL) return -EINVAL;
    num_samples = MAX_SAMPLES+1;
    if (subject_init() != -EINVAL) return -EINVAL;
    num_samples = 3;
    warmup_samples = 1;
    ret = subject_init();
    if (ret) return ret;
    m.buf = kzalloc(PAGE_SIZE, GFP_KERNEL);
    m.size = PAGE_SIZE;
    CHECK(m.buf);
    for (i=0; i<20; i++) {
        atomic64_set(&t0_cycles, read_cycle() - 100);
        latency_irq_handler(0, &stats);
    }
    CHECK(stats.count == 3);
    CHECK(stats.warmup_remaining == 0);
    cpu_freq_hz = 1000000000ULL;
    CHECK(stats_show(&m, NULL) == 0);
    CHECK(strnstr(m.buf, "samples  : 3", m.count));
    CHECK(strnstr(m.buf, "limit    : 3", m.count));
    CHECK(!strnstr(m.buf, " cy ", m.count));
    before_size = m.count;
    before = kmemdup(m.buf, before_size, GFP_KERNEL);
    CHECK(before);
    m.count = 0;
    cpu_freq_hz = 2000000000ULL;
    CHECK(stats_show(&m, NULL) == 0);
    CHECK(m.count == before_size && !memcmp(m.buf, before, before_size));
    CHECK(reset_write(NULL, NULL, 1, NULL) == 1);
    CHECK(stats.count == 0 && stats.sum_cycles == 0 && stats.warmup_remaining == 1);
    CHECK(atomic64_read(&t0_cycles) == 0);
    m.count = 0;
    CHECK(stats_show(&m, NULL) == 0);
    CHECK(strnstr(m.buf, "samples  : 0", m.count));
    CHECK(strnstr(m.buf, "p99      : 0 ns", m.count));
    pr_info("IRQ-LAB-TEST PASS: handler cap, snapshot, reset, parameter validation\n");
out:
    kfree(before);
    kfree(m.buf);
    subject_exit();
    return ret;
}
void __exit cleanup_module(void) {}
