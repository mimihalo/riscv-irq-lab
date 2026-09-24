// SPDX-License-Identifier: GPL-2.0
/*
 * plic_latency.c — RISC-V PLIC interrupt latency profiler
 *
 * Measures nanosecond latency from IRQ assertion to first instruction of
 * irq_handler via ktime_get_raw_fast_ns(). Exposes results through debugfs.
 *
 * NOTE: rdcycle is NOT used. On SpacemiT X60 (K1 SoC), rdcycle returns
 * different physical counters in hrtimer vs hardirq context, making t1-t0
 * meaningless. ktime_get_raw_fast_ns() is consistent across all contexts.
 *
 * Trigger modes:
 *   GPIO loopback:  insmod plic_latency.ko input_gpio=<g> trigger_gpio=<g>
 *   Direct IRQ:     insmod plic_latency.ko irq_num=<n> trigger_gpio=<g>
 *   Manual trigger: echo 1 > /sys/kernel/debug/plic_latency/trigger
 *
 * Read results:
 *   cat /sys/kernel/debug/plic_latency/stats
 *   cat /sys/kernel/debug/plic_latency/histogram
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/atomic.h>
#include <linux/spinlock.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/sort.h>
#include <linux/math64.h>
#include <linux/gpio.h>
#include <linux/irq.h>
#include <linux/uaccess.h>

#define MODULE_NAME     "plic_latency"
#include "latency_stats.h"

MODULE_LICENSE("GPL v2");
MODULE_AUTHOR("riscv-irq-lab");
MODULE_DESCRIPTION("RISC-V PLIC interrupt latency profiler");

/* ------------------------------------------------------------------ */
/* Module parameters                                                    */
/* ------------------------------------------------------------------ */

static int irq_num = -1;
module_param(irq_num, int, 0444);
MODULE_PARM_DESC(irq_num, "IRQ number to profile (required)");

static int num_samples = 10000;
module_param(num_samples, int, 0444);
MODULE_PARM_DESC(num_samples, "Number of samples to collect");

static int warmup_samples = 100;
module_param(warmup_samples, int, 0444);
MODULE_PARM_DESC(warmup_samples, "Warm-up samples to discard");

/*
 * trigger_gpio: GPIO output pin connected to the IRQ input via loopback wire.
 * When set, an hrtimer fires at trigger_hz and toggles this pin, recording
 * t0 = ktime_get_raw_fast_ns() immediately before the gpio write.
 *
 * For SoC GPIOs (non-sleeping), gpio_set_value() in hrtimer context is safe.
 * Do NOT use GPIO expanders (I2C/SPI-based) here — they may sleep.
 */
static int trigger_gpio = -1;
module_param(trigger_gpio, int, 0444);
MODULE_PARM_DESC(trigger_gpio, "GPIO output for loopback trigger (-1 = disabled)");

static int trigger_hz = 1000;
module_param(trigger_hz, int, 0444);
MODULE_PARM_DESC(trigger_hz, "Auto-trigger rate in Hz (default 1000)");

/*
 * input_gpio: GPIO input pin connected to trigger_gpio via loopback wire.
 * When set, the module calls gpio_to_irq() internally to resolve the IRQ
 * number and registers an exclusive (non-shared) handler on that IRQ.
 * This is required for GPIO-sourced IRQs because the GPIO controller
 * registers the cascade IRQ (IRQ 13 on Orange Pi RV2) without IRQF_SHARED,
 * and each GPIO line has its own chained IRQ number from gpio_to_irq().
 */
static int input_gpio = -1;
module_param(input_gpio, int, 0444);
MODULE_PARM_DESC(input_gpio, "GPIO input pin for loopback IRQ (-1 = use irq_num directly)");

/* ------------------------------------------------------------------ */
/* Measurement state                                                    */
/* ------------------------------------------------------------------ */

static DEFINE_SPINLOCK(stats_lock);

static struct latency_stats stats;

/* t0: ktime_get_raw_fast_ns() timestamp recorded just before GPIO assertion */
static atomic64_t t0_cycles = ATOMIC64_INIT(0);

/* Legacy debugfs compatibility field; timestamps already use nanoseconds. */
static u64 cpu_freq_hz = 1000000000ULL;  /* default: 1 GHz */

static struct dentry *debugfs_dir;

/* hrtimer for GPIO auto-trigger */
static struct hrtimer trigger_timer;
static ktime_t trigger_period;

/* ------------------------------------------------------------------ */
/* Timestamp helper                                                     */
/*                                                                      */
/* SpacemiT X60 (K1 SoC) quirk: rdcycle returns different counters in  */
/* hrtimer (softirq) vs GPIO hardirq context — t0 and t1 end up on     */
/* different timebases, making raw delta meaningless. Additionally,     */
/* rdcycle is frozen during hardirq on this SoC.                        */
/*                                                                      */
/* Use ktime_get_raw_fast_ns() instead: consistent nanosecond wall-     */
/* clock across all kernel contexts (hardirq/softirq/process), no       */
/* privilege gating, and safe to call without locking.                  */
/*                                                                      */
/* cpu_freq_hz remains for compatibility and does not rescale ns.      */
/* ------------------------------------------------------------------ */

static inline u64 read_cycle(void)
{
	return ktime_get_raw_fast_ns();
}

/* ------------------------------------------------------------------ */
/* IRQ handler — t1 captured at entry                                  */
/* ------------------------------------------------------------------ */

static irqreturn_t latency_irq_handler(int irq, void *dev_id)
{
	u64 t1 = read_cycle();
	u64 t0;
	unsigned long flags;

	spin_lock_irqsave(&stats_lock, flags);
	/* Consume t0 under the same lock as reset, so reset cannot admit an
	 * already-claimed timestamp from the previous collection. */
	t0 = atomic64_xchg(&t0_cycles, 0);
	if (t0)
		latency_record(&stats, t1 - t0, num_samples);
	spin_unlock_irqrestore(&stats_lock, flags);
	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* GPIO auto-trigger via hrtimer                                        */
/* ------------------------------------------------------------------ */

static enum hrtimer_restart trigger_hrtimer_cb(struct hrtimer *timer)
{
	/*
	 * Set t0 BEFORE the GPIO write. Fast interrupt deliveries may arrive
	 * before the next instruction after the GPIO write, so setting t0 first
	 * prevents those samples from being discarded (t0==0 guard in handler).
	 * This adds a small fixed bias (ktime capture → GPIO assertion latency)
	 * which is measurable and can be calibrated separately.
	 */
	atomic64_set(&t0_cycles, read_cycle());
	gpio_set_value(trigger_gpio, 1);
	gpio_set_value(trigger_gpio, 0);

	hrtimer_forward_now(timer, trigger_period);
	return HRTIMER_RESTART;
}

/* ------------------------------------------------------------------ */
/* Percentile helper (operates on a sorted copy)                       */
/* ------------------------------------------------------------------ */

static int u64_cmp(const void *a, const void *b)
{
	u64 va = *(const u64 *)a;
	u64 vb = *(const u64 *)b;
	return (va > vb) - (va < vb);
}

static u64 percentile(u64 *sorted, u64 n, unsigned int pct)
{
	u64 idx;

	if (n == 0)
		return 0;
	idx = (n * pct) / 100;
	if (idx >= n)
		idx = n - 1;
	return sorted[idx];
}

/* ------------------------------------------------------------------ */
/* debugfs: stats                                                       */
/* ------------------------------------------------------------------ */

static int stats_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	u64 min, max, sum, sum_sq, count, mean, stddev;
	u64 p50, p95, p99;
	u64 *tmp;
	u64 n;

	/* Allocate before locking; aggregates and raw samples share one snapshot. */
	tmp = kvmalloc_array(num_samples, sizeof(u64), GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	spin_lock_irqsave(&stats_lock, flags);
	min    = stats.min_cycles;
	max    = stats.max_cycles;
	sum    = stats.sum_cycles;
	sum_sq = stats.sum_sq_cycles;
	count  = stats.count;
	n      = stats.count;
	memcpy(tmp, stats.samples, n * sizeof(u64));
	spin_unlock_irqrestore(&stats_lock, flags);

	mean = count ? div64_u64(sum, count) : 0;

	/* stddev = sqrt(E[x²] - E[x]²) */
	if (count > 1) {
		u64 ex2  = div64_u64(sum_sq, count);
		u64 ex_2 = mean * mean;
		stddev = (ex2 > ex_2) ? int_sqrt64(ex2 - ex_2) : 0;
	} else {
		stddev = 0;
	}

	/* Compute percentiles from a sorted copy of the raw sample buffer */
	p50 = p95 = p99 = 0;
	if (n > 0) {
		sort(tmp, n, sizeof(u64), u64_cmp, NULL);
		p50 = percentile(tmp, n, 50);
		p95 = percentile(tmp, n, 95);
		p99 = percentile(tmp, n, 99);
	}
	kvfree(tmp);

	seq_printf(m, "PLIC Latency Statistics (IRQ %d)\n", irq_num);
	seq_printf(m, "  samples  : %llu\n", count);
	seq_printf(m, "  limit    : %d\n", num_samples);
	seq_printf(m, "  min      : %llu ns\n", min);
	seq_printf(m, "  max      : %llu ns\n", max);
	seq_printf(m, "  mean     : %llu ns\n", mean);
	seq_printf(m, "  stddev   : %llu ns\n", stddev);
	seq_printf(m, "  p50      : %llu ns\n", p50);
	seq_printf(m, "  p95      : %llu ns\n", p95);
	seq_printf(m, "  p99      : %llu ns\n", p99);
	seq_puts(m, "  timebase : ktime_get_raw_fast_ns (cpu_freq_hz is legacy, unused)\n");

	return 0;
}

static int stats_open(struct inode *inode, struct file *file)
{
	return single_open(file, stats_show, NULL);
}

static const struct file_operations stats_fops = {
	.owner   = THIS_MODULE,
	.open    = stats_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

/* ------------------------------------------------------------------ */
/* debugfs: histogram                                                   */
/* ------------------------------------------------------------------ */

static int hist_show(struct seq_file *m, void *v)
{
	unsigned long flags;
	int i;

	seq_printf(m, "# ns_floor  count\n");

	spin_lock_irqsave(&stats_lock, flags);
	for (i = 0; i < HIST_BUCKETS; i++) {
		if (stats.histogram[i])
			seq_printf(m, "%8d  %llu\n",
				   i * HIST_BUCKET_NS, stats.histogram[i]);
	}
	spin_unlock_irqrestore(&stats_lock, flags);

	return 0;
}

static int hist_open(struct inode *inode, struct file *file)
{
	return single_open(file, hist_show, NULL);
}

static const struct file_operations hist_fops = {
	.owner   = THIS_MODULE,
	.open    = hist_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

/* ------------------------------------------------------------------ */
/* debugfs: reset                                                       */
/* ------------------------------------------------------------------ */

static ssize_t reset_write(struct file *file, const char __user *buf,
			   size_t count, loff_t *ppos)
{
	unsigned long flags;
	u64 *samples_ptr;

	spin_lock_irqsave(&stats_lock, flags);
	samples_ptr = stats.samples;               /* save the pointer */
	memset(&stats, 0, sizeof(stats));
	stats.samples          = samples_ptr;      /* restore the pointer */
	stats.warmup_remaining = warmup_samples;
	atomic64_set(&t0_cycles, 0);
	spin_unlock_irqrestore(&stats_lock, flags);
	pr_info(MODULE_NAME ": stats reset\n");
	return count;
}

static const struct file_operations reset_fops = {
	.owner = THIS_MODULE,
	.write = reset_write,
};

/* ------------------------------------------------------------------ */
/* debugfs: trigger (manual t0 injection for testing without GPIO)     */
/* ------------------------------------------------------------------ */

static ssize_t trigger_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	/*
	 * Writing anything here captures the current ktime as t0.
	 * The next IRQ delivery will compute latency from this point.
	 * Use for functional testing when GPIO loopback is not available.
	 */
	atomic64_set(&t0_cycles, read_cycle());
	return count;
}

static const struct file_operations trigger_fops = {
	.owner = THIS_MODULE,
	.write = trigger_write,
};

/* ------------------------------------------------------------------ */
/* Module init / exit                                                   */
/* ------------------------------------------------------------------ */

static int __init plic_latency_init(void)
{
	int ret;

	if (num_samples < 1 || num_samples > MAX_SAMPLES || warmup_samples < 0 ||
	    trigger_hz < 1 || trigger_hz > NSEC_PER_SEC)
		return -EINVAL;

	if (irq_num < 0 && input_gpio < 0) {
		pr_err(MODULE_NAME ": irq_num or input_gpio is required\n");
		return -EINVAL;
	}
	/*
	 * irq_num == 0: infrastructure smoke test mode.
	 * Skips request_irq() — only tests debugfs and parameter paths.
	 * Use on QEMU where IRQ sharing is not available.
	 */

	/* Allocate sample storage */
	stats.samples = kvmalloc_array(num_samples, sizeof(u64),
				       GFP_KERNEL | __GFP_ZERO);
	if (!stats.samples)
		return -ENOMEM;

	stats.warmup_remaining = warmup_samples;

	/*
	 * Resolve IRQ from input GPIO if requested.
	 * gpio_to_irq() returns the chained IRQ dedicated to this GPIO line —
	 * distinct from the GPIO controller's cascade IRQ — so we can register
	 * an exclusive (non-shared) handler without conflicting with the driver.
	 */
	if (input_gpio >= 0) {
		ret = gpio_request(input_gpio, MODULE_NAME "-input");
		if (ret) {
			pr_err(MODULE_NAME ": gpio_request(%d) for input failed: %d\n",
			       input_gpio, ret);
			kvfree(stats.samples);
			return ret;
		}
		gpio_direction_input(input_gpio);

		irq_num = gpio_to_irq(input_gpio);
		if (irq_num < 0) {
			pr_err(MODULE_NAME ": gpio_to_irq(%d) failed: %d\n",
			       input_gpio, irq_num);
			gpio_free(input_gpio);
			kvfree(stats.samples);
			return irq_num;
		}

		ret = irq_set_irq_type(irq_num, IRQ_TYPE_EDGE_RISING);
		if (ret) {
			pr_warn(MODULE_NAME ": irq_set_irq_type(%d, EDGE_RISING) failed: %d (continuing)\n",
				irq_num, ret);
		}

		pr_info(MODULE_NAME ": input GPIO%d → IRQ %d (rising edge)\n",
			input_gpio, irq_num);
	}

	/* Set up GPIO auto-trigger if requested */
	if (trigger_gpio >= 0) {
		ret = gpio_request(trigger_gpio, MODULE_NAME "-trigger");
		if (ret) {
			pr_err(MODULE_NAME ": gpio_request(%d) failed: %d\n",
			       trigger_gpio, ret);
			if (input_gpio >= 0)
				gpio_free(input_gpio);
			kvfree(stats.samples);
			return ret;
		}
		gpio_direction_output(trigger_gpio, 0);

		trigger_period = ktime_set(0, NSEC_PER_SEC / trigger_hz);
		hrtimer_init(&trigger_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
		trigger_timer.function = trigger_hrtimer_cb;
		hrtimer_start(&trigger_timer, trigger_period, HRTIMER_MODE_REL);

		pr_info(MODULE_NAME ": GPIO trigger enabled: gpio=%d at %d Hz\n",
			trigger_gpio, trigger_hz);
	}

	/* Register IRQ handler (skipped in smoke-test mode: irq_num == 0) */
	if (irq_num > 0) {
		/*
		 * GPIO-sourced IRQs (input_gpio >= 0) get their own dedicated
		 * chained IRQ line — register exclusive (flags=0).
		 * Legacy shared IRQs (irq_num passed directly) keep IRQF_SHARED.
		 */
		unsigned long irq_flags = (input_gpio >= 0) ? 0 : IRQF_SHARED;

		ret = request_irq(irq_num, latency_irq_handler, irq_flags,
				  MODULE_NAME, &stats);
		if (ret) {
			pr_err(MODULE_NAME ": failed to request IRQ %d: %d\n",
			       irq_num, ret);
			if (input_gpio >= 0)
				gpio_free(input_gpio);
			if (trigger_gpio >= 0) {
				hrtimer_cancel(&trigger_timer);
				gpio_free(trigger_gpio);
			}
			kvfree(stats.samples);
			return ret;
		}
	} else {
		pr_info(MODULE_NAME ": smoke-test mode (irq=0, no IRQ registered)\n");
	}

	/* Create debugfs entries */
	debugfs_dir = debugfs_create_dir(MODULE_NAME, NULL);
	debugfs_create_file("stats",       0444, debugfs_dir, NULL, &stats_fops);
	debugfs_create_file("histogram",   0444, debugfs_dir, NULL, &hist_fops);
	debugfs_create_file("reset",       0200, debugfs_dir, NULL, &reset_fops);
	debugfs_create_file("trigger",     0200, debugfs_dir, NULL, &trigger_fops);
	debugfs_create_u64("cpu_freq_hz",  0644, debugfs_dir, &cpu_freq_hz);

	pr_info(MODULE_NAME ": loaded, profiling IRQ %d (warmup=%d, max_samples=%d)\n",
		irq_num, warmup_samples, num_samples);
	return 0;
}

static void __exit plic_latency_exit(void)
{
	if (trigger_gpio >= 0) {
		hrtimer_cancel(&trigger_timer);
		gpio_set_value(trigger_gpio, 0);
		gpio_free(trigger_gpio);
	}
	debugfs_remove_recursive(debugfs_dir);
	if (irq_num > 0)
		free_irq(irq_num, &stats);
	if (input_gpio >= 0)
		gpio_free(input_gpio);
	kvfree(stats.samples);
	pr_info(MODULE_NAME ": unloaded\n");
}

module_init(plic_latency_init);
module_exit(plic_latency_exit);
