#!/bin/bash
# SPDX-License-Identifier: MIT
#
# Build a minimal RISC-V initramfs containing:
#   - Static init binary (init.c)
#   - plic_latency.ko
#
# Usage: ./build-initramfs.sh [output.cpio.gz]

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUTPUT="${1:-$SCRIPT_DIR/initramfs.cpio.gz}"
WORK_DIR="$(mktemp -d /tmp/initramfs-XXXXXX)"
CROSS="${CROSS_COMPILE:-riscv64-linux-gnu-}"
trap 'rm -rf -- "$WORK_DIR"' EXIT

echo "Building initramfs in $WORK_DIR"
echo "  Repo root: $REPO_ROOT"
echo "  Cross:     ${CROSS}gcc"

# ---- Directory structure ----
mkdir -p \
    "$WORK_DIR"/{dev,proc,sys,lib/modules,tmp} \
    "$WORK_DIR"/sys/kernel

# /dev/console — required for printk output
mknod -m 600 "$WORK_DIR/dev/console" c 5 1 2>/dev/null || true

# ---- Build static init ----
echo "Compiling init.c ..."
"${CROSS}gcc" -O2 -static -o "$WORK_DIR/init" "$SCRIPT_DIR/init.c"
echo "  → $(file "$WORK_DIR/init" | awk -F: '{print $2}')"

# ---- Copy plic_latency.ko ----
KO="$REPO_ROOT/src/latency-profiler/plic_latency.ko"
if [[ ! -f "$KO" ]]; then
    echo "ERROR: plic_latency.ko not found at $KO"
    echo "Build it first:"
    echo "  make -C $REPO_ROOT/src/latency-profiler KDIR=/root/linux ARCH=riscv CROSS_COMPILE=$CROSS"
    exit 1
fi
cp "$KO" "$WORK_DIR/lib/modules/"
cp "$REPO_ROOT/tests/latency_regression.ko" "$WORK_DIR/lib/modules/"
echo "  → Included $(basename "$KO")"

# ---- Pack as cpio ----
echo "Packing initramfs ..."
(cd "$WORK_DIR" && find . | cpio -oH newc --owner=0:0 2>/dev/null | gzip -9) > "$OUTPUT"
echo "  → $OUTPUT ($(du -h "$OUTPUT" | cut -f1))"

# ---- Cleanup ----
rm -rf "$WORK_DIR"
echo "Done."
echo ""
echo "Boot with:"
echo "  qemu-system-riscv64 -M virt -cpu rv64 -m 512M -nographic \\"
echo "    -kernel /root/linux/arch/riscv/boot/Image \\"
echo "    -initrd $OUTPUT \\"
echo "    -append 'console=ttyS0 earlycon=sbi rdinit=/init'"
