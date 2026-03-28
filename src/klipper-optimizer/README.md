# klipper-optimizer

> **Status: Planned** — design complete; depends on `latency-profiler` data for threshold selection.

## Problem

Klipper's stepper motor control requires deterministic IRQ delivery at ~250 kHz (4 µs period). On a busy SoC, network and USB interrupts compete with stepper timer interrupts, causing step timing jitter that results in layer inconsistencies and "Timer too close" errors in Klipper logs.

```
Klipper host (RISC-V SoC)
  ├── Hart 0: Linux scheduler + USB host + Wi-Fi
  ├── Hart 1: Klipper Python process + stepper timer IRQ ← contention here
  ├── Hart 2: idle (irqbalance may assign anything here)
  └── Hart 3: idle

Problem: USB interrupt (high traffic) shares Hart 1 with the stepper timer.
USB IRQ latency ~50 µs tail creates step timing error > 2 µs → Klipper aborts.
```

## Root Cause Analysis

The Linux `irqbalance` daemon distributes IRQs across harts for throughput. For real-time workloads, throughput optimization is the wrong objective — **determinism** is.

Three layers of interference:

1. **PLIC level**: USB and stepper IRQs have equal priority (both = 1 by default). PLIC serves them in source-ID order when simultaneous.
2. **Hart level**: no hart isolation — the scheduler can run any thread on any hart, polluting the stepper hart's cache.
3. **Kernel level**: `irqflags`-based nesting means a USB interrupt can delay stepper handler entry even with the stepper already pending.

## Solution Design

### Step 1: Profile First

Run `latency-profiler` on the stepper timer IRQ with USB active:

```bash
# Identify IRQ numbers
cat /proc/interrupts | grep -E "timer|xhci|mmc"

# Profile stepper timer IRQ (e.g., IRQ 32) with USB traffic running
sudo insmod ../latency-profiler/plic_latency.ko irq=32 samples=50000
sudo cat /sys/kernel/debug/plic_latency/stats
```

Target: P99 < 2 µs at 1 GHz. If P99 > 2 µs, proceed to Step 2.

### Step 2: IRQ Affinity — Isolate by Hart

Pin the stepper timer IRQ to Hart 2 (dedicated), and move USB/Wi-Fi to Hart 0/1:

```bash
# Assign stepper timer IRQ to Hart 2 (CPU 2)
echo 4 | sudo tee /proc/irq/32/smp_affinity      # bitmask: CPU2 = bit 2 = 0x4

# Move USB IRQ off Hart 2
USB_IRQ=$(cat /proc/interrupts | grep xhci | awk '{print $1}' | tr -d ':')
echo 3 | sudo tee /proc/irq/${USB_IRQ}/smp_affinity  # CPU0+1 = 0x3

# Move Wi-Fi off Hart 2
WIFI_IRQ=$(cat /proc/interrupts | grep wlan | awk '{print $1}' | tr -d ':')
echo 3 | sudo tee /proc/irq/${WIFI_IRQ}/smp_affinity
```

Isolate Hart 2 from the scheduler (add to kernel cmdline):
```
isolcpus=2 nohz_full=2 rcu_nocbs=2
```

### Step 3: PLIC Priority Tuning

Raise stepper timer IRQ priority above USB/Wi-Fi at the PLIC level:

```bash
# Set stepper timer (source 32) to priority 6
# Set USB/Wi-Fi to priority 2
# Requires plic-inspector or direct MMIO write via kernel module

sudo ./plic-inspector --set-priority 32=6 --set-priority ${USB_IRQ}=2
```

With threshold=0 on Hart 2, priority 6 > priority 2 ensures the stepper handler is never delayed by a simultaneously-pending USB interrupt.

### Step 4: Validate

Re-run `latency-profiler` with all mitigations applied. Expected improvement:

| Metric | Before | After |
|--------|--------|-------|
| P99 latency | ~50 µs | < 5 µs |
| Max latency | ~200 µs | < 10 µs |
| Jitter (stddev) | ~15 µs | < 1 µs |

Cross-validate with Klipper: `grep "Timer too close" /tmp/klippy.log` should show 0 occurrences during a 1-hour print.

## Automation Script

The optimizer ships a single script that applies all mitigations after profiling:

```bash
sudo ./klipper-optimize.sh \
    --stepper-irq 32 \
    --isolate-hart 2 \
    --stepper-priority 6 \
    --noise-priority 2
```

The script:
1. Reads current IRQ assignments from `/proc/interrupts`
2. Applies `smp_affinity` for all identified IRQs
3. Writes PLIC priorities via the companion kernel module
4. Verifies isolation with a 1000-sample latency measurement
5. Emits a summary with pass/fail against 2 µs P99 target

## Why This is a PLIC Problem, not a Kernel Problem

The common advice is to use `PREEMPT_RT` for real-time on Linux. That solves **scheduler** preemption latency. It does not solve **PLIC arbitration latency** when two IRQs are simultaneously pending:

- `PREEMPT_RT` makes kernel code preemptible — it does not change how PLIC selects between pending IRQs
- PLIC's tie-breaking rule (lowest source ID wins) is opaque to the scheduler
- The PLIC threshold register is the correct hardware mechanism to enforce IRQ priority — but Linux does not use it dynamically

This project demonstrates that hardware-level IRQ management (PLIC priority + IRQ affinity) outperforms software-only approaches for this workload class.

## Relevant Klipper Log Patterns

```
# Step timing error — IRQ latency exceeded 4 µs budget
Transition to shutdown state: Timer too close

# Recoverable jitter — still printed, not fatal
Stats: mcu 'mcu' 74 max_stepper_error=0.000003 ...
                                               ↑ 3 µs — borderline
```

## Board Notes

**VisionFive 2 (JH7110)**:
- 4× SiFive U74 (in-order) @ 1.0–1.5 GHz
- Timer IRQ source: 32 (CLINT-adjacent, verify with dtsi)
- USB IRQ: 101 (xhci_hcd, via DWC3 on JH7110)
- Recommended: isolate Hart 3 (Hart 0 handles SBI/M-mode)

**QEMU `virt`** (development/CI):
- Functional test only — QEMU timing is not representative of real IRQ latency
- Use for verifying affinity assignment and priority writes take effect
