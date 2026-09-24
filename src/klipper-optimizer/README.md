# Klipper IRQ optimizer

Plan/apply Linux IRQ affinity separately from PLIC hardware source priority.
Python 3 is required for CPU-mask parsing. Start with a dry run:

```sh
./klipper-optimize.sh --stepper-irq 32 --isolate-cpu 3 --dry-run
sudo ./klipper-optimize.sh --stepper-irq 32 --isolate-cpu 3
sudo ./klipper-optimize.sh --restore
```

`--stepper-irq` always means the Linux IRQ under `/proc/irq`. The default operation
changes only affinities; it does not infer hardware source IDs or access PLIC MMIO.
`--isolate-hart` remains an alias for `--isolate-cpu`, meaning a Linux CPU number.

The selected CPU must be online with at least one other online CPU available.
Other IRQs are selected using a bitwise affinity intersection, excluding the exact
stepper IRQ. Their existing online targets are preserved after removing the
selected CPU; if none remain, they are assigned the other online CPUs. Multiword
comma-separated masks and non-contiguous online CPU lists are supported.

PLIC priority changes require separately verified source IDs and a base address:

```sh
# Example only: Linux IRQ32 -> PLIC source65 has been verified independently.
./klipper-optimize.sh --stepper-irq 32 --isolate-cpu 3 \
  --stepper-source 65 --noise-sources 101,102 --plic-base 0x0c000000 \
  --stepper-priority 6 --noise-priority 2 --dry-run
```

Do not copy a Linux IRQ or a GPIO child's local hwirq into these source options.
Resolve the parent PLIC interrupt using the running DT and IRQ domains. Changing a
GPIO controller's cascade source affects all its children. The script deliberately
does not derive noise priority sources from the Linux affinity list. A stepper
source cannot also appear in the noise list.

The companion `plic_setprio BASE SOURCE [PRIORITY]` reads a priority when its third
argument is omitted, or writes and verifies readback when provided. It accepts
hardware source IDs 1–1023, but the operator must verify the implemented range on
the selected board. Linux drivers may overwrite priorities when masking/unmasking
sources. PLIC priority does not guarantee preemption of an already running handler.

All original affinities/priorities are read and saved before the first change.
A failure leaves `/var/lib/klipper-optimize.state` available for `--restore`; a
second apply refuses to overwrite that state. Dry runs do not read MMIO or create
state. Restore attempts all entries even when one IRQ has disappeared; any failure
retains the state file for retry. Old state files are rejected because they may contain the former Linux IRQ
as source-ID error; inspect those manually before restoring any priority.

After applying, inspect `/proc/irq/*/effective_affinity_list` and measure the actual
workload. The script does not claim a latency improvement from an unverified
one-second wait. `IRQ_LAB_PROC_ROOT`, `IRQ_LAB_CPU_ROOT`, `IRQ_LAB_STATE_FILE` and
`IRQ_LAB_SETPRIO` allow isolated fixture testing; defaults point to the real system.
