# Interrupt Latency Measurement Methodology

---

## What We Are Measuring

```
  t0: Device asserts IRQ (GPIO toggled by test harness)
  t1: timestamp captured at first instruction of irq_handler

  Latency = t1 - t0  (nanoseconds)
```

The gap covers:

- GPIO controller registering the edge and asserting the PLIC line
- PLIC arbitration (claim/pending bit lookup)
- Hart trap entry (pipeline flush, PC redirect to `stvec`)
- Linux trap entry stub (`handle_exception` in `arch/riscv/kernel/entry.S`)
- `irq_enter()` → GPIO controller chained IRQ handler → `generic_handle_irq()` → our handler

---

## Measurement Strategy

### Hardware Side: GPIO Loopback

```
CPU ──[hrtimer softirq]──► gpio_set_value(OUT) ──► wire ──► GPIO_IN ──► PLIC ──► irq_handler
                                t0 here                                              t1 here
```

- **t0** = `ktime_get_raw_fast_ns()` captured just before `gpio_set_value(OUT, 1)`
- **t1** = `ktime_get_raw_fast_ns()` captured as the first statement inside the registered handler
- Wire propagation delay is < 10 ns — negligible vs. software latency

The output GPIO is driven by a kernel `hrtimer` at a configurable rate. The input GPIO
is claimed via `gpio_request()` + `gpio_to_irq()`, giving a dedicated chained IRQ line
(not the shared cascade IRQ). The handler is registered exclusive (flags = 0).

### Software Side: Timer Source

**`ktime_get_raw_fast_ns()` is used in place of `rdcycle`.**

Rationale: the SpacemiT X60 core (K1 SoC) exhibits a critical quirk where `rdcycle`
returns values from different physical counters depending on execution context:

| Context | `rdcycle` source | Frequency |
|---------|-----------------|-----------|
| hrtimer callback (softirq) | `time` CSR (wall-clock ref) | ~26 MHz |
| GPIO hardirq handler | `cycle` CSR (CPU cycles) | frozen / inconsistent |

This makes `t1 - t0` meaningless as a cycle count — the subtraction crosses two
unrelated timebases. Additionally, `rdcycle` is observed to return a **frozen value**
(no increment) when called from GPIO hardirq context on this SoC and vendor kernel
(6.6.63-ky). The root cause is likely `mcounteren.CY` management by the vendor OpenSBI
or a quirk in the X60 pipeline's counter visibility in hardirq.

`ktime_get_raw_fast_ns()` is safe in all kernel contexts (hardirq, softirq, process),
reads from the kernel's monotonic raw clock (driven by the same RISC-V `time` CSR in
both contexts), and returns consistent nanosecond values.

**Display**: `cpu_freq_hz` is set to `1_000_000_000` so the stats' "cy" column is an
identity conversion (1 cy = 1 ns). The columns are labeled "cy" for historical reasons
but contain nanoseconds.

> **Portability note**: On boards where `rdcycle` works correctly in both contexts
> (e.g., SiFive U74 / JH7110, QEMU), `read_cycle()` can be reverted to the `rdcycle`
> asm and `cpu_freq_hz` set to the actual CPU frequency. The module parameter `cpu_freq_hz`
> is writable for this purpose.

---

## Measured Results — SpacemiT K1 (Orange Pi RV2)

**Hardware**: Orange Pi RV2, SpacemiT K1, 8× X60 cores @ 1.6 GHz  
**Kernel**: 6.6.63-ky (vendor)  
**Setup**: GPIO71 (Pin 11, output trigger) loopback wire → GPIO72 (Pin 13, input IRQ 103)  
**Timing**: `ktime_get_raw_fast_ns()`; `cpu_freq_hz = 1_000_000_000` (ns units)  
**Warmup**: 50–200 discarded samples per run  

### Summary Table

| Rate | Samples | min (ns) | p50 (ns) | mean (ns) | stddev (ns) | p95 (ns) | p99 (ns) | max (ns) | >12.8 µs |
|------|---------|----------|----------|-----------|-------------|----------|----------|----------|----------|
| 100 Hz | 2,450 | 2,833 | 2,916 | 3,889 | 3,440 | 12,500 | 19,083 | 47,750 | 4.9% |
| 500 Hz | 5,904 | 3,875 | 4,000 | 4,681 | 2,428 |  9,583 | 17,375 | 24,625 | 2.7% |
| 1000 Hz | 5,808 | 2,666 | 2,750 | 3,468 | 2,452 |  7,584 | 13,958 | 39,916 | 1.5% |

### Histogram (100 Hz run, 100 ns buckets, major bins only)

```
  ns range    count  (% of 2450)
  2800–2900:   1122  (45.8%)  ← fast-path mode
  2900–3000:    428  (17.5%)
  3000–3100:    419  (17.1%)
  3100–5000:    247  (10.1%)  ← scheduler jitter onset
  5000–12700:   112   (4.6%)  ← OS noise (timer IRQs, softirqs)
  >12800:       121   (4.9%)  ← preemption / cache-cold tail
```

### Histogram (1000 Hz run — interrupt path "warm")

```
  ns range    count  (% of 5808)
  2600–2700:     14   (0.2%)
  2700–2800:   3683  (63.4%)  ← dominant fast-path mode
  2800–2900:    990  (17.0%)
  2900–3000:    199   (3.4%)
  3000–12700:   836  (14.4%)  ← jitter tail
  >12800:        86   (1.5%)  ← preemption tail (much smaller at higher rate)
```

### Analysis

**Fast-path latency: ~2.7–4.0 µs** depending on cache warmth.

The distribution is clearly bimodal:

1. **Sharp peak at 2.7–4.0 µs** — the interrupt path is cache-hot. At 1000 Hz, 80%+ of
   samples fall in a 200 ns window. This is the achievable latency when the interrupt
   controller, PLIC registers, and kernel interrupt dispatch code are in L1/L2 cache.

2. **Long tail to ~50 µs** — scheduler preemption, timer tick landing on the critical path,
   or a cache-cold state after a long idle. These represent 1.5–4.9% of samples depending
   on trigger rate.

**Rate effect**: Higher trigger rates keep the interrupt path cache-warm, compressing
the tail significantly (p95: 12.5 µs → 7.6 µs from 100 Hz to 1000 Hz).

**Overhead components** (estimated from min latency of ~2.7 µs):

| Component | Estimated cost |
|-----------|---------------|
| GPIO controller edge detection → PLIC assertion | ~200 ns |
| PLIC arbitration (pending bit scan, claim) | ~300–500 ns |
| RISC-V trap entry (pipeline flush, stvec jump) | ~200–400 ns |
| Linux `handle_exception` → `generic_handle_irq` chain | ~500–800 ns |
| GPIO cascade handler → our handler dispatch | ~500–800 ns |
| `ktime_get_raw_fast_ns()` overhead (t0 + t1) | ~200–400 ns |
| **Total fast path** | **~2.7 µs** |

---

## PLIC Threshold Impact Experiment

The threshold register controls which interrupt priorities can preempt the current hart.

| Threshold | Expected behavior |
|-----------|------------------|
| 0 | All IRQs pass through — baseline |
| 1 | IRQs with priority = 1 blocked |
| 3 | IRQs with priority ≤ 3 blocked |
| 6 | Only priority 7 can interrupt |
| 7 | All IRQs blocked |

Planned experiment (pending kernel module extension):
1. Set threshold via MMIO write to SpacemiT PLIC context register
2. Run N=5000 trigger/capture cycles per threshold level
3. Record min/p50/p95/p99/stddev
4. Compare to baseline — quantifies the threshold preemption penalty

---

## Real-Time Suitability Assessment

For **Klipper stepper control** at 250 kHz (4 µs period):

| Metric | Measured (1000 Hz) | RT budget (4 µs period) | Assessment |
|--------|--------------------|------------------------|------------|
| p50 | 2,750 ns | 4,000 ns | ✓ fits in one period |
| p95 | 7,584 ns | 4,000 ns | ✗ 1.9× over budget |
| p99 | 13,958 ns | 4,000 ns | ✗ 3.5× over budget |
| max | 39,916 ns | 4,000 ns | ✗ 10× over budget |

**Conclusion**: stock kernel (6.6.63-ky) is unsuitable for 250 kHz hard real-time without:
1. `PREEMPT_RT` patch (reduces p99 to < 100 µs typically)
2. `isolcpus=` + `irqaffinity=` to pin the stepper hart
3. Raising PLIC priority of the stepper GPIO above all other sources
4. Disabling frequency scaling (`performance` governor)

---

## Known Noise Sources

1. **Timer interrupts** (Linux HZ=250 on 6.6.63-ky): tick every 4 ms. When the tick
   interrupt lands on the critical path, it delays GPIO IRQ delivery by one PLIC arbitration
   round — visible as the 4–12 µs secondary cluster in histograms.

2. **Wi-Fi / network activity** (dhd driver on K1): `wlan0` link events appear in dmesg;
   driver softirqs can delay GPIO IRQ delivery. Disconnect Wi-Fi for cleanest measurements.

3. **Cache state** (cold vs. warm): the 2.7 µs fast path requires both the PLIC registers
   and the kernel IRQ dispatch code to be in L1 cache. After long idle, first interrupt is
   always cache-cold. Use warmup samples (`warmup_samples=100+`).

4. **PLIC claim contention** (8-core K1): all 8 harts share the same PLIC pending array.
   Under multi-hart IRQ load, the claim read becomes a serialization point. Not measured
   here (single-hart loopback), but relevant for the scaling study.

5. **Frequency scaling**: K1 uses cpufreq. Set `performance` governor before measurement:
   ```bash
   echo performance | tee /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor
   ```

---

## Reproducing These Results

```bash
# On the build host:
make -C riscv-irq-lab orangepi
scp riscv-irq-lab/src/latency-profiler/plic_latency.ko root@<board>:~
scp riscv-irq-lab/scripts/run-latency-test.sh root@<board>:~

# On the board (wire GPIO71 Pin 11 → GPIO72 Pin 13):
KO=~/plic_latency.ko bash ~/run-latency-test.sh \
    --input-gpio 72 --gpio 71 --hz 1000 --samples 5000

# Or load directly:
insmod ~/plic_latency.ko input_gpio=72 trigger_gpio=71 \
    trigger_hz=1000 warmup_samples=200 num_samples=5000
echo 1000000000 > /sys/kernel/debug/plic_latency/cpu_freq_hz
sleep 6
cat /sys/kernel/debug/plic_latency/stats
cat /sys/kernel/debug/plic_latency/histogram
```

---

## debugfs Interface

```
/sys/kernel/debug/plic_latency/
    stats                     — min/max/mean/stddev/p50/p95/p99 (ns)
    histogram                 — latency distribution in 100 ns buckets (0–12.8 µs + overflow)
    reset                     — w: clear accumulated stats
    trigger                   — w: manual t0 injection (testing without GPIO)
    cpu_freq_hz               — rw: 1_000_000_000 for ns mode; set to CPU Hz for cycle mode
    diag_last_hrtimer_rdcycle — last timestamp stored as t0 by hrtimer
    diag_t0_zero_count        — handler calls where t0 was already 0 (spurious)
    diag_handler_total        — total handler invocations
    diag_delta_too_large      — samples rejected: delta > 5 ms
    diag_last_delta           — last delta seen (even if rejected)
    diag_last_t1              — last t1 from handler
    diag_last_t0_in_handler   — last t0 seen in handler
```
