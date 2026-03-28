#!/bin/bash
# SPDX-License-Identifier: MIT
#
# klipper-optimize.sh — Configure PLIC priorities and IRQ affinity for
#                       deterministic stepper motor control on RISC-V
#
# Targets Milk-V Mars (JH7110, 4× SiFive U74) running Klipper.
# See src/klipper-optimizer/README.md for the full rationale.
#
# Usage:
#   sudo ./klipper-optimize.sh [options]
#
#   --stepper-irq <n>      IRQ number of the stepper timer (required)
#   --stepper-priority <p> PLIC priority for stepper IRQ (default: 6)
#   --noise-priority <p>   PLIC priority for noise IRQs (default: 2)
#   --isolate-hart <h>     Hart (CPU) to isolate for stepper (default: 3)
#   --plic-base <hex>      PLIC base address (auto-detected if omitted)
#   --restore              Undo all changes made by a previous run
#   --dry-run              Print actions without executing them
#
# Example:
#   sudo ./klipper-optimize.sh --stepper-irq 32
#   sudo ./klipper-optimize.sh --stepper-irq 32 --isolate-hart 3 --dry-run

set -euo pipefail

# ------------------------------------------------------------------ #
# Defaults                                                            #
# ------------------------------------------------------------------ #
STEPPER_IRQ=""
STEPPER_PRIO=6
NOISE_PRIO=2
ISOLATE_HART=3
PLIC_BASE=""
DRY_RUN=false
RESTORE=false
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SETPRIO="${SCRIPT_DIR}/plic_setprio"
STATE_FILE="/var/lib/klipper-optimize.state"

# ------------------------------------------------------------------ #
# Argument parsing                                                    #
# ------------------------------------------------------------------ #
while [[ $# -gt 0 ]]; do
    case "$1" in
        --stepper-irq)      STEPPER_IRQ="$2";    shift 2 ;;
        --stepper-priority) STEPPER_PRIO="$2";   shift 2 ;;
        --noise-priority)   NOISE_PRIO="$2";     shift 2 ;;
        --isolate-hart)     ISOLATE_HART="$2";   shift 2 ;;
        --plic-base)        PLIC_BASE="$2";      shift 2 ;;
        --restore)          RESTORE=true;         shift   ;;
        --dry-run)          DRY_RUN=true;         shift   ;;
        -h|--help)
            sed -n '/^# Usage:/,/^$/p' "$0" | grep -v '^$' | sed 's/^# //'
            exit 0
            ;;
        *) echo "Unknown option: $1" >&2; exit 1 ;;
    esac
done

# ------------------------------------------------------------------ #
# Helpers                                                             #
# ------------------------------------------------------------------ #
run() {
    if $DRY_RUN; then
        echo "[dry-run] $*"
    else
        eval "$@"
    fi
}

info()  { echo "  [INFO]  $*"; }
ok()    { echo "  [ OK ]  $*"; }
warn()  { echo "  [WARN]  $*" >&2; }
fail()  { echo "  [FAIL]  $*" >&2; exit 1; }

check_root() {
    [[ $EUID -eq 0 ]] || fail "This script must be run as root (sudo)."
}

# ------------------------------------------------------------------ #
# Restore previous state                                              #
# ------------------------------------------------------------------ #
restore_state() {
    [[ -f "$STATE_FILE" ]] || fail "No state file found at $STATE_FILE"
    info "Restoring previous configuration from $STATE_FILE ..."
    # shellcheck source=/dev/null
    source "$STATE_FILE"

    for irq_line in "${SAVED_AFFINITIES[@]}"; do
        local irq="${irq_line%%:*}"
        local mask="${irq_line##*:}"
        run "echo '$mask' | tee /proc/irq/$irq/smp_affinity > /dev/null"
        ok "Restored IRQ $irq affinity → $mask"
    done

    if [[ -n "${SAVED_PLIC_BASE:-}" ]]; then
        for prio_line in "${SAVED_PRIORITIES[@]}"; do
            local src="${prio_line%%:*}"
            local prio="${prio_line##*:}"
            run "$SETPRIO $SAVED_PLIC_BASE $src $prio"
            ok "Restored PLIC source $src priority → $prio"
        done
    fi

    run "rm -f '$STATE_FILE'"
    ok "Restore complete."
    exit 0
}

# ------------------------------------------------------------------ #
# Auto-detect PLIC base from /proc/iomem                             #
# ------------------------------------------------------------------ #
detect_plic_base() {
    local base
    base=$(grep -i "plic" /proc/iomem 2>/dev/null \
           | head -1 \
           | awk -F'[-:]' '{print "0x"$1}' \
           | tr -d ' ')
    echo "$base"
}

# ------------------------------------------------------------------ #
# Find noise IRQ numbers (USB, Wi-Fi, Ethernet on the stepper hart)  #
# ------------------------------------------------------------------ #
find_noise_irqs() {
    local stepper_irq="$1"
    local hart_mask
    hart_mask=$(printf '%x' $((1 << ISOLATE_HART)))

    # IRQs currently targeting the stepper hart, excluding the stepper itself
    grep -v "^$stepper_irq\b" /proc/irq/*/smp_affinity 2>/dev/null \
        | awk -F'/' "/${hart_mask}/{print \$4}" \
        | sort -n \
        | uniq
}

# ------------------------------------------------------------------ #
# Read current PLIC priority for a source                            #
# ------------------------------------------------------------------ #
read_plic_priority() {
    local base="$1"
    local src="$2"
    local offset=$(( src * 4 ))
    # Use /dev/mem via python3 (no C binary needed for reads)
    python3 -c "
import mmap, struct, sys
base = $base
offset = $offset
page = base & ~0xFFF
page_off = base & 0xFFF
with open('/dev/mem', 'rb') as f:
    m = mmap.mmap(f.fileno(), 4096, mmap.MAP_PRIVATE, mmap.PROT_READ, offset=page)
    val = struct.unpack_from('<I', m, page_off + offset)[0]
    m.close()
print(val & 7)
" 2>/dev/null || echo "?"
}

# ------------------------------------------------------------------ #
# Build plic_setprio helper if not present                           #
# ------------------------------------------------------------------ #
ensure_setprio() {
    if [[ ! -x "$SETPRIO" ]]; then
        info "Building plic_setprio helper ..."
        run "cc -O2 -o '$SETPRIO' '${SCRIPT_DIR}/plic_setprio.c'"
        ok "Built $SETPRIO"
    fi
}

# ------------------------------------------------------------------ #
# Main                                                                #
# ------------------------------------------------------------------ #
check_root

$RESTORE && restore_state

[[ -n "$STEPPER_IRQ" ]] || fail "--stepper-irq is required"
[[ "$STEPPER_IRQ" =~ ^[0-9]+$ ]] || fail "--stepper-irq must be a number"

echo ""
echo "┌─────────────────────────────────────────────────────────────┐"
echo "│  Klipper IRQ Optimizer for RISC-V                          │"
echo "└─────────────────────────────────────────────────────────────┘"
echo ""

# Verify stepper IRQ exists
[[ -d "/proc/irq/$STEPPER_IRQ" ]] || fail "IRQ $STEPPER_IRQ not found in /proc/irq/"
STEPPER_NAME=$(cat "/proc/irq/$STEPPER_IRQ/actions" 2>/dev/null || echo "unknown")
info "Stepper IRQ: $STEPPER_IRQ ($STEPPER_NAME)"

# Detect PLIC base
if [[ -z "$PLIC_BASE" ]]; then
    PLIC_BASE=$(detect_plic_base)
    [[ -n "$PLIC_BASE" && "$PLIC_BASE" != "0x" ]] \
        || fail "Could not auto-detect PLIC base. Use --plic-base <hex>."
    info "Auto-detected PLIC base: $PLIC_BASE"
else
    info "Using PLIC base: $PLIC_BASE"
fi

# Build helper
ensure_setprio

# ------------------------------------------------------------------ #
# Step 1: Save current state                                          #
# ------------------------------------------------------------------ #
info "Saving current state to $STATE_FILE ..."
declare -a SAVED_AFFINITIES=()
declare -a SAVED_PRIORITIES=()

# Save stepper IRQ affinity
ORIG_STEPPER_AFF=$(cat "/proc/irq/$STEPPER_IRQ/smp_affinity" 2>/dev/null || echo "f")
SAVED_AFFINITIES+=("$STEPPER_IRQ:$ORIG_STEPPER_AFF")

# Save stepper PLIC priority
ORIG_STEPPER_PRIO=$(read_plic_priority "$PLIC_BASE" "$STEPPER_IRQ")
SAVED_PRIORITIES+=("$STEPPER_IRQ:$ORIG_STEPPER_PRIO")

# ------------------------------------------------------------------ #
# Step 2: IRQ affinity — isolate stepper to dedicated hart           #
# ------------------------------------------------------------------ #
echo ""
echo "Step 2: IRQ Affinity"
echo "  Pinning stepper IRQ $STEPPER_IRQ to Hart $ISOLATE_HART ..."

HART_MASK=$(printf '%x' $((1 << ISOLATE_HART)))
run "echo '$HART_MASK' | tee /proc/irq/$STEPPER_IRQ/smp_affinity > /dev/null"
ok "Stepper IRQ $STEPPER_IRQ → Hart $ISOLATE_HART (mask=0x$HART_MASK)"

# Move noise IRQs off the stepper hart
OTHER_MASK=$(printf '%x' $(( (1 << ISOLATE_HART) ^ 0xF )))   # all harts except stepper
NOISE_IRQS=$(find_noise_irqs "$STEPPER_IRQ")
NOISE_MOVED=0

for irq in $NOISE_IRQS; do
    [[ -d "/proc/irq/$irq" ]] || continue
    NAME=$(cat "/proc/irq/$irq/actions" 2>/dev/null || echo "?")
    ORIG=$(cat "/proc/irq/$irq/smp_affinity" 2>/dev/null || echo "f")
    SAVED_AFFINITIES+=("$irq:$ORIG")

    run "echo '$OTHER_MASK' | tee /proc/irq/$irq/smp_affinity > /dev/null"
    info "  Moved IRQ $irq ($NAME) → mask=0x$OTHER_MASK"
    NOISE_MOVED=$(( NOISE_MOVED + 1 ))
done

ok "Moved $NOISE_MOVED noise IRQs off Hart $ISOLATE_HART"

# ------------------------------------------------------------------ #
# Step 3: PLIC priority tuning                                        #
# ------------------------------------------------------------------ #
echo ""
echo "Step 3: PLIC Priority"

run "$SETPRIO $PLIC_BASE $STEPPER_IRQ $STEPPER_PRIO"
ok "Stepper IRQ $STEPPER_IRQ priority → $STEPPER_PRIO"

for irq in $NOISE_IRQS; do
    ORIG_PRIO=$(read_plic_priority "$PLIC_BASE" "$irq")
    SAVED_PRIORITIES+=("$irq:$ORIG_PRIO")
    run "$SETPRIO $PLIC_BASE $irq $NOISE_PRIO"
done

ok "Noise IRQs priority → $NOISE_PRIO"

# ------------------------------------------------------------------ #
# Step 4: Write state file for --restore                              #
# ------------------------------------------------------------------ #
if ! $DRY_RUN; then
    {
        echo "SAVED_PLIC_BASE=$PLIC_BASE"
        echo "declare -a SAVED_AFFINITIES=("
        for item in "${SAVED_AFFINITIES[@]}"; do echo "  \"$item\""; done
        echo ")"
        echo "declare -a SAVED_PRIORITIES=("
        for item in "${SAVED_PRIORITIES[@]}"; do echo "  \"$item\""; done
        echo ")"
    } > "$STATE_FILE"
    info "State saved to $STATE_FILE (use --restore to undo)"
fi

# ------------------------------------------------------------------ #
# Step 5: Measure and validate                                        #
# ------------------------------------------------------------------ #
echo ""
echo "Step 5: Latency Validation"

LATENCY_MODULE="/sys/kernel/debug/plic_latency"
if [[ -d "$LATENCY_MODULE" ]]; then
    run "echo 1 > $LATENCY_MODULE/reset"
    info "Collecting 1000 samples (wait ~1s) ..."
    sleep 1
    STATS=$(cat "$LATENCY_MODULE/stats" 2>/dev/null || echo "")
    if [[ -n "$STATS" ]]; then
        echo "$STATS" | grep -E "samples|p99|mean" | sed 's/^/  /'
        P99_NS=$(echo "$STATS" | grep "p99" | grep -o '[0-9]* ns' | awk '{print $1}')
        if [[ -n "$P99_NS" ]]; then
            if [[ "$P99_NS" -le 2000 ]]; then
                ok "P99 = ${P99_NS} ns ✓ (target: ≤ 2000 ns)"
            else
                warn "P99 = ${P99_NS} ns — above 2 µs target (Klipper may still show errors)"
                warn "Try: add 'isolcpus=$ISOLATE_HART nohz_full=$ISOLATE_HART' to kernel cmdline"
            fi
        fi
    fi
else
    warn "plic_latency module not loaded — skipping validation"
    info "To validate: insmod src/latency-profiler/plic_latency.ko irq=$STEPPER_IRQ"
fi

echo ""
echo "Done. To revert all changes: sudo $0 --restore"
echo ""
