# aia-compat — PLIC to AIA Latency Comparison

> **Status: Planned** — design complete, pending hardware (TH1520 or AIA-capable QEMU build).

## Problem

PLIC interrupt delivery has a fundamental scalability problem: the **claim register is shared global state**.

```
               ┌─────────── PLIC (shared) ───────────┐
               │  pending[0..127]                     │
               │  claim @ 0x200004 + 0x1000*context  │
               └──────────────────────────────────────┘
                    ▲           ▲           ▲
                  Hart 0      Hart 1      Hart 2
                (claim MMIO) (claim MMIO) (claim MMIO)

Each hart must do a 32-bit MMIO read to the PLIC to claim its interrupt.
On a cache-coherent interconnect, this is a cache miss on every IRQ.
```

AIA replaces this with **IMSIC (Incoming MSI Controller)**: each hart has its own interrupt file, interrupt delivery is a memory write (MSI), and the claim equivalent (`topei` CSR) is a **local CSR read** — no MMIO, no cache miss.

```
    Hart 0 interrupt file     Hart 1 interrupt file
    ┌───────────────────┐     ┌───────────────────┐
    │  eidelivery       │     │  eidelivery       │
    │  eithreshold      │     │  eithreshold      │
    │  topei (CSR)  ◄───┼─┐  │  topei (CSR)      │
    └───────────────────┘ │  └───────────────────┘
                          │
    Device MSI write ─────┘   (direct memory write to interrupt file MMIO)
```

## What This Module Measures

### Experiment 1: Claim Latency (single hart)

Compare time from interrupt assertion to first instruction of handler, PLIC vs. AIA.

```
PLIC path:  assert GPIO → PLIC pending → hart eip → stvec → handle_exception
                                                         → plic_handle_irq()
                                                         → lw a0, claim_reg  ← MMIO read
AIA path:   MSI write → IMSIC interrupt file → hart eip → stvec → handle_exception
                                                         → riscv_intc_irq()
                                                         → csrr a0, topei   ← local CSR
```

Expected delta: 50–200 cycles on current silicon (MMIO latency vs. CSR latency).

### Experiment 2: IPI Scalability (multi-hart)

Measure IPI round-trip latency from 2 to N harts.

- PLIC-era IPI: write to `CLINT msip` register → target hart polls `msip`
- AIA IPI: MSI write to target hart's IMSIC interrupt file

At 2 harts the difference is small. At 16 harts, CLINT `msip` becomes a serialization point; AIA scales linearly.

### Experiment 3: Interrupt Storm — Throughput at Saturation

Drive 100k interrupts/second into both systems, measure:
- CPU time consumed in interrupt handling (via `perf stat`)
- Tail latency degradation under load
- Cache miss rate on the PLIC claim register (via `perf mem`)

## Implementation Plan

### Phase A: QEMU Baseline

QEMU `virt` machine supports both PLIC (default) and AIA (`-M virt,aia=aplic-imsic`). This gives a controlled A/B without hardware changes.

```bash
# PLIC mode (baseline)
qemu-system-riscv64 -M virt -kernel vmlinux ...

# AIA mode
qemu-system-riscv64 -M virt,aia=aplic-imsic -kernel vmlinux ...
```

Limitation: QEMU timing is not cycle-accurate; results show relative ordering, not absolute cycles.

### Phase B: Hardware (T-HEAD TH1520)

The TH1520 SoC (Lichee Pi 4A board) uses T-HEAD C910 cores with AIA support. This is the first widely available AIA hardware for kernel developers.

Required kernel config:
```
CONFIG_RISCV_AIA=y
CONFIG_RISCV_AIA_IMSIC=y
CONFIG_IRQ_RISCV_IMSIC_PCI=y   # for MSI passthrough
```

### Kernel Module Design

The module hooks into `irq_enter()` and the PLIC/IMSIC driver claim path to record `rdcycle` at the interrupt delivery boundary, identical to `latency-profiler`. This allows direct comparison using the same measurement infrastructure.

```
plic_latency.ko  (existing)  ──► measures PLIC claim latency
aia_latency.ko   (new)       ──► measures IMSIC topei latency
compare.py                   ──► side-by-side histogram comparison
```

## Key Concepts for Review

### IMSIC Interrupt File Layout

```
Base address: hart-specific (from device tree, `msi-parent` property)
Offset  Register
0x00    seteipnum_le  — write IRQ number here to assert interrupt (MSI target address)
0x04    (reserved)
...
CSRs (only accessible from the hart owning this interrupt file):
  siselect / sireg  — indirect access to interrupt enable bits
  stopei            — claim: returns and clears highest-priority pending interrupt
  stopi             — pending interrupt identity (read-only)
```

### Why `topei` is Faster than PLIC Claim

`topei` is a **CSR** — it lives in the hart's register file logic. Reading it is a single pipeline stage with no memory access. PLIC claim is a 32-bit load from a physical address, which must traverse the bus fabric and hit the PLIC's register block — easily 50+ cycles on current SoCs.

### AIA Spec Reference

- [RISC-V AIA Specification v1.0](https://github.com/riscv/riscv-aia) — ratified January 2023
- Linux kernel AIA driver: `drivers/irqchip/irq-riscv-imsic-*.c` (merged in 6.4)
- QEMU AIA emulation: `hw/intc/riscv_imsic.c`
