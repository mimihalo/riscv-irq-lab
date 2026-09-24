# PLIC Specification Notes

Reference: [RISC-V Platform-Level Interrupt Controller Specification v1.0.0](https://github.com/riscv/riscv-plic-spec)

---

## Overview

The PLIC arbitrates multiple interrupt sources and routes them to one or more **harts** (hardware threads). Implemented privilege contexts and their ordering are platform-specific; not every hart has an S-mode context. Linux runs in S-mode.

```
  IRQ sources (GPIO, UART, SPI, ...)
        │
        ▼
  ┌───────────┐    priority + enable    ┌─────────────┐
  │   PLIC    │ ──────────────────────► │  Hart 0 S   │
  │           │                         └─────────────┘
  │  pending  │ ──────────────────────► │  Hart 1 S   │
  │  bits     │                         └─────────────┘
  └───────────┘                              ...
```

---

## Key Registers

### Source Priority  `[base + 0x4 * source_id]`

- Range: 0–7 (platform-defined max, typically 7)
- 0 = source disabled (never interrupts)
- Higher value = higher priority
- Priority 1 is the lowest active priority

### Pending Array  `[base + 0x1000]`

- 1 bit per source, set by hardware when interrupt is asserted
- Cleared automatically on **Claim**
- Read-only from software perspective

### Interrupt Enable  `[base + 0x2000 + 0x80 * context]`

- 1 bit per source per context (hart × privilege mode)
- Must be set alongside Source Priority > 0 for delivery

### Priority Threshold  `[base + 0x200000 + 0x1000 * context]`

- Interrupts with Priority ≤ Threshold are **masked** for this context
- Set to 0: all priorities pass through
- Set to 7: all interrupts blocked (maximum mask)
- **Key lever for preemption analysis** — raising threshold during critical sections prevents lower-priority interrupt delivery

### Claim / Complete  `[base + 0x200004 + 0x1000 * context]`

```
READ  → returns ID of highest-priority pending+enabled interrupt
        (returns 0 if no interrupt pending — spurious claim)

WRITE → ID written back signals completion to PLIC
        PLIC clears pending bit, re-enables source for future delivery
```

The claim/complete register is the **only** correct way to acknowledge an interrupt. Writing an incorrect ID is undefined behavior.

---

## Interrupt Delivery Flow

```
1. Device asserts IRQ line
2. PLIC sets pending[source_id] = 1
3. PLIC checks: enabled[context][source_id] == 1
              AND priority[source_id] > threshold[context]
4. PLIC asserts eip (external interrupt pending) on hart
5. Hart checks mstatus.MIE / sstatus.SIE
6. Hart jumps to trap vector (mtvec / stvec)
7. Kernel reads claim register → gets source_id
8. Kernel dispatches irq_handler(source_id)
9. Kernel writes source_id to complete register
```

Steps 1→6 are **hardware latency**. Steps 6→8 are **software latency** (trap entry overhead, claim read). The latency profiler targets the boundary between step 4 and step 7.

---

## RISC-V Assembly: Claim/Complete Operations

### S-mode claim (Linux kernel context)

```asm
# a0 = PLIC base address
# a1 = verified context ID from DT interrupts-extended ordering

# Claim
slli t0, a1, 12
li   t1, 0x200004
add  t0, t0, t1
add  t0, a0, t0
lw   a0, 0(t0)          # a0 now holds IRQ source ID

# ... service interrupt ...

# Complete (a1 = source ID, t0 = claim/complete MMIO address)
sw   a1, 0(t0)
```

### Reading pending bits

```asm
li   t0, 0x1000
add  t0, a0, t0
lw   t1, 0(t0)          # pending[31:0]
lw   t2, 4(t0)          # pending[63:32]
```

### Setting source priority

```asm
# Set source 5 to priority 6
li   t0, 5 * 4          # offset = source_id * 4
add  t0, a0, t0
li   t1, 6
sw   t1, 0(t0)
```

---

## Preemption Semantics

PLIC supports nested interrupts if the hart re-enables global interrupt flag (`sstatus.SIE`) inside a handler. The threshold register acts as a **hardware priority mask**:

- On entry: raise threshold to current IRQ priority → lower-priority IRQs cannot interrupt us
- On exit: restore threshold, re-enable SIE

Linux does **not** use PLIC threshold for nested interrupts by default — it manages this purely in software via `irqflags`. This is a correctness trade-off that costs determinism. The latency profiler can measure this overhead.

---

## Gotchas

1. **Stale claim**: if a handler reads claim but never completes, the interrupt source is permanently masked for that context until complete is written.
2. **Simultaneous same-priority**: PLIC breaks ties by lowest source ID — not documented to be deterministic across implementations.
3. **Edge vs. Level**: PLIC is level-triggered by spec. Edge detection is the device's responsibility. Some SoC wrappers add edge-to-level conversion.
4. **context indexing**: Context IDs follow the platform DT `interrupts-extended` order. Do not derive them from Linux CPU IDs or assume `hart_id * 2 + mode`; JH7110 has a hart0 M-only entry.
