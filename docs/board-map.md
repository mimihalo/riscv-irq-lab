# Target Board Reference

Four boards cover the full spectrum from bare-metal RV32 to Linux-capable RV64 multi-core.

---

## Capability Matrix

| | QEMU `virt` | Milk-V Mars | Orange Pi RV2 | ESP32-C3 |
|--|-------------|-------------|----------------|----------|
| **SoC** | virtual | StarFive JH7110 | SpacemiT K1 | Espressif ESP32-C3 |
| **ISA** | RV64GC | RV64GC | RV64GCB_V | RV32IMC |
| **Cores** | 1–8 (cfg) | 4× SiFive U74 | 8× X60 | 1× |
| **Pipeline** | emulated | in-order, 5-stage | in-order | in-order |
| **Interrupt ctrl** | PLIC + AIA | PLIC | PLIC | Interrupt Matrix |
| **AIA support** | yes (emulated) | no | no | no |
| **OS** | Linux | Linux | Linux | bare-metal / FreeRTOS |
| **Clock** | N/A | 1.0–1.5 GHz | 1.6 GHz | 160 MHz |
| **`rdcycle` width** | 64-bit | 64-bit | 64-bit | 32-bit (no `rdcycleh`) |
| **Primary use** | CI / AIA baseline | PLIC latency, Klipper | cross-arch comparison | bare-metal IRQ study |

---

## QEMU `virt`

**PLIC base**: `0x0C000000`
**Max sources**: 127
**Contexts**: `num_harts × 2` (M + S mode per hart)

QEMU is the only target that supports both PLIC and AIA in the same machine type:

```bash
# Standard PLIC mode (default)
qemu-system-riscv64 -M virt -smp 4 -kernel vmlinux \
  -append "console=ttyS0 earlycon"

# AIA/IMSIC mode — drop-in switch for aia-compat benchmarks
qemu-system-riscv64 -M virt,aia=aplic-imsic -smp 4 -kernel vmlinux \
  -append "console=ttyS0 earlycon"
```

Timing caveat: QEMU cycle counts are not wall-clock accurate. Use for **correctness validation and relative ordering only**; absolute latency numbers must come from real hardware.

Runtime verification:

```bash
# Confirm PLIC is present
grep -i plic /proc/iomem

# Confirm AIA mode (interrupt-controller compatible string changes)
cat /sys/firmware/devicetree/base/soc/interrupt-controller@c000000/compatible
# PLIC: "sifive,plic-1.0.0"
# AIA:  "riscv,imsics"
```

---

## Milk-V Mars — StarFive JH7110

**Role**: primary real-hardware benchmark target for all PLIC and latency work.
**Status**: ✅ GPIO loopback latency measurements complete (2026-04)

**PLIC base**: `0x0C000000`
**Contexts**: 9 entries in DT interrupts-extended: hart0 M only, then hart1–4 M/S pairs. Linux CPU IDs are separate from hart IDs.
**Max sources**: 136
**Priority bits**: 3 (max priority = 7)

```
S-mode context addresses (Linux harts 1–4):
  Hart 1 S-mode → context 2  → threshold: 0x0C202000, claim: 0x0C202004
  Hart 2 S-mode → context 4  → threshold: 0x0C204000, claim: 0x0C204004
  Hart 3 S-mode → context 6  → threshold: 0x0C206000, claim: 0x0C206004
  Hart 4 S-mode → context 8  → threshold: 0x0C208000, claim: 0x0C208004
```

Key IRQ sources:

| Source ID | Peripheral | Notes |
|-----------|-----------|-------|
| 1 | UART0 | Serial console |
| 2 | UART1 | |
| 32 | Timer | CLINT-adjacent |
| 65 | GPIO[0] | Loopback trigger for latency measurement |
| 66 | GPIO[1] | |
| 101 | USB (DWC3) | High-traffic noise source for klipper-optimizer |

> Verify: `arch/riscv/boot/dts/starfive/jh7110.dtsi` in mainline kernel.
> Milk-V Mars DTS: `arch/riscv/boot/dts/starfive/jh7110-milkv-mars.dts`

**IRQ isolation recommendation** (klipper-optimizer):
- Hart 1: Linux scheduler + USB + network (noise harts)
- Hart 2: Linux scheduler + USB + network
- Hart 3: stepper timer — isolated via `isolcpus=3 nohz_full=3 rcu_nocbs=3`
- Hart 4: spare / side-channel attacker hart

### GPIO Loopback Wiring (40-pin header)

```
Pin 29 — GPIO44 — output trigger  ──wire──  GPIO45 — Pin 31 — IRQ input
```

| Signal | Header Pin | GPIO (gpiochip0) | Linux IRQ | Notes |
|--------|-----------|-----------------|-----------|-------|
| Trigger output | Pin 29 | GPIO44 | — | driven by hrtimer via `gpio_set_value()` |
| IRQ input | Pin 31 | GPIO45 | **IRQ 61** | `gpio_to_irq(45)` → chained, exclusive |

**Important**: PLIC source 86 is the system GPIO cascade (`13040000.gpio`). Do NOT
use `irq_num=86`. Use `input_gpio=45` and let the module call `gpio_to_irq(45)` internally
to get IRQ 61 — a dedicated chained line for GPIO45.

### JH7110 GPIO Controllers

| Bank | DTS node | gpiochip | Pin count | PLIC source |
|------|----------|----------|-----------|-------------|
| System GPIO | `gpio@13040000` | gpiochip0 | 64 (GPIO0–63) | 86 |
| AON GPIO | `gpio@17020000` | gpiochip1 (offset 64) | 4 (GPIOA0–3) | 85 |

### Measured PLIC Latency (GPIO loopback, stock kernel 5.15)

| Rate | Samples | min | p50 | mean | p95 | p99 | max |
|------|---------|-----|-----|------|-----|-----|-----|
| 1000 Hz | 28,392 | 6,000 ns | 20,750 ns | 20,992 ns | 25,250 ns | 25,500 ns | 73,500 ns |

**p50 = 20.75 µs** — ~7.5× slower than Orange Pi RV2 (p50=2.75 µs at same rate).
Bimodal distribution: fast path cluster at 6–10 µs, dominant peak at 12–25 µs.
Likely contributors: U74 in-order pipeline stalls, JH7110 GPIO controller driver overhead,
kernel 5.15 interrupt path (older than 6.6.63-ky on K1).

### Module Load (verified working)

```bash
# Build on host:
make -C riscv-irq-lab mars
scp riscv-irq-lab/src/latency-profiler/plic_latency.ko root@10.0.4.202:~/riscv-labs/irq/

# On board (GPIO44 ──wire── GPIO45):
insmod ~/riscv-labs/irq/plic_latency.ko input_gpio=45 trigger_gpio=44 \
    trigger_hz=1000 warmup_samples=200 num_samples=10000
echo 1000000000 > /sys/kernel/debug/plic_latency/cpu_freq_hz
sleep 15
cat /sys/kernel/debug/plic_latency/stats
cat /sys/kernel/debug/plic_latency/histogram
rmmod plic_latency
```

### plic-inspector (verified working)

```bash
sudo ~/riscv-labs/irq/plic-inspector --board milkvmars
```

`/dev/mem` access to `0x0c000000` succeeds because `CONFIG_STRICT_DEVMEM` is **not set**.
Note: `devmem` is not installed; use `busybox devmem` for manual register reads.

---

## Orange Pi RV2 — SpacemiT K1

**Role**: cross-microarchitecture comparison; 8-core scaling study.  
**Status**: ✅ GPIO loopback latency measurements complete (2025-04)

**SoC**: SpacemiT K1 (also found in Banana Pi BPI-F3)  
**Kernel**: 6.6.63-ky (vendor, SpacemiT X60 BSP)  
**PLIC base**: `0xe0000000` (from DTS `x1.dtsi` and `dmesg`; PLIC not listed in `/proc/iomem`)
**Contexts**: 8 harts × 2 modes = 16 contexts  
**Max sources**: 159 (per dmesg: "mapped 159 interrupts with 8 handlers for 16 contexts")
**Core**: X60 — in-order, RV64GCB_Zba_Zbb_Zbc_Zbs_V

```bash
# Runtime detection — NOTE: on K1, PLIC does not appear in /proc/iomem
# Use dmesg or DTS instead:
dmesg | grep -i plic                                   # → interrupt-controller@e0000000
cat /sys/firmware/devicetree/base/soc/interrupt-controller*/compatible  # → riscv,plic0
```

### GPIO Loopback Wiring (26-pin header)

```
Pin 11 — GPIO71 — output trigger  ──wire──  GPIO72 — Pin 13 — IRQ input
```

| Signal | Header Pin | GPIO (gpiochip0) | Linux IRQ | Notes |
|--------|-----------|-----------------|-----------|-------|
| Trigger output | Pin 11 | GPIO71 | — | driven by hrtimer via `gpio_set_value()` |
| IRQ input | Pin 13 | GPIO72 | **IRQ 103** | `gpio_to_irq(72)` → chained, exclusive |

**Important**: IRQ 13 is the x1-gpio cascade interrupt (shared, no `IRQF_SHARED`). Do NOT
use `irq_num=13`. Use `input_gpio=72` and let the module call `gpio_to_irq(72)` internally
to get IRQ 103 — a dedicated chained line for GPIO72.

### SpacemiT X60 `rdcycle` Quirk

`rdcycle` returns values from **different physical counters** in different kernel contexts:

| Context | Counter read | Observed rate |
|---------|-------------|--------------|
| hrtimer callback (softirq) | `time` CSR (wall-clock ref) | ~26 MHz |
| GPIO hardirq handler | frozen / inconsistent | 0 (no increment) |

This makes `t1 - t0` meaningless when t0 comes from hrtimer and t1 from hardirq.
**`plic_latency.ko` uses `ktime_get_raw_fast_ns()` instead** — consistent nanoseconds
across these measurement paths. The current profiler reports ns directly; the legacy `cpu_freq_hz` setting is unused.

See `docs/latency-analysis.md` for full investigation and root-cause analysis.

### Measured PLIC Latency (GPIO loopback, stock kernel)

| Rate | Samples | min | p50 | mean | p95 | p99 | max |
|------|---------|-----|-----|------|-----|-----|-----|
| 100 Hz | 2,450 | 2,833 ns | 2,916 ns | 3,889 ns | 12,500 ns | 19,083 ns | 47,750 ns |
| 500 Hz | 5,904 | 3,875 ns | 4,000 ns | 4,681 ns |  9,583 ns | 17,375 ns | 24,625 ns |
| 1000 Hz | 5,808 | 2,666 ns | 2,750 ns | 3,468 ns |  7,584 ns | 13,958 ns | 39,916 ns |

Fast path (p50) = **2.75–4.0 µs**. Long tail driven by scheduler jitter; compresses
significantly at higher trigger rates (interrupt path stays cache-warm).

### Key PLIC Source Assignments

| PLIC source | /proc/interrupts hwirq | Peripheral | Notes |
|-------------|----------------------|------------|-------|
| 58 | IRQ 13 (Linux) | x1-gpio cascade | All GPIO IRQs delivered through this source |
| 60 | IRQ 12 | pinctrl | — |
| 72 | IRQ 14 | pdma | — |
| 19 | IRQ 18 | d401d800.i2c | — |

GPIO72 (loopback input) uses **PLIC source 58** (x1-gpio cascade at priority 7).
Linux IRQ 103 is a chained IRQ within the GPIO chip domain — it does not have its own PLIC source.

### plic-inspector (verified working)

```bash
# Build on host (requires: sudo apt-get install libncurses-dev:riscv64)
make -C riscv-irq-lab orangepi
scp riscv-irq-lab/src/plic-inspector/plic-inspector-riscv64 root@<board>:~

# On board:
sudo ~/plic-inspector-riscv64 --board orangepirv2
# Displays live PLIC register state: priorities, pending bits, enable masks, thresholds
```

`/dev/mem` access to `0xe0000000` succeeds on 6.6.63-ky despite `CONFIG_STRICT_DEVMEM=y`
because the PLIC is above the System RAM range (`0x7fffffff`) and the kernel permits MMIO access.

**Note on priority writes**: `plic_setprio` reads work correctly. Writes to source priority
registers report mismatches when the kernel PLIC driver holds a different value — the driver
re-asserts its state. Use for inspection only; kernel IRQ priority management takes precedence.

```bash
# Read PLIC source priority (read-only is reliable):
sudo ~/plic_setprio-riscv64 0xe0000000 58 7   # x1-gpio cascade (source 58): priority 7
```

### Module Load (verified working)

```bash
# Build on host:
make -C riscv-irq-lab orangepi
scp riscv-irq-lab/src/latency-profiler/plic_latency.ko root@<board>:~

# On board (GPIO71 ──wire── GPIO72):
insmod ~/plic_latency.ko input_gpio=72 trigger_gpio=71 \
    trigger_hz=1000 warmup_samples=200 num_samples=5000
echo 1000000000 > /sys/kernel/debug/plic_latency/cpu_freq_hz
sleep 6
cat /sys/kernel/debug/plic_latency/stats

# Or via test script:
KO=~/plic_latency.ko bash ~/run-latency-test.sh \
    --input-gpio 72 --gpio 71 --hz 1000 --samples 5000
```

### Why Orange Pi RV2 Matters

8 cores on a single PLIC. The shared claim register contention (all 8 harts racing to
read `claim` on a high-IRQ-rate workload) is measurable and demonstrates the scalability
ceiling that AIA/IMSIC was designed to eliminate.

**Comparison point with Milk-V Mars**:
- Same interrupt architecture (PLIC), different core count (4 vs 8)
- Both in-order pipelines — isolates the PLIC contention variable cleanly
- Latency delta at 8-hart saturation vs. 4-hart saturation = AIA's value proposition in numbers

---

## ESP32-C3 — Bare-Metal RV32

**Role**: bare-metal interrupt path study; no PLIC, no Linux, no OS abstraction.

**Core**: single RISC-V RV32IMC @ up to 160 MHz
**Interrupt controller**: ESP32 Interrupt Matrix (proprietary, not PLIC)
**OS**: none / FreeRTOS / ESP-IDF

### Why a non-PLIC board?

Every other target runs Linux on a PLIC. The ESP32-C3 strips away both layers and shows
the **raw RISC-V interrupt mechanism**: `mtvec`, `mcause`, `mip/mie` CSRs — the foundation
that PLIC and AIA both build on top of.

Key differences from PLIC-based boards:

| Property | PLIC boards | ESP32-C3 |
|----------|------------|---------|
| Interrupt routing | PLIC arbitrates → delivers `eip` to hart | CPU-side interrupt matrix routes directly to hart |
| Claim | read `claim` register (MMIO) | read `mcause` on trap entry |
| Completion | write `complete` register (MMIO) | clear source in peripheral register |
| Priority | PLIC priority register | CPU-side interrupt priority CSRs |
| Context switch overhead | Linux trap entry (~60 cycles) | bare-metal: ~10–15 cycles (no context save) |

### ESP32 Interrupt Matrix

```
  Peripheral IRQs (30+)
        │
        ▼
  ┌─────────────────┐
  │ Interrupt Matrix │  ← software-configurable N:M routing
  │  (IN: ~50 src)  │
  │  (OUT: 32 CPU)  │
  └────────┬────────┘
           │
           ▼
  CPU interrupt inputs 0–31
  (each mapped to mip bit position)
```

There is no global pending array and no claim/complete cycle. The matrix is configured once at boot via `esp_intr_alloc()` in ESP-IDF; at runtime, the CPU takes a trap, reads `mcause`, and dispatches directly.

### Measurement Setup

`rdcycle` exists but is **32-bit only** on RV32 (no `rdcycleh` accessible in M-mode without additional CSR reads):

```c
static inline uint32_t rdcycle32(void)
{
    uint32_t cycles;
    asm volatile ("rdcycle %0" : "=r"(cycles));
    return cycles;
}
```

At 160 MHz, the 32-bit counter wraps every ~26 seconds — sufficient for single-interrupt measurements.

Trap entry latency is measured by toggling a GPIO and capturing `rdcycle` at the first instruction of the ISR — same methodology as the PLIC `latency-profiler`, but in bare-metal context.

**Expected baseline**: ~8–15 cycles trap entry (no OS context save, no PLIC claim MMIO).
This is the theoretical floor that all Linux/PLIC/AIA paths add overhead on top of.

### Development Setup

```bash
# Install ESP-IDF
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32c3
source export.sh

# Build and flash
idf.py -p /dev/ttyUSB0 build flash monitor

# JTAG (OpenOCD)
openocd -f board/esp32c3-builtin.cfg
```

---

## Runtime PLIC Base Detection (Linux boards)

```bash
# Method 1: device tree
find /sys/firmware/devicetree/base -name "compatible" \
  | xargs grep -l "sifive,plic\|riscv,plic0" 2>/dev/null \
  | xargs -I{} dirname {} \
  | xargs -I{} cat {}/reg | xxd | head -2

# Method 2: iomem
grep -i plic /proc/iomem

# Method 3: kernel log
dmesg | grep -i "plic\|interrupt-controller"
```

---

## `/dev/mem` Access (plic-inspector userspace backend)

```c
int fd = open("/dev/mem", O_RDWR | O_SYNC);
void *plic = mmap(NULL, PLIC_SIZE, PROT_READ | PROT_WRITE,
                  MAP_SHARED, fd, PLIC_BASE);
```

Requires `CONFIG_STRICT_DEVMEM=n` or `CAP_SYS_RAWIO`. Kernel module backend is preferred for repeated measurements (avoids mmap overhead per run).
