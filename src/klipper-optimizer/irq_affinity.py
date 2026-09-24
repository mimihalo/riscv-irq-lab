#!/usr/bin/env python3
"""Plan Linux IRQ affinity changes; never infer PLIC hardware source IDs."""
import argparse
from pathlib import Path
import re


def parse_mask(text):
    text = text.strip()
    if not re.fullmatch(r"[0-9a-fA-F]{1,8}(?:,[0-9a-fA-F]{8})*", text):
        raise ValueError(f"invalid affinity mask: {text!r}")
    return int(text.replace(",", ""), 16)


def format_mask(mask):
    value = f"{mask:x}"
    chunks = []
    while value:
        chunks.append(value[-8:])
        value = value[:-8]
    return ",".join(reversed(chunks))


def online_mask(text):
    mask = 0
    for item in text.strip().split(","):
        if not re.fullmatch(r"\d+(?:-\d+)?", item):
            raise ValueError("invalid online CPU list")
        bounds = [int(x) for x in item.split("-")]
        lo, hi = bounds[0], bounds[-1]
        if not 0 <= lo <= hi < 4096:
            raise ValueError("invalid online CPU range")
        mask |= ((1 << (hi - lo + 1)) - 1) << lo
    return mask


def plan(irq_root, online, stepper, cpu):
    if not 0 <= cpu < 4096 or not online & (1 << cpu):
        raise ValueError("selected Linux CPU is not online")
    bit = 1 << cpu
    others = online & ~bit
    if not others:
        raise ValueError("at least one other online CPU is required")
    root = Path(irq_root)
    original = (root / str(stepper) / "smp_affinity").read_text().strip()
    parse_mask(original)
    changes = [(stepper, original, format_mask(bit))]
    for path in sorted(root.glob("[0-9]*/smp_affinity"), key=lambda p: int(p.parent.name)):
        irq = int(path.parent.name)
        if irq == stepper:
            continue
        original = path.read_text().strip()
        mask = parse_mask(original)
        if mask & bit:
            target = (mask & others) or others
            changes.append((irq, original, format_mask(target)))
    return changes


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--irq-root", type=Path, required=True)
    parser.add_argument("--online", type=Path, required=True)
    parser.add_argument("--stepper", type=int, required=True)
    parser.add_argument("--cpu", type=int, required=True)
    args = parser.parse_args()
    try:
        for row in plan(args.irq_root, online_mask(args.online.read_text()), args.stepper, args.cpu):
            print(*row)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"Affinity planning failed: {exc}\n")
