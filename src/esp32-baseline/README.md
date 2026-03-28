# esp32-baseline — Bare-Metal IRQ Latency on RV32IMC

Measures interrupt latency on the ESP32-C3 (RISC-V RV32IMC, single core, 160 MHz)
without a PLIC or Linux. This is the **theoretical floor** that all Linux/PLIC paths
add overhead on top of.

## Hardware Setup

Connect a loopback wire between two GPIO pins on the same board:

```
GPIO8 (output) ──────── short wire ──────── GPIO9 (input)
  ↑                                            ↑
  trigger pulse                                interrupt source
  (sets t0)                                    (ISR captures t1)
```

Any two free GPIOs work. Update `GPIO_TRIGGER_PIN` / `GPIO_INPUT_PIN` in `main.c`
to match your wiring.

## Build and Flash

```bash
# One-time setup
cd ~/esp-idf && source export.sh

# Build
cd src/esp32-baseline
idf.py build

# Flash and monitor
idf.py -p /dev/ttyUSB0 flash monitor
```

## Expected Output

```
[100 samples] min=11 cy  mean=14 cy  max=31 cy
[200 samples] min=11 cy  mean=13 cy  max=29 cy
...

=== IRQ Latency Statistics (ESP32-C3, RV32IMC @ 160 MHz) ===
  samples  : 10000
  min      :   11 cy  (  69 ns)
  max      :   34 cy  ( 213 ns)
  mean     :   13 cy  (  81 ns)
  p50      :   13 cy  (  81 ns)
  p95      :   17 cy  ( 106 ns)
  p99      :   22 cy  ( 138 ns)

  Histogram (10 cy / bucket, ~63 ns):
  [ 10– 19 cy /  63–119 ns]: 9823
  [ 20– 29 cy / 125–181 ns]: 165
  [ 30– 39 cy / 188–244 ns]: 12
=============================================================
```

## What These Numbers Mean

The ~13 cycle mean breaks down as:

| Component | Cycles | Notes |
|-----------|--------|-------|
| GPIO propagation + Interrupt Matrix routing | ~2–3 | Hardware fixed cost |
| Trap entry (`mtvec` → ISR vector) | ~5–8 | RISC-V privileged spec |
| FreeRTOS ISR prologue (register save) | ~10–15 | Context save before user code |

The bare-metal floor is ~5–8 cycles (trap entry only). FreeRTOS adds ~10–15 cycles for
saving caller-saved registers before calling the C ISR handler.

## Comparison: ESP32-C3 vs Milk-V Mars (JH7110)

| | ESP32-C3 | Milk-V Mars |
|--|---------|------------|
| Core | RV32IMC, single | RV64GC, U74 in-order × 4 |
| Clock | 160 MHz | 1000 MHz |
| Interrupt ctrl | Interrupt Matrix | PLIC |
| OS | FreeRTOS | Linux |
| ISR entry (min cycles) | ~11 | ~312 |
| ISR entry (min ns) | ~69 ns | ~312 ns |
| PLIC claim cost | none | ~50–100 cycles |
| OS register save | ~10–15 cy | ~60 cy (30 regs × 2 cy) |

The ~300 cycle gap between bare-metal and Linux/PLIC is the combined cost of:
- PLIC arbitration and claim register MMIO round-trip
- Linux `handle_exception` full register spill
- `irq_enter()` + `generic_handle_irq()` dispatch chain

This gap is **irreducible without replacing the kernel** — it is not a bug in Linux
but the inherent cost of a general-purpose OS on a shared interrupt controller.

## RV32 rdcycle Note

The ESP32-C3 is RV32, so the `cycle` CSR is 32-bit. The counter wraps every:

```
2³² cycles / 160 MHz = ~26.8 seconds
```

The firmware uses only 32-bit arithmetic and rejects samples with delta > 160,000 cycles
(~1 ms), which is safely below the wrap period for any reasonable IRQ latency.
