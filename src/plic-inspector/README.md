# plic-inspector

An ncurses UI for PLIC hardware source priority/pending bits and explicitly
selected contexts' enable/threshold registers. Claim registers are never read.

```sh
make
./plic-inspector --board milkvmars --show-config
sudo ./plic-inspector --board milkvmars
sudo ./plic-inspector --base 0x0c000000 --contexts 2,4,6,8 --max-irq 136
```

`--show-config` prints the resolved register offsets without opening `/dev/mem`.
`--contexts` supplies hardware context IDs from the platform's DT
`interrupts-extended` ordering. The Milk-V Mars preset uses hart IDs 1–4 and
S-mode contexts 2,4,6,8. QEMU uses 1,3,5,7; Orange Pi RV2 uses 1,3,…,15.
Verify presets against the running firmware/DT before editing hardware.

Columns are labeled `C<context>`, not Linux CPU numbers. `t` asks for a displayed
column index and threshold; `+`/`-` change the selected hardware source priority.
`--harts N` is retained to select the first N configured columns. A custom base
requires an explicit `--contexts` list, with at most eight contexts numbered 0–15.
`--max-irq N` includes source N; source zero is reserved. `q` quits.

Linux IRQ numbers and PLIC source IDs are different namespaces. The old automatic
name lookup by equal numeric IDs was removed: the UI now labels Linux IRQ mapping
as unresolved. A GPIO child's local hwirq is not its parent PLIC source.

Build requires ncurses development headers. Runtime uses `/dev/mem` with suitable
permissions; there is no companion kernel backend. Earlier README flags such as
`--kmod`, `--devmem`, `--dtb-base` and `--set-priority` were not implemented.
