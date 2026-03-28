# AIA / IMSIC Specification Notes

Reference: [RISC-V Advanced Interrupt Architecture Specification v1.0](https://github.com/riscv/riscv-aia) — ratified January 2023.

---

## Overview

AIA replaces PLIC as the standard interrupt controller for high-performance RISC-V systems. It is composed of two components:

```
                        ┌──────────────────────────────────┐
  External devices      │  APLIC (Advanced PLIC)           │
  (GPIO, UART, SPI) ───►│  — wire-to-MSI converter         │
                        │  — sends MSI to IMSIC            │
                        └──────────────┬───────────────────┘
                                       │ MSI writes
                         ┌─────────────┼──────────────────┐
                         ▼             ▼                   ▼
                   ┌──────────┐  ┌──────────┐       ┌──────────┐
                   │ IMSIC    │  │ IMSIC    │  ...  │ IMSIC    │
                   │ (Hart 0) │  │ (Hart 1) │       │ (Hart N) │
                   └──────────┘  └──────────┘       └──────────┘
```

- **APLIC**: converts wire-based device interrupts to MSI. Replaces PLIC as the wired interrupt aggregator. Can operate in two modes: *direct* (like PLIC, for simple systems) or *MSI* (forwards to IMSIC).
- **IMSIC**: per-hart MSI controller. Each hart has one or more interrupt files. Interrupt delivery is a 32-bit write to the interrupt file's MMIO address — this is exactly how PCIe MSI/MSI-X works.

---

## IMSIC Interrupt File

Each interrupt file is a small MMIO region. The key property: only the **owning hart** can access its CSRs; the MMIO write address is visible to the entire system (for MSI delivery).

### MMIO Registers (writable by any agent, used for interrupt delivery)

```
Offset  Register           Description
0x00    seteipnum_le       Write IRQ number (little-endian) → asserts that interrupt
0x04    seteipnum_be       Write IRQ number (big-endian) → same effect
```

A PCIe device performing MSI writes the IRQ identity number to `seteipnum_le`. This is the MSI address programmed into the device's MSI capability register.

### CSRs (accessible only from the owning hart)

| CSR | Name | Description |
|-----|------|-------------|
| `siselect` | Indirect select | Selects which interrupt file register to access via `sireg` |
| `sireg` | Indirect register | Read/write the register indexed by `siselect` |
| `stopei` | Top external interrupt | Claim: returns and atomically clears highest-priority pending interrupt |
| `stopi` | Pending interrupt | Identity of highest-priority pending interrupt (read-only, does not clear) |
| `seicount` | Enable count | Number of enabled interrupts |

### Interrupt Delivery Flow (AIA/IMSIC)

```
1. Device (or APLIC) writes IRQ identity to interrupt file's seteipnum_le MMIO address
2. IMSIC sets eistate[irq].ip = 1 (interrupt pending)
3. IMSIC checks: eistate[irq].ie == 1  (enabled)
              AND eithreshold < irq priority
4. IMSIC asserts sip.SEIP on the hart
5. Hart: sstatus.SIE == 1 → take trap → jump to stvec
6. Handler reads stopei CSR → returns IRQ identity, clears pending bit
7. Handler services interrupt, returns
```

Compare with PLIC's step 7: `lw a0, claim_reg` (MMIO load) vs. `csrr a0, stopei` (CSR read). The CSR path has no bus transaction.

---

## Key Register: `stopei` (S-mode Top External Interrupt)

```
Bits [26:16]  — interrupt identity (IRQ number)
Bits [10:0]   — interrupt priority
```

Reading `stopei`:
- If a qualifying interrupt is pending: returns its identity+priority, atomically clears the pending bit
- If no interrupt is pending: returns 0

This is **atomic claim-and-clear** in a single CSR read. PLIC requires a separate write (complete) to clear — two bus transactions.

---

## APLIC: Wired Interrupt Conversion

For legacy devices that assert wire-based interrupts (GPIO, UART), APLIC converts them to MSI:

```
APLIC source configuration:
  sourcecfg[n].SM = 6   → edge-triggered, rising (converts to MSI on each rising edge)
  target[n].hart        → which hart's IMSIC to send MSI to
  target[n].guest       → which guest interrupt file (0 for host)
  target[n].eiid        → interrupt identity number to write to IMSIC
```

When APLIC detects the wire assertion, it performs the MSI write internally. From the system's perspective, the interrupt appears as a regular IMSIC delivery.

---

## Comparison: PLIC vs. AIA

| Property | PLIC | AIA/IMSIC |
|----------|------|-----------|
| Interrupt delivery | Wire assertion → shared pending array | MSI write → per-hart interrupt file |
| Claim mechanism | MMIO read (shared register) | CSR read (`stopei`, hart-local) |
| Complete mechanism | MMIO write (separate transaction) | None — `stopei` read is atomic |
| Multi-hart scalability | Limited (shared claim register) | Linear — no shared state in hot path |
| PCIe MSI/MSI-X | Not supported | Native (device writes to interrupt file) |
| Nested interrupts | Via threshold register | Via eithreshold CSR |
| NUMA-aware routing | Not supported | Yes (route MSI to any hart's interrupt file) |

---

## Linux Kernel Support

AIA support landed in Linux 6.4:
- `drivers/irqchip/irq-riscv-imsic-early.c` — early boot IMSIC setup
- `drivers/irqchip/irq-riscv-imsic-state.c` — interrupt file state management
- `drivers/irqchip/irq-riscv-aplic-*.c` — APLIC driver (direct and MSI modes)
- `arch/riscv/kernel/irq.c` — `riscv_intc_irq()` dispatches to IMSIC handler

Device tree binding: `compatible = "riscv,imsics"` with `msi-controller` property.

---

## Gotchas

1. **Context vs. interrupt file**: PLIC uses the term "context" (hart × privilege mode). IMSIC uses "interrupt file" — one per privilege mode per hart. The numbering differs; check the DTS carefully.

2. **Guest interrupt files**: H-extension guests each get their own interrupt file (VS-mode interrupt file). This is separate from the host S-mode file — they share the same physical IMSIC but different file indices.

3. **eithreshold semantics**: Like PLIC threshold, `eithreshold` blocks interrupts with priority ≤ threshold. Value 0 = all pass. Unlike PLIC, the threshold applies to the interrupt identity number, not a separate priority field — check the spec for your implementation's priority encoding.

4. **MSI address alignment**: The interrupt file's MMIO base must be naturally aligned to its size (typically 4 KB per file). PCIe MSI routing tables must be programmed with the exact physical address — verify via `reg` property in DTS.
