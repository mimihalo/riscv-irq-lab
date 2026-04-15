# riscv-irq-lab

A research and development toolkit for RISC-V interrupt subsystem analysis, profiling, and optimization — from **PLIC** through **AIA (Advanced Interrupt Architecture)**.

Targets real-world RISC-V boards and is designed to expose what `/proc/interrupts` never shows you.

---

## Modules

| Module | Description | Status |
|--------|-------------|--------|
| [latency-profiler](src/latency-profiler/) | Kernel module: IRQ latency via `ktime_get_raw_fast_ns()`; GPIO loopback trigger; P50/P95/P99/stddev; histogram | tested on QEMU + Orange Pi RV2 |
| [plic-inspector](src/plic-inspector/) | Userspace ncurses TUI for live PLIC register state; interactive priority/threshold edit | tested on QEMU + Orange Pi RV2 |
| [klipper-optimizer](src/klipper-optimizer/) | Shell script + C helper: IRQ affinity + PLIC priority tuning for 250 kHz stepper timing | plic_setprio cross-compiled + tested on Orange Pi RV2 |
| [esp32-baseline](src/esp32-baseline/) | ESP-IDF firmware: bare-metal IRQ floor on RV32IMC; quantifies Linux/PLIC overhead | pending hardware |
| [aia-compat](src/aia-compat/) | PLIC → AIA/IMSIC latency comparison; MSI vs MMIO claim benchmark | planned |

---

## Motivation

### Why PLIC matters now

PLIC is the gatekeeper for every external interrupt on a RISC-V hart. Yet the Linux kernel abstracts it behind `irqchip` and exposes almost no tuning surface to userspace. This project asks:

- **How long does it really take** from device assertion to the first instruction of `irq_handler`?
- **How much does PLIC Threshold matter** for real-time workloads at 250 kHz step rates?
- **Where does latency jitter come from** when multiple harts compete for overlapping IRQ sources?

### Why AIA is the next frontier

PLIC was designed for simple in-order cores. As RISC-V moves toward server-class, out-of-order SoCs (T-HEAD C910, SiFive P870), its **memory-mapped, polling-based** claim/complete cycle becomes a bottleneck:

- Single pending-bit array is a **serialization point** across all harts
- No support for **MSI (Message Signaled Interrupts)** — mandatory for PCIe, NVMe
- Per-hart `claim` register requires MMIO read → **cache miss on every interrupt**

AIA solves this with **IMSIC (Incoming MSI Controller)**: each hart has a dedicated interrupt file, interrupts are delivered as memory writes (MSI), and the hot path avoids the shared PLIC pending array entirely. This toolkit will measure the gap.

---

## PLIC Register Map Reference

```
Base address: SoC-specific (see docs/board-map.md)

Offset              Register
──────────────────────────────────────────────
0x000000 + 4*n      source[n] priority        (0 = disabled, 1–7 = priority level)
0x001000            pending bits [0..31]
0x001004            pending bits [32..63]
0x002000 + 0x80*H   interrupt enable  (hart H, M-mode)
0x002080 + 0x80*H   interrupt enable  (hart H, S-mode)
0x200000 + 0x1000*H priority threshold (hart H, M-mode)  ← key for preemption
0x200004 + 0x1000*H claim / complete   (hart H, M-mode)  ← read=claim, write=complete
0x201000 + 0x1000*H priority threshold (hart H, S-mode)
0x201004 + 0x1000*H claim / complete   (hart H, S-mode)
```

The **Claim/Complete** cycle:
1. **Claim**: read the claim register → returns highest-priority pending IRQ ID (0 if none).
2. Service the interrupt.
3. **Complete**: write the same IRQ ID back → notifies PLIC that service is done.

---

## Development Status

```
QEMU smoke test:  PASS  — module loads, all debugfs entries functional, reset/trigger work
Orange Pi RV2:    PASS  — GPIO loopback latency measured; p50 = 2.75 µs @ 1000 Hz
Milk-V Mars:      PASS  — GPIO loopback (GPIO44→GPIO45); p50 = 20.75 µs @ 1000 Hz
ESP32-C3:         —     — board not yet available
```

See [scripts/qemu-test/](scripts/qemu-test/) for the QEMU test setup.  
See [docs/latency-analysis.md](docs/latency-analysis.md) for full measurement results and methodology.

---

## Quick Start

### QEMU (available now)

```bash
# Cross-compile module
make -C src/latency-profiler KDIR=/root/linux ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-

# Build and run smoke test
cd scripts/qemu-test
CROSS_COMPILE=riscv64-linux-gnu- ./build-initramfs.sh
qemu-system-riscv64 -M virt -cpu rv64 -m 512M -nographic \
    -kernel /root/linux/arch/riscv/boot/Image \
    -initrd initramfs.cpio.gz \
    -append 'console=ttyS0 earlycon=sbi rdinit=/init quiet'
```

### Orange Pi RV2 (SpacemiT K1)

Wire Pin 11 (GPIO71, output) → Pin 13 (GPIO72, input) on the 26-pin header, then:

```bash
# Build all components on host (requires libncurses-dev:riscv64 for plic-inspector)
make -C riscv-irq-lab orangepi
# Produces: plic_latency.ko, plic-inspector-riscv64, plic_setprio-riscv64

# Deploy to board
scp riscv-irq-lab/src/latency-profiler/plic_latency.ko root@<board>:~
scp riscv-irq-lab/scripts/run-latency-test.sh root@<board>:~
scp riscv-irq-lab/src/plic-inspector/plic-inspector-riscv64 root@<board>:~
scp riscv-irq-lab/src/klipper-optimizer/plic_setprio-riscv64 root@<board>:~

# IRQ latency profiler (GPIO loopback — wire Pin 11 → Pin 13 first)
KO=~/plic_latency.ko bash ~/run-latency-test.sh \
    --input-gpio 72 --gpio 71 --hz 1000 --samples 5000

# Live PLIC register TUI (PLIC base 0xe0000000 on K1)
sudo ~/plic-inspector-riscv64 --board orangepirv2

# Read PLIC source priority (0xe0000000, source 58 = x1-gpio cascade)
sudo ~/plic_setprio-riscv64 0xe0000000 58 7
```

**Note**: `rdcycle` is broken on SpacemiT X60 in this context (reads frozen/wrong counter).
The module uses `ktime_get_raw_fast_ns()` instead. See [docs/latency-analysis.md](docs/latency-analysis.md).

---

## Build

```bash
# Cross-compile latency-profiler module against a generic kernel tree
make -C src/latency-profiler KDIR=/path/to/linux ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-

# Orange Pi RV2 (SpacemiT K1, kernel 6.6.63-ky) — all components
# Prerequisite: sudo dpkg --add-architecture riscv64 && sudo apt-get install libncurses-dev:riscv64
make -C riscv-irq-lab orangepi
# Produces: plic_latency.ko, plic-inspector-riscv64, plic_setprio-riscv64
```

**Kernel compatibility note:** `hrtimer_setup()` was added in Linux 6.8. On older kernels
(e.g. 6.6.63-ky) the latency-profiler uses `hrtimer_init()` + `.function =` assignment
instead. The source handles both via the single backcompat form.

---

## Requirements

- Cross-compiler: `gcc-riscv64-linux-gnu` (for module build and initramfs)
- QEMU 7.0+: `qemu-system-misc`
- Real hardware: RISC-V board running Linux 5.15+, kernel headers installed
- Optional: `perf`, `ftrace` for cross-validation

---

## Documentation

| Document | Contents |
|----------|----------|
| [docs/plic-spec.md](docs/plic-spec.md) | PLIC register semantics, claim/complete cycle, preemption model |
| [docs/aia-spec.md](docs/aia-spec.md) | AIA / IMSIC architecture, MSI delivery model, migration notes |
| [docs/board-map.md](docs/board-map.md) | Per-board PLIC base addresses and IRQ assignments |
| [docs/latency-analysis.md](docs/latency-analysis.md) | Measurement methodology, noise sources, target metrics |
| [docs/side-channel.md](docs/side-channel.md) | Interrupt timing side-channel research (cache-based, PoC only) |
| [docs/roadmap.md](docs/roadmap.md) | Full project roadmap — phases and rationale |

---

## License

GPL-2.0 (kernel modules) / MIT (userspace tools)
