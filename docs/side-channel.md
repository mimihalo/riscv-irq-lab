# Interrupt Timing Side-Channel Research Notes

**Status**: Research / PoC — not production code

---

## Hypothesis

When a PLIC interrupt fires and the hart enters the trap handler, the execution time of that handler varies based on the **cache state** left by the interrupted (victim) process. If an attacker can:

1. Control interrupt frequency (via a device they own)
2. Measure interrupt handler execution time precisely
3. Correlate timing with victim process behavior

...they may be able to infer whether the victim accessed specific memory addresses.

This is an architectural variant of the **cache timing side-channel** applied to the interrupt delivery path.

---

## Threat Model

```
Attacker process (unprivileged)
  │
  ├── Controls: a peripheral that triggers PLIC interrupts (e.g., network NIC, USB)
  ├── Measures: time from interrupt assertion to handler return (via shared timer or rdcycle)
  └── Goal: infer victim process's memory access pattern

Victim process (co-located on same SoC, different hart or same hart)
  └── Performs secret-dependent memory accesses (e.g., AES table lookup, password check)
```

---

## Attack Primitive

### Cache Eviction via Interrupt Handler

The interrupt handler itself accesses memory (stack, handler code, kernel data structures). If the victim has recently used cache lines that overlap with the handler's working set, those lines will be hot — reducing handler execution time.

Measurement:

```
t_handler = time to execute irq_handler (claim → ack → return)

If victim cache hit:  t_handler is shorter (handler finds its data cached)
If victim cache miss: t_handler is longer  (conflict eviction by victim's accesses)
```

The signal is small (tens of cycles on current RISC-V) but potentially distinguishable with statistical aggregation.

### Shared L2 Contention

On multi-core SoCs (JH7110 has 4× U74 cores sharing L2):

```
Hart 0 (attacker): triggers interrupt, measures handler time on Hart 1
Hart 1 (victim):   performs memory access pattern A vs. pattern B

If pattern A causes L2 eviction of handler's code/data lines:
  handler time on Hart 1 increases measurably
```

---

## Experiment Design

### Phase 1: Establish Baseline Signal

1. Victim process repeatedly accesses a known memory buffer (cache-hot scenario)
2. Victim process idles (cache-cold scenario)
3. Measure `t_handler` for N=100000 samples in each case
4. Statistical test: is the distribution of `t_handler` distinguishable?

Success criteria: >3σ separation in means, or distinguishable P99 tails.

### Phase 2: Secret-Dependent Access

1. Victim performs lookup in a secret-indexed table (AES T-table style)
2. Attacker infers which table rows were accessed based on `t_handler` distribution
3. This is structurally identical to Flush+Reload but without shared memory — the interrupt handler serves as the reload step

### Phase 3: Cross-Hart Measurement

- Repeat Phase 1/2 with victim on a different hart
- Tests whether shared L2 provides sufficient signal
- Expected: weaker signal due to L2 associativity and partitioning

---

## Relevant RISC-V Architecture Notes

- **No hardware speculation** at the interrupt delivery boundary (unlike Spectre v2's BTB poisoning)
- **No implicit context in PLIC** — PLIC registers carry no cache state themselves
- The channel is **cache-based**, not microarchitectural prediction state
- RISC-V does not mandate any cache flush on trap entry (unlike some ARM designs with `CONTEXTIDR`)

Potential mitigations:
- Cache partitioning (not available on most current RISC-V SoCs)
- IRQ handler cache pinning (software prefetch / lock)
- Interrupt coalescing (reduce measurement opportunities)

---

## Related Work

- Lipp et al., "Meltdown" (2018) — interrupt delivery as speculation boundary
- Kocher et al., "Spectre" (2018) — branch predictor poisoning via IRQ context
- "SMoTherSpectre" (2019) — SMT-based interrupt timing attacks on x86
- RISC-V does not implement SMT in current implementations (each hart is a full core)

---

## Legal / Ethics Note

This PoC is intended for:
- Academic research on RISC-V microarchitecture security
- Informing SoC vendors about potential information leakage
- Developing mitigations for real-time and security-sensitive deployments

Do not use against systems you do not own or have explicit written permission to test.
