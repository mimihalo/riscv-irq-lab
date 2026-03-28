# Implementation Plan

## Module × Board Matrix

Which modules run on which hardware, and what each combination produces.

| Module | QEMU | Milk-V Mars | Orange Pi RV2 | ESP32-C3 |
|--------|:----:|:-----------:|:-------------:|:--------:|
| `latency-profiler` | CI only | **primary** | compare | — |
| `plic-inspector` | dev/debug | **primary** | compare | — |
| `klipper-optimizer` | — | **primary** | — | — |
| `aia-compat` | **primary** (AIA) | baseline | — | — |
| `esp32-baseline` | — | — | — | **primary** |
| `side-channel` | — | **primary** | compare | — |

Legend: **primary** = main data source; compare = cross-arch data point; CI only = correctness only, not timing.

---

## M0 — Environment Setup

Everything else blocks on this.

### QEMU

```bash
# Cross-toolchain (Debian/Ubuntu)
sudo apt install gcc-riscv64-linux-gnu

# Build minimal kernel for riscv64 virt
make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- defconfig
make ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- -j$(nproc)

# Boot check (PLIC mode)
qemu-system-riscv64 -M virt -smp 4 -m 512M \
  -kernel arch/riscv/boot/Image \
  -append "console=ttyS0 earlycon" \
  -nographic

# AIA mode check
qemu-system-riscv64 -M virt,aia=aplic-imsic -smp 4 -m 512M \
  -kernel arch/riscv/boot/Image \
  -append "console=ttyS0 earlycon" \
  -nographic
```

Required kernel config additions:
```
CONFIG_RISCV_AIA=y
CONFIG_RISCV_AIA_IMSIC=y
CONFIG_DEBUG_FS=y        # for /sys/kernel/debug/
CONFIG_KPROBES=y         # optional: for latency-profiler alternative hook
```

### Milk-V Mars

```bash
# Verify kernel headers are installed
ls /lib/modules/$(uname -r)/build/Makefile

# If missing, build from source matching running kernel version
# or install distro-provided kernel-dev package

# Confirm PLIC is live
grep plic /proc/iomem
# expected: 0c000000-0fffffff : sifive,plic-1.0.0

# GPIO loopback wire: connect GPIO[0] → GPIO[1] (pins vary by carrier board)
# Verify GPIO numbers
cat /sys/kernel/debug/gpio | grep -A2 "gpio-0\|gpio-1"
```

### Orange Pi RV2

```bash
# Same as Milk-V Mars, but verify PLIC base from DTS first
grep -r "interrupt-controller" /sys/firmware/devicetree/base/soc/ 2>/dev/null \
  | head -5

# SpacemiT K1 may use vendor kernel — confirm version
uname -r
# If < 6.6, some latency-profiler features may need backport
```

### ESP32-C3

```bash
# ESP-IDF setup
git clone --recursive https://github.com/espressif/esp-idf.git ~/esp-idf
cd ~/esp-idf && ./install.sh esp32c3
source ~/esp-idf/export.sh

# Verify JTAG (built-in USB-JTAG on ESP32-C3)
openocd -f board/esp32c3-builtin.cfg -c "init; halt; reg pc; shutdown"

# Confirm RV32 core
idf.py -p /dev/ttyUSB0 monitor
# In IDF shell: help → should show RISC-V register names (a0, s0, etc.)
```

**M0 done when**: all four boards can boot to a known-good state and the cross-toolchain produces a loadable kernel module (Linux boards) or flashable firmware (ESP32-C3).

---

## M1 — `latency-profiler`: Baseline IRQ Latency

**Target boards**: Milk-V Mars (primary), QEMU (CI)
**Dependency**: M0

### What to build

Kernel module (`plic_latency.ko`) that:
1. Hooks into the registered IRQ handler for a chosen source
2. Captures `rdcycle` at handler entry (`t1`)
3. A companion kernel timer toggles a GPIO output (`t0`) and records `rdcycle` immediately after the `gpio_set_value()` write
4. Subtracts: `latency = t1 − t0`
5. Accumulates min/max/mean/stddev/histogram, exposed via debugfs

See [src/latency-profiler/](../src/latency-profiler/) for the existing code skeleton and [docs/latency-analysis.md](latency-analysis.md) for measurement methodology.

### Milestone deliverables

- [ ] Module loads/unloads cleanly on Milk-V Mars (Linux 6.1+)
- [ ] `stats` debugfs entry shows plausible numbers (min > 100 cycles, max < 100k cycles)
- [ ] Threshold sweep: 7 data points (threshold 0–6), N=10000 each
- [ ] QEMU CI: module builds and loads; stats file is readable (numbers not meaningful)

### Expected data (Milk-V Mars, U74 @ 1.0 GHz)

| Threshold | P50 | P99 | Notes |
|-----------|-----|-----|-------|
| 0 | ~500 cy | ~2000 cy | all IRQs pass through |
| 3 | ~500 cy | ~800 cy | USB (priority 2) masked |
| 6 | ~500 cy | ~600 cy | only priority-7 IRQs compete |

If P99 at threshold=0 exceeds ~5000 cy (5 µs at 1 GHz), investigate USB interrupt storm.

---

## M2 — `plic-inspector`: Register State TUI

**Target boards**: Milk-V Mars (primary), QEMU (debug), Orange Pi RV2 (verify)
**Dependency**: M0, PLIC base addresses confirmed from M0

### What to build

Userspace TUI (ncurses) that mmaps the PLIC MMIO region and displays:
- Per-source: priority, pending bit, enable bits per hart
- Per-hart: threshold, last claimed IRQ ID
- Refreshes at ~10 Hz

Backend options (see [src/plic-inspector/README.md](../src/plic-inspector/README.md)):
- `--devmem`: direct `/dev/mem` mmap, needs `CONFIG_STRICT_DEVMEM=n`
- `--kmod`: companion kernel module for safe MMIO access (preferred)

### Milestone deliverables

- [ ] Displays live data on Milk-V Mars with correct IRQ source names (from `/proc/interrupts`)
- [ ] Priority write (`+/-` keys) verifiable via `cat /proc/interrupts` change in delivery count
- [ ] Threshold write verifiable: raise threshold above USB priority → USB IRQ count stops incrementing on that hart
- [ ] Orange Pi RV2: boots with correct PLIC base (may require `--dtb-base` flag until K1 mainline DTS lands)

---

## M3 — `klipper-optimizer`: Stepper IRQ Determinism

**Target board**: Milk-V Mars only (needs real GPIO loopback + Klipper installed)
**Dependency**: M1 (needs latency data to select threshold value), M2 (for live verification)

### What to build

Shell script + small C helper that:
1. Reads `/proc/interrupts` to identify stepper timer and noise IRQs
2. Applies `smp_affinity` to isolate stepper IRQ to Hart 3
3. Writes PLIC priority: stepper=6, USB/Wi-Fi=2 (via kernel module)
4. Runs a 1000-sample latency measurement and reports pass/fail vs. 2 µs P99 target
5. Optionally: sets kernel cmdline hints for next boot (`isolcpus=3 nohz_full=3`)

See [src/klipper-optimizer/README.md](../src/klipper-optimizer/README.md) for the full 4-step procedure.

### Milestone deliverables

- [ ] P99 latency on stepper IRQ drops below 2 µs after optimization (from ~50 µs baseline)
- [ ] `grep "Timer too close" /tmp/klippy.log` returns 0 during a 30-minute print test
- [ ] Script is idempotent: safe to run twice, reverts cleanly on `--restore`

---

## M4 — Orange Pi RV2: Cross-Microarchitecture Comparison

**Target board**: Orange Pi RV2
**Dependency**: M1 working on Milk-V Mars

### Goal

Run the same `latency-profiler` workload on Orange Pi RV2 (8-core K1). Compare:
- Per-hart baseline latency (U74 in-order vs X60 in-order — pipeline depth difference)
- Multi-hart PLIC contention at 4 vs 8 harts active: does P99 grow super-linearly?

### Measurement plan

```
Experiment: IPI storm + IRQ contention
  - 4-hart run: pin stress-ng to harts 0–3, measure IRQ latency on hart 4
  - 8-hart run: pin stress-ng to harts 0–7, measure IRQ latency on hart 0
  - Plot: P99 latency vs. number of harts under load
```

If PLIC claim register contention is significant, the 8-hart P99 should be measurably higher
than the 4-hart P99. This is the quantitative argument for AIA.

### Milestone deliverables

- [ ] `latency-profiler` builds and runs on K1 (may need DTS fixup for GPIO source ID)
- [ ] 4-hart vs 8-hart contention data collected (N=10000 each)
- [ ] Comparison table: Milk-V Mars (U74×4) vs Orange Pi RV2 (X60×8) side-by-side

---

## M5 — `aia-compat`: PLIC vs AIA Latency Gap

**Target**: QEMU (both modes, controlled A/B), Orange Pi RV2 (if AIA support confirmed)
**Dependency**: M0 (QEMU AIA kernel config)

### Measurement

Same GPIO loopback latency setup as M1, but:
- Run A: QEMU with PLIC, handler reads `claim` MMIO
- Run B: QEMU with AIA/IMSIC, handler reads `topei` CSR

Expected result on QEMU: ordering is correct (CSR < MMIO) but cycle counts are not real.
Document this explicitly. Real hardware (TH1520 or future AIA board) needed for absolute numbers.

### Milestone deliverables

- [ ] Both QEMU modes boot with correct interrupt controller
- [ ] `aia_latency.ko` module loads in AIA mode, same debugfs interface as `plic_latency.ko`
- [ ] Comparison script produces side-by-side histogram for PLIC vs AIA paths
- [ ] Clear documentation: "QEMU relative ordering only — hardware numbers pending"

---

## M6 — `esp32-baseline`: Bare-Metal Trap Entry Study

**Target board**: ESP32-C3 only
**Dependency**: M0 (ESP-IDF setup)

### Goal

Measure the **minimum possible IRQ latency** on a RISC-V core with no OS and no PLIC:
raw trap vector entry time from GPIO assertion to first ISR instruction.

This is the theoretical floor. Every µs above this floor in M1's data = cost of PLIC + Linux.

### What to build

ESP-IDF component (`components/irq_baseline/`) that:
1. Configures a GPIO input with rising-edge interrupt via Interrupt Matrix
2. A hardware timer toggles a GPIO output at 10 kHz → loopback to input
3. ISR captures `rdcycle` at entry (`t1`), timer ISR captures at toggle (`t0`)
4. Streams `t1 − t0` samples over UART (115200 baud)
5. Host-side Python script collects and plots histogram

### Key differences from M1 (Linux/PLIC)

```
M1 (Linux/PLIC):
  GPIO toggle → PLIC pending[n] → hart eip → handle_exception (save ~30 regs)
             → irq_enter() → generic_handle_irq() → user handler
  Total overhead: ~400–800 cycles

M6 (bare-metal):
  GPIO toggle → Interrupt Matrix routes to CPU → mtvec → ISR (no context save)
  Total overhead: ~8–15 cycles
```

The gap (~400 cycles @ 160 MHz = ~2.5 µs) is the combined cost of PLIC arbitration
and Linux trap entry. Documenting this gap answers: "what would a real-time RISC-V
microkernel gain by bypassing Linux?"

### Milestone deliverables

- [ ] Firmware builds, flashes, and produces UART output
- [ ] Baseline latency histogram: min, P50, P99, max (N=100000)
- [ ] RV32 `rdcycle` 32-bit wrap handled correctly (overflow detection)
- [ ] Comparison table: ESP32-C3 bare-metal vs. Milk-V Mars Linux/PLIC

---

## M7 — `side-channel`: Interrupt Timing Leakage PoC

**Target board**: Milk-V Mars (primary, shared L2), Orange Pi RV2 (compare, larger shared cache)
**Dependency**: M1 (measurement infrastructure), M2 (for IRQ control)

See [docs/side-channel.md](side-channel.md) for threat model and experiment design.

### Milestone deliverables

- [ ] Phase 1: >3σ separation between cache-hot and cache-cold handler execution times
- [ ] Phase 2: demonstrate secret-dependent timing signal (AES T-table access pattern)
- [ ] Phase 3 (optional): repeat on Orange Pi RV2 — does larger L2 reduce or increase signal?

---

## Cross-Cutting: Architecture Awareness Report

After M1 + M4 data exists, produce a single comparison document:

```
docs/results/arch-comparison.md
  - Measurement conditions (kernel version, governor, isolcpus)
  - Milk-V Mars: U74 in-order, 4 harts, PLIC — latency table
  - Orange Pi RV2: X60 in-order, 8 harts, PLIC — latency table
  - QEMU: PLIC vs AIA relative ordering
  - ESP32-C3: bare-metal floor
  - Commentary: what each number means architecturally
```

This is the portfolio artifact. One page of data from four boards, with analysis — not a
benchmark runner that produces a score, but an engineer's investigation that produces
understanding.

---

## Milestone Schedule

| Milestone | Board(s) | Target |
|-----------|---------|--------|
| M0 | all four | ✓ environment confirmed |
| M1 | QEMU + Milk-V Mars | latency-profiler data, threshold sweep |
| M2 | Milk-V Mars | plic-inspector live on hardware |
| M3 | Milk-V Mars | klipper P99 < 2 µs confirmed |
| M4 | Orange Pi RV2 | 4-hart vs 8-hart contention data |
| M5 | QEMU | PLIC vs AIA comparison (relative) |
| M6 | ESP32-C3 | bare-metal floor measured |
| M7 | Milk-V Mars | side-channel signal validated |
| Report | — | arch-comparison.md with all data |

M0 → M1 → M2 are sequential (each depends on the previous).
M3, M4, M5, M6 can run in parallel once M1 is done.
M7 requires M1 + M2.
Report requires M1 + M4 at minimum; richer with M5 + M6.
