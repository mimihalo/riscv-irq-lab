#!/bin/bash
# run-latency-test.sh — PLIC interrupt latency profiler runner
#
# MODES:
#   Board preset:   sudo ./scripts/run-latency-test.sh --board milkvmars
#   GPIO loopback:  sudo ./scripts/run-latency-test.sh --input-gpio 72 --gpio 71
#   Monitor only:   sudo ./scripts/run-latency-test.sh --irq <n>
#   Smoke test:     sudo ./scripts/run-latency-test.sh --smoke
#   List IRQs:      sudo ./scripts/run-latency-test.sh --list-irqs
#
# EXAMPLES:
#   # Orange Pi RV2 loopback: Pin 13 (GPIO72) input ← wire → Pin 11 (GPIO71) output
#   sudo ./scripts/run-latency-test.sh --board orangepirv2
#   sudo ./scripts/run-latency-test.sh --input-gpio 72 --gpio 71 --hz 500
#   # Milk-V Mars loopback: Pin 31 (GPIO45) input ← wire → Pin 29 (GPIO44) output
#   sudo ./scripts/run-latency-test.sh --board milkvmars
#   sudo ./scripts/run-latency-test.sh --input-gpio 45 --gpio 44 --hz 1000
#   sudo ./scripts/run-latency-test.sh --irq 18 --freq 1600000000
#   sudo ./scripts/run-latency-test.sh --smoke

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# KO can be overridden by env var for deployed-to-board usage (e.g. KO=~/plic_latency.ko)
KO="${KO:-$SCRIPT_DIR/../src/latency-profiler/plic_latency.ko}"
DEBUGFS_DIR="/sys/kernel/debug/plic_latency"
MODULE="plic_latency"

# ── Defaults ───────────────────────────────────────────────────────────
IRQ_NUM=""
GPIO=-1
INPUT_GPIO=-1          # GPIO input for loopback; module resolves IRQ via gpio_to_irq()
CPU_FREQ_HZ=0          # 0 = auto-detect
NUM_SAMPLES=10000
WARMUP=100
TRIGGER_HZ=1000
INTERVAL=3             # live refresh interval (seconds)
SMOKE=0
LIST_IRQS=0
BOARD=""               # board preset name (orangepirv2, milkvmars)

# ── Usage ──────────────────────────────────────────────────────────────
usage() {
    cat <<EOF
Usage: sudo $0 --board <name> [options]                      # board preset (recommended)
       sudo $0 --input-gpio <g> --gpio <g> [options]   # GPIO loopback (manual)
       sudo $0 --irq <n> [--gpio <g>] [options]         # direct IRQ number
       sudo $0 --smoke
       sudo $0 --list-irqs

Options:
  --board <name>    Board preset: orangepirv2, milkvmars (sets GPIO pins automatically)
  --input-gpio <g>  GPIO input pin for loopback (module resolves IRQ via gpio_to_irq)
  --irq <n>         IRQ number to profile (required if --input-gpio not used)
  --gpio <g>        GPIO output pin for loopback auto-trigger
  --freq <hz>       CPU frequency in Hz (default: auto-detected)
  --samples <n>     Samples to collect (default: $NUM_SAMPLES)
  --warmup <n>      Warm-up samples to discard (default: $WARMUP)
  --hz <n>          GPIO auto-trigger rate in Hz (default: $TRIGGER_HZ)
  --interval <s>    Live stats refresh interval in seconds (default: $INTERVAL)
  --smoke           Quick smoke test: load irq=0, verify debugfs, unload
  --list-irqs       Print /proc/interrupts and exit (no root required)

Board presets:
  orangepirv2   Pin 11 (GPIO71 output) ←wire→ Pin 13 (GPIO72 input)
  milkvmars     Pin 29 (GPIO44 output) ←wire→ Pin 31 (GPIO45 input)
EOF
    exit 1
}

# ── Parse args ─────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
    case "$1" in
        --board)       BOARD="$2";         shift 2 ;;
        --irq)         IRQ_NUM="$2";      shift 2 ;;
        --gpio)        GPIO="$2";         shift 2 ;;
        --input-gpio)  INPUT_GPIO="$2";   shift 2 ;;
        --freq)        CPU_FREQ_HZ="$2";  shift 2 ;;
        --samples)     NUM_SAMPLES="$2";  shift 2 ;;
        --warmup)      WARMUP="$2";       shift 2 ;;
        --hz)          TRIGGER_HZ="$2";   shift 2 ;;
        --interval)    INTERVAL="$2";     shift 2 ;;
        --smoke)       SMOKE=1; IRQ_NUM=0; shift ;;
        --list-irqs)   LIST_IRQS=1;        shift ;;
        -h|--help)     usage ;;
        *) echo "Unknown option: $1" >&2; usage ;;
    esac
done

# ── Board presets ─────────────────────────────────────────────────────
# Apply preset GPIO pins if --board is given and --input-gpio/--gpio not overridden.
if [[ -n "$BOARD" ]]; then
    case "$BOARD" in
        orangepirv2)
            [[ "$INPUT_GPIO" -lt 0 ]] && INPUT_GPIO=72
            [[ "$GPIO" -lt 0 ]]       && GPIO=71
            echo "Board preset: Orange Pi RV2 — GPIO71 (output) → GPIO72 (input)"
            ;;
        milkvmars|mars)
            [[ "$INPUT_GPIO" -lt 0 ]] && INPUT_GPIO=45
            [[ "$GPIO" -lt 0 ]]       && GPIO=44
            echo "Board preset: Milk-V Mars — GPIO44 (output) → GPIO45 (input)"
            ;;
        *)
            echo "ERROR: unknown board preset '$BOARD' (known: orangepirv2, milkvmars)" >&2
            exit 1
            ;;
    esac
fi

# ── List IRQs mode ─────────────────────────────────────────────────────
if [[ "$LIST_IRQS" -eq 1 ]]; then
    echo "Active IRQs on this system:"
    echo ""
    awk 'NR==1 { printf "  %-6s %s\n", "IRQ", $0; next }
         /[0-9]/ { n=$1; gsub(/:/, "", n);
                   if ($2+0 > 0) printf "  %-6s %s\n", n, $0 }' \
        /proc/interrupts
    exit 0
fi

# ── Validate ───────────────────────────────────────────────────────────
# GPIO loopback mode (--input-gpio): module resolves IRQ internally via gpio_to_irq.
# Direct mode (--irq): caller supplies the IRQ number explicitly.
if [[ "$SMOKE" -eq 0 && "$LIST_IRQS" -eq 0 ]]; then
    if [[ "$INPUT_GPIO" -lt 0 && -z "$IRQ_NUM" ]]; then
        echo "ERROR: --input-gpio <g> or --irq <n> is required (or use --smoke / --list-irqs)" >&2
        usage
    fi
    if [[ "$INPUT_GPIO" -ge 0 && "$GPIO" -lt 0 ]]; then
        echo "ERROR: --gpio <output-pin> is required with --input-gpio (loopback needs both ends)" >&2
        usage
    fi
fi

if [[ $EUID -ne 0 ]]; then
    echo "ERROR: must run as root:  sudo $0 $*" >&2
    exit 1
fi

if [[ ! -f "$KO" ]]; then
    echo "ERROR: .ko not found at: $KO" >&2
    echo "  Build first:  make -C $(dirname "$SCRIPT_DIR") orangepi" >&2
    exit 1
fi

# ── CPU frequency auto-detect ──────────────────────────────────────────
detect_cpu_freq() {
    local f
    # cpufreq sysfs — most reliable on real hardware (value in kHz)
    for f in /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq \
              /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq; do
        if [[ -r "$f" ]]; then
            echo $(( $(cat "$f") * 1000 ))
            return
        fi
    done
    # /proc/cpuinfo "cpu MHz" (may be absent on some RISC-V kernels)
    if grep -q "cpu MHz" /proc/cpuinfo 2>/dev/null; then
        local mhz
        mhz=$(grep "cpu MHz" /proc/cpuinfo | head -1 | awk -F': ' '{printf "%.0f", $2}')
        echo $(( mhz * 1000000 ))
        return
    fi
    # Fallback: SpacemiT K1 nominal max 1.6 GHz
    echo 1600000000
}

if [[ "$CPU_FREQ_HZ" -eq 0 ]]; then
    CPU_FREQ_HZ=$(detect_cpu_freq)
    echo "Auto-detected CPU freq: ${CPU_FREQ_HZ} Hz ($(( CPU_FREQ_HZ / 1000000 )) MHz)"
fi

# ── Histogram renderer ─────────────────────────────────────────────────
render_histogram() {
    local hist_file="$DEBUGFS_DIR/histogram"
    [[ -r "$hist_file" ]] || { echo "  (histogram not available)"; return; }

    local data
    data=$(grep -v '^#' "$hist_file" | grep -v '^[[:space:]]*$' || true)
    if [[ -z "$data" ]]; then
        echo "  (no histogram data yet)"
        return
    fi

    local max_count
    max_count=$(echo "$data" | awk '{print $2}' | sort -n | tail -1)
    if [[ "${max_count:-0}" -eq 0 ]]; then
        echo "  (empty histogram)"
        return
    fi

    local bar_width=50
    local unit=$(( max_count / bar_width + 1 ))
    printf "  %-10s  %-8s  distribution (each █ ≈ %s samples)\n" \
        "latency" "count" "$unit"
    printf "  %-10s  %-8s  %s\n" \
        "----------" "--------" "$(printf '%.0s─' $(seq 1 $bar_width))"

    echo "$data" | while read -r ns count; do
        local bar_len=$(( count * bar_width / max_count ))
        local bar
        bar=$(printf '%*s' "$bar_len" '' | tr ' ' '█')
        printf "  %-10s  %-8s  %s\n" "${ns}ns" "$count" "$bar"
    done
}

# ── Final results + cleanup (runs on EXIT / Ctrl+C) ────────────────────
cleanup() {
    local exit_code=$?
    echo ""
    echo "══════════════════════════════════════════════════════════════"
    echo "  Final Results"
    echo "══════════════════════════════════════════════════════════════"
    if [[ -r "$DEBUGFS_DIR/stats" ]]; then
        cat "$DEBUGFS_DIR/stats" | sed 's/^/  /'
    fi
    echo ""
    render_histogram
    echo ""
    echo "Unloading $MODULE..."
    rmmod "$MODULE" 2>/dev/null && echo "  rmmod OK" || echo "  (already unloaded)"
    # GPIO cleanup is handled by the module's exit function (gpio_free)
    exit $exit_code
}
trap cleanup EXIT
trap 'trap - EXIT; cleanup; exit 130' INT TERM

# ── Load module ────────────────────────────────────────────────────────
# GPIO loopback mode: the module calls gpio_request() + gpio_to_irq() +
# irq_set_irq_type() internally — no sysfs GPIO setup needed here.
if lsmod | grep -q "^$MODULE "; then
    echo "WARNING: $MODULE already loaded — unloading first"
    rmmod "$MODULE"
fi

if [[ "$INPUT_GPIO" -ge 0 ]]; then
    # GPIO loopback mode: module resolves IRQ from input_gpio internally
    INSMOD_ARGS="input_gpio=$INPUT_GPIO num_samples=$NUM_SAMPLES warmup_samples=$WARMUP"
    INSMOD_ARGS+=" trigger_gpio=$GPIO trigger_hz=$TRIGGER_HZ"
else
    # Direct IRQ mode: caller supplies irq_num
    INSMOD_ARGS="irq_num=$IRQ_NUM num_samples=$NUM_SAMPLES warmup_samples=$WARMUP"
    [[ "$GPIO" -ge 0 ]] && INSMOD_ARGS+=" trigger_gpio=$GPIO trigger_hz=$TRIGGER_HZ"
fi

echo "Loading: insmod $(basename "$KO") $INSMOD_ARGS"
insmod "$KO" $INSMOD_ARGS

# The module uses ktime_get_raw_fast_ns() for timing (unit = nanoseconds).
# cpu_freq_hz is retained only for compatibility; current output is always ns.
# The auto-detected CPU_FREQ_HZ is shown for reference only.
echo "Setting cpu_freq_hz = 1000000000 (ktime/ns mode; CPU ≈ $(( CPU_FREQ_HZ / 1000000 )) MHz)"
echo "1000000000" > "$DEBUGFS_DIR/cpu_freq_hz"

# ── Smoke test mode ────────────────────────────────────────────────────
if [[ "$SMOKE" -eq 1 ]]; then
    echo ""
    echo "── Smoke Test ─────────────────────────────────────────────────"
    echo "Checking debugfs entries under $DEBUGFS_DIR/:"

    PASS=1
    for entry in stats histogram reset trigger cpu_freq_hz; do
        if [[ -e "$DEBUGFS_DIR/$entry" ]]; then
            printf "  [OK]   %s\n" "$entry"
        else
            printf "  [FAIL] %s  ← MISSING\n" "$entry"
            PASS=0
        fi
    done

    echo ""
    echo "── stats output ───────────────────────────────────────────────"
    cat "$DEBUGFS_DIR/stats" | sed 's/^/  /'

    echo ""
    if [[ "$PASS" -eq 1 ]]; then
        echo "Smoke test PASSED"
    else
        echo "Smoke test FAILED — one or more debugfs entries missing"
        exit 1
    fi
    exit 0   # cleanup trap fires: rmmod
fi

# ── Live monitoring loop ───────────────────────────────────────────────
if [[ "$INPUT_GPIO" -ge 0 ]]; then
    MODE_DESC="GPIO loopback  input=GPIO${INPUT_GPIO}  trigger=GPIO${GPIO}  ${TRIGGER_HZ} Hz"
    IRQ_DESC="GPIO${INPUT_GPIO} → gpio_to_irq() (resolved by module)"
elif [[ "$GPIO" -ge 0 ]]; then
    MODE_DESC="direct IRQ + GPIO trigger  gpio=${GPIO}  ${TRIGGER_HZ} Hz"
    IRQ_DESC="$IRQ_NUM"
else
    MODE_DESC="monitor-only (external IRQ source)"
    IRQ_DESC="$IRQ_NUM"
fi

echo ""
echo "Mode     : $MODE_DESC"
echo "IRQ      : $IRQ_DESC"
echo "Target   : $NUM_SAMPLES samples  (warmup: $WARMUP)"
echo "Timing   : ktime_get_raw_fast_ns (ns units); CPU ≈ $(( CPU_FREQ_HZ / 1000000 )) MHz"
echo "Refresh  : every ${INTERVAL}s"
echo "Press Ctrl+C to stop and view final results."
echo ""

while true; do
    # Extract sample count without dying if debugfs is briefly unavailable
    sample_count=$(grep -m1 'samples' "$DEBUGFS_DIR/stats" 2>/dev/null \
                    | awk '{print $3}' || echo "?")

    tput clear 2>/dev/null || printf '\033[2J\033[H'
    echo "══ plic_latency — IRQ: $IRQ_DESC  [$(date '+%H:%M:%S')]  samples: ${sample_count} / $NUM_SAMPLES ══"
    echo "   Mode: $MODE_DESC"
    echo ""

    cat "$DEBUGFS_DIR/stats" 2>/dev/null | sed 's/^/  /' || true
    echo ""
    render_histogram

    echo ""
    echo "  Ctrl+C → stop and show final results"

    sleep "$INTERVAL"
done
