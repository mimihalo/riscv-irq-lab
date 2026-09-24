# Regression checks

```sh
make check
python3 tests/run_qemu.py --kernel-dir /path/to/built/riscv-linux --log /tmp/irq-qemu.log
```

Host checks require GCC (AddressSanitizer/UndefinedBehaviorSanitizer), ncurses
development headers, Python 3 and Bash. They exercise the real inspector loop
with recorded display/input and fake registers; Mars context writes and initial
source rendering; preset/custom argument validation; bounded sample populations;
multiword affinity masks; optimizer apply/restore and partial failures using
temporary proc/register fixtures. No real IRQ settings or MMIO are touched.
LeakSanitizer is disabled because it cannot enumerate threads in some sandboxes.

Guest checks require a built RISC-V Linux tree with Image, generated headers,
Module.symvers, module loading/unloading, debugfs, procfs, sysfs, devtmpfs,
initramfs, QEMU virt and serial console support. They also require a RISC-V GCC
toolchain/static libc, cpio, gzip and qemu-system-riscv64 with default OpenSBI.
Tested with Linux 6.6, GCC 13.3.0 and QEMU 8.2.2.

The guest first checks real module smoke mode, debugfs and unloading, then loads
`latency_regression.ko`, which includes the actual profiler implementation and
invokes its handler with synthetic timestamps. It verifies parameter rejection,
sample limits, snapshot output, legacy frequency-setting independence and reset.
It never registers a hardware IRQ. The host runner requires both PASS markers
and rejects kernel warnings/panics or test failures; QEMU exit status alone is
insufficient. Full console output is retained.

This verifies code behavior, not physical PLIC routing or GPIO latency. Recheck
board DT mappings and vendor kernels on the actual target before deployment.
