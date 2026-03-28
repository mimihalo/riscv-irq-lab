# plic_latency — Interrupt Latency Profiler

Linux kernel module that measures precise interrupt dispatch latency using `rdcycle`.

## Build

```bash
make KDIR=/lib/modules/$(uname -r)/build
```

## Trigger Modes

### Mode 1: GPIO loopback (recommended for real measurement)

Connect a short wire between two GPIO pins on the same board. The module pulses the
output pin and records `t0 = rdcycle` immediately after the write. When the pulse
reaches the input pin through the PLIC, the handler captures `t1`.

```bash
# IRQ 65 = GPIO[0], GPIO 66 = trigger output on Milk-V Mars
sudo insmod plic_latency.ko irq=65 trigger_gpio=66 trigger_hz=1000
```

### Mode 2: Manual trigger (QEMU / no loopback hardware)

Write any value to the `trigger` debugfs entry to set `t0` manually.

```bash
sudo insmod plic_latency.ko irq=65
echo 1 | sudo tee /sys/kernel/debug/plic_latency/trigger
```

## Usage

```bash
# Load
sudo insmod plic_latency.ko irq=<irq_number> [trigger_gpio=<gpio>] [samples=10000]

# Find IRQ number
cat /proc/interrupts | grep gpio

# Read results
sudo cat /sys/kernel/debug/plic_latency/stats
sudo cat /sys/kernel/debug/plic_latency/histogram

# Adjust CPU frequency for accurate ns conversion (default: 1 GHz)
echo 1500000000 | sudo tee /sys/kernel/debug/plic_latency/cpu_freq_hz

# Reset counters
echo 1 | sudo tee /sys/kernel/debug/plic_latency/reset

# Unload
sudo rmmod plic_latency
```

## Module Parameters

| Parameter | Default | Description |
|-----------|---------|-------------|
| `irq` | required | IRQ number to profile |
| `samples` | 10000 | Number of samples to accumulate |
| `warmup` | 100 | Discarded warm-up samples |
| `trigger_gpio` | -1 (disabled) | GPIO output pin for loopback auto-trigger |
| `trigger_hz` | 1000 | Auto-trigger rate when GPIO mode is active |

## Output Format

```
PLIC Latency Statistics (IRQ 65)
  samples  :  10000
  min      :    312 cy  (  312 ns)
  max      :   4821 cy  ( 4821 ns)
  mean     :    487 cy  (  487 ns)
  stddev   :     43 cy  (   43 ns)
  p50      :    471 cy  (  471 ns)
  p95      :    612 cy  (  612 ns)
  p99      :    891 cy  (  891 ns)
  cpu_freq : 1000000000 Hz
```
