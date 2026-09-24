# plic_latency

Linux module measuring elapsed **nanoseconds** from a recorded trigger timestamp
to a point inside its IRQ handler with `ktime_get_raw_fast_ns()`. GPIO loopback
includes the GPIO write/path and Linux handler dispatch, not only PLIC arbitration.

```sh
make KDIR=/path/to/built/riscv-linux ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-
# Choose valid GPIOs and wire output to input on the board first:
sudo insmod plic_latency.ko input_gpio=45 trigger_gpio=44 \
  trigger_hz=1000 num_samples=10000 warmup_samples=100
cat /sys/kernel/debug/plic_latency/stats
cat /sys/kernel/debug/plic_latency/histogram
echo 1 | sudo tee /sys/kernel/debug/plic_latency/reset
sudo rmmod plic_latency
```

Parameters are `irq_num` (Linux IRQ; direct shared-IRQ mode), `input_gpio`,
`trigger_gpio`, `trigger_hz`, `num_samples` and `warmup_samples`.
`irq_num=0` activates smoke mode: no IRQ is registered, so manually writing
`trigger` cannot produce a sample. With a real IRQ, the next handler invocation
consumes a manual trigger timestamp; elapsed user delays are part of that sample.

`num_samples` must be 1–100000; warmup must be nonnegative. Samples exceeding 5 ms
are rejected. After warmup, exactly the first `num_samples` accepted samples form
all aggregates, percentiles and histogram counts. Later interrupts do not alter
that population. Reset clears statistics, restores warmup and begins a new batch;
the GPIO timer continues running so reset does not need to restart it.

`stats` takes aggregates and raw values in one locked snapshot. Output values are
already ns. The old writable `cpu_freq_hz` debugfs file remains for script
compatibility but has no effect; there is no cycle-mode conversion. `trigger_hz`
is set at load time because the timer period is initialized then.

The histogram's last bucket includes all accepted values >=12700 ns. Percentile
reads may return ENOMEM if their bounded scratch allocation fails; they do not
silently substitute zero percentiles.
