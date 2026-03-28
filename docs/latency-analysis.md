# Interrupt Latency Measurement Methodology

---

## What We Are Measuring

```
  t0: Device asserts IRQ (GPIO toggled by test harness)
  t1: rdcycle captured at first instruction of irq_handler

  Latency = t1 - t0 (in cycles, convert via CPU frequency)
```

The gap covers:
- PLIC arbitration time
- Hart trap entry (pipeline flush, PC redirect to stvec)
- Linux trap entry stub (`handle_exception` in `arch/riscv/kernel/entry.S`)
- `irq_enter()` + `generic_handle_irq()` until user handler is called

---

## Measurement Strategy

### Hardware Side: Trigger Generation

Use a second GPIO pin as the trigger, toggled by a kernel timer or a dedicated test thread:

```
CPU ──[timer IRQ]──► toggle GPIO_OUT ──► physical loopback ──► GPIO_IN ──► PLIC ──► irq_handler
                         t0 recorded here                                     t1 recorded here
```

`t0` = `rdcycle` captured immediately after the GPIO write instruction.
`t1` = `rdcycle` captured as the first instruction inside the registered IRQ handler.

The physical loopback wire introduces a fixed propagation delay (< 10 ns on same PCB), which is negligible compared to software latency but can be calibrated out.

### Software Side: rdcycle Capture

```c
static inline uint64_t rdcycle_inline(void)
{
    uint64_t cycles;
    asm volatile ("rdcycle %0" : "=r"(cycles));
    return cycles;
}
```

On RV64, `rdcycle` is a single CSR read. On RV32, use `rdcycleh` + `rdcycle` pair with overflow check.

**Trap entry overhead**: the kernel saves all registers before calling the C handler. This is unavoidable software latency (~30–60 cycles on current RISC-V implementations). We measure it separately and subtract it from the total.

---

## PLIC Threshold Impact Experiment

The threshold register controls which interrupt priorities can preempt the current hart. We sweep it and measure:

| Threshold | Expected behavior |
|-----------|------------------|
| 0 | All IRQs pass through — baseline |
| 1 | IRQs with priority = 1 blocked |
| 3 | IRQs with priority ≤ 3 blocked |
| 6 | Only priority 7 can interrupt |
| 7 | All IRQs blocked |

For each threshold value:
1. Set threshold via MMIO write
2. Run N=10000 trigger/capture cycles
3. Record min, max, mean, stddev, P99 latency
4. Plot CDF of latency distribution

---

## Metrics to Report

| Metric | Description | Target (real-time) |
|--------|-------------|-------------------|
| Min latency | Best-case, pipeline warm | < 5 µs |
| P50 latency | Median — typical workload | < 10 µs |
| P99 latency | Tail — worst 1% | < 50 µs |
| Max latency | Absolute worst case | < 100 µs |
| Jitter (stddev) | Cycle-to-cycle variation | < 2 µs |

For Klipper stepper control: the motion planner issues step pulses at ~250 kHz (4 µs period). Any IRQ latency above ~2 µs contributes to step timing error.

## Known Noise Sources

1. **Timer interrupts**: Linux HZ=250 means a timer IRQ every 4 ms. Mask by raising threshold > timer IRQ priority during measurement windows.
2. **TLB shootdowns**: IPIs cause inter-hart noise. Pin measurement to a single isolated hart via `isolcpus=` kernel parameter.
3. **Cache state**: First trigger after a long idle will have cache-cold penalty. Warm-up with 100 discarded triggers before recording.
4. **Frequency scaling**: Disable cpufreq during measurement (`performance` governor or `cpufreq-set -g performance`).

---

## debugfs Interface (target API)

```
/sys/kernel/debug/plic_latency/
    stats           — human-readable summary (min/max/mean/p99/stddev)
    raw             — raw cycle counts, one per line (last 1000 samples)
    threshold       — r/w: current PLIC threshold for test context
    trigger_irq     — w: IRQ number to use as trigger source
    reset           — w: any write clears accumulated stats
    histogram       — latency histogram in 100 ns buckets
```
