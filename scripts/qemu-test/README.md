# QEMU kernel checks

From the repository root, with a matching built RISC-V kernel:

```sh
python3 tests/run_qemu.py --kernel-dir /path/to/built/linux --log /tmp/irq-qemu.log
```

The runner builds the profiler and test module, creates a temporary static
initramfs, boots QEMU virt and checks explicit PASS/failure markers. See
[tests/README.md](../../tests/README.md) for dependencies and coverage.

Smoke mode (`irq_num=0`) exercises debugfs without registering an IRQ. Manual
trigger writes in this mode do not produce samples. The separate guest test
module directly invokes the real handler with synthetic timestamps to verify
bounded collection and reset; neither test measures hardware interrupt latency.

`build-initramfs.sh` can still be used directly after both modules are built:

```sh
make modules KDIR=/path/to/built/linux
make -C /path/to/built/linux ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
    M="$PWD/tests" modules
bash scripts/qemu-test/build-initramfs.sh /tmp/irq-initramfs.cpio.gz
```
