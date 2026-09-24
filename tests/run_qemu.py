#!/usr/bin/env python3
"""Build and validate smoke/handler regressions in a disposable RISC-V guest."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel-dir", required=True, type=Path)
    parser.add_argument("--log", default=Path("qemu-test.log"), type=Path)
    args = parser.parse_args()
    kernel = args.kernel_dir.resolve()
    cross = os.environ.get("CROSS_COMPILE", "riscv64-linux-gnu-")
    subprocess.run(["make", "modules", "KDIR="+str(kernel), "ARCH=riscv",
                    "CROSS_COMPILE="+cross], cwd=ROOT, check=True)
    subprocess.run(["make", "-C", str(kernel), "ARCH=riscv", "CROSS_COMPILE="+cross,
                    "M="+str(ROOT/"tests"), "modules"], check=True)
    with tempfile.TemporaryDirectory(prefix="irq-qemu-") as tmp:
        archive = Path(tmp)/"initramfs.cpio.gz"
        subprocess.run(["bash", str(ROOT/"scripts/qemu-test/build-initramfs.sh"), str(archive)],
                       env={**os.environ, "CROSS_COMPILE":cross}, check=True)
        with args.log.open("w") as log:
            subprocess.run([os.environ.get("QEMU_SYSTEM", "qemu-system-riscv64"),
                            "-M", "virt", "-cpu", "rv64", "-smp", "2", "-m", "512M",
                            "-nographic", "-no-reboot", "-bios", "default",
                            "-kernel", str(kernel/"arch/riscv/boot/Image"),
                            "-initrd", str(archive), "-append", "console=ttyS0 panic=1"],
                           stdout=log, stderr=subprocess.STDOUT, timeout=120, check=True)
    output = args.log.read_text()
    required = ("IRQ-LAB-TEST PASS:", "IRQ-LAB GUEST PASS:")
    if (any(marker not in output for marker in required) or
            re.search(r"\[FAIL\]|IRQ-LAB-TEST FAIL:|WARNING: CPU:|BUG:|Oops:|Kernel panic", output)):
        raise SystemExit(f"Guest validation failed; see {args.log}")
    print(f"PASS: guest smoke and synthetic-handler regressions; log: {args.log}")


if __name__ == "__main__":
    main()
