# QEMU Test Suite

Smoke tests that run in CI without real hardware. Validates module build, load/unload,
and debugfs interface — not latency timing (QEMU cycle counts are not wall-clock accurate).

## Prerequisites

```bash
# RISC-V cross-compiler
sudo apt install gcc-riscv64-linux-gnu

# ncurses (for plic-inspector host build)
sudo apt install libncurses-dev

# QEMU
sudo apt install qemu-system-misc
```

## Build Everything

```bash
cd /root/workspace_riscv/riscv-irq-lab

# 1. Kernel module (requires kernel source at /root/linux)
make -C src/latency-profiler KDIR=/root/linux ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-

# 2. plic-inspector (host, x86 — for development; cross-compile for board)
make -C src/plic-inspector

# 3. klipper-optimizer helper (host build)
make -C src/klipper-optimizer
```

## Run QEMU Smoke Test

```bash
cd scripts/qemu-test

# Build initramfs (contains init binary + plic_latency.ko)
CROSS_COMPILE=riscv64-linux-gnu- ./build-initramfs.sh

# Run test (auto-powers off when done)
qemu-system-riscv64 -M virt -cpu rv64 -m 512M -nographic \
    -kernel /root/linux/arch/riscv/boot/Image \
    -initrd initramfs.cpio.gz \
    -append 'console=ttyS0 earlycon=sbi rdinit=/init quiet'
```

Expected output (passing):
```
=== riscv-irq-lab QEMU test init ===
[init] Filesystems mounted
[init] Loading plic_latency.ko (irq=1) ...
[OK]   Module loaded
--- /sys/kernel/debug/plic_latency/stats (initial) ---
PLIC Latency Statistics (IRQ 0)
  samples  : 0
  ...
[OK]   Module unloaded cleanly
=== PASS: module load/unload + debugfs interface ===
```

The `IRQ 0` in the stats header is expected: irq_num=0 activates smoke-test mode
(no IRQ handler registered, only debugfs infrastructure tested).

## AIA Mode Test

```bash
# Boot with AIA/IMSIC instead of PLIC (requires CONFIG_RISCV_AIA=y in kernel)
qemu-system-riscv64 -M virt,aia=aplic-imsic -cpu rv64 -m 512M -nographic \
    -kernel /root/linux/arch/riscv/boot/Image \
    -initrd initramfs.cpio.gz \
    -append 'console=ttyS0 earlycon=sbi rdinit=/init quiet'
```

Note: The current kernel at `/root/linux` may need `CONFIG_RISCV_AIA=y` added.
Check with: `grep CONFIG_RISCV_AIA /root/linux/.config`

## Real Hardware (Milk-V Mars)

Once the smoke test passes, deploy to real hardware:

```bash
# Copy module to board
scp src/latency-profiler/plic_latency.ko user@milkvmars:~/

# On the board — GPIO loopback mode (connect GPIO65 → GPIO66 with a wire)
sudo insmod plic_latency.ko irq_num=65 trigger_gpio=66 trigger_hz=1000 warmup_samples=100

# Wait for samples
sleep 15

# Read results
sudo cat /sys/kernel/debug/plic_latency/stats
sudo cat /sys/kernel/debug/plic_latency/histogram

# Unload
sudo rmmod plic_latency
```

## Troubleshooting

| Symptom | Cause | Fix |
|---------|-------|-----|
| `finit_module: Invalid argument` | irq_num targets a non-shared IRQ | Use irq_num=0 for smoke test; use dedicated GPIO IRQ on real hardware |
| `No such file: /sys/kernel/debug/plic_latency/stats` | Module didn't load | Check dmesg for error |
| Stats show 0 samples with GPIO mode | GPIO loopback wire not connected | Verify wire; check GPIO direction with `gpioinfo` |
| P99 outliers > 10 µs | cpufreq scaling during measurement | `echo performance > /sys/devices/system/cpu/cpu*/cpufreq/scaling_governor` |
