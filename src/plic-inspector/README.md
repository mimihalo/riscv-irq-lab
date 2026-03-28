# plic-inspector

Real-time terminal UI for PLIC register state — like `htop` but for your interrupt controller.

## What It Shows

```
PLIC Inspector v0.1  [VisionFive 2 / JH7110]  base=0x0C000000
────────────────────────────────────────────────────────────────
IRQ  Name            Priority  Pending  H0-En  H1-En  H2-En  H3-En
  1  uart@10000000      3         .       ✓      .      .      .
  2  uart@10010000      3         .       ✓      .      .      .
 32  timer              7         .       ✓      ✓      ✓      ✓
 65  gpio[0]            5        ●        ✓      .      .      .
 66  gpio[1]            5         .       ✓      .      .      .

Threshold:  H0=0  H1=0  H2=7  H3=0
Claim/Complete: last claim H0=65  H1=0  H2=0  H3=0

[q]uit  [r]eset  [+/-] change priority  [t] edit threshold  [h]elp
```

## Build

```bash
make
```

Requires: ncurses-dev, `/dev/mem` access (root), or kernel module backend.

## Backend Options

- `--devmem`: direct `/dev/mem` mapping (requires `CONFIG_STRICT_DEVMEM=n`)
- `--kmod`: use companion kernel module for safe register access (recommended)
- `--dtb-base`: manually specify PLIC base address (hex)

## Usage

```bash
sudo ./plic-inspector --board visionfive2
sudo ./plic-inspector --dtb-base 0x0C000000 --harts 4
```
