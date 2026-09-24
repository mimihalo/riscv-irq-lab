#!/bin/bash
# SPDX-License-Identifier: MIT
#
# Usage: klipper-optimize.sh --stepper-irq N [options]
#   --stepper-irq N        Linux IRQ for affinity (required)
#   --isolate-cpu N        Linux CPU for stepper (default: 3)
#   --isolate-hart N       Compatibility alias for --isolate-cpu (Linux CPU ID)
#   --stepper-source N     Explicit PLIC source; omit for affinity-only tuning
#   --noise-sources N,N    Explicit PLIC sources to lower (no automatic IRQ mapping)
#   --stepper-priority N   Priority 0..7 (default: 6)
#   --noise-priority N     Priority 0..7 (default: 2)
#   --plic-base HEX        Required for any PLIC priority change
#   --restore             Restore saved Linux affinities and PLIC source priorities
#   --dry-run             Print plan without MMIO reads, writes or state changes
#
# Source IDs and the PLIC base must be verified against the board's IRQ domains.
# A GPIO child's local hwirq is not its parent PLIC source.

set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SETPRIO="${IRQ_LAB_SETPRIO:-${SCRIPT_DIR}/plic_setprio}"
STATE_FILE="${IRQ_LAB_STATE_FILE:-/var/lib/klipper-optimize.state}"
PROC_ROOT="${IRQ_LAB_PROC_ROOT:-/proc}"
CPU_ROOT="${IRQ_LAB_CPU_ROOT:-/sys/devices/system/cpu}"
STEPPER_IRQ="" STEPPER_SOURCE="" NOISE_SOURCES="" PLIC_BASE=""
STEPPER_PRIO=6 NOISE_PRIO=2 ISOLATE_CPU=3
DRY_RUN=false RESTORE=false

fail() { echo "[FAIL] $*" >&2; exit 1; }
number() {
    [[ "$2" =~ ^[0-9]{1,10}$ ]] || fail "$1 must be a decimal integer"
    local value=$((10#$2))
    ((value >= $3 && value <= $4)) || fail "$1 must be in $3..$4"
    printf '%d' "$value"
}
run() {
    if $DRY_RUN; then printf '[dry-run] '; printf '%q ' "$@"; printf '\n'
    else "$@"; fi
}
write_affinity() {
    if $DRY_RUN; then
        printf '[dry-run] Linux IRQ %s affinity -> %s\n' "$1" "$2"
    else
        printf '%s\n' "$2" > "$PROC_ROOT/irq/$1/smp_affinity"
    fi
}
read_priority() {
    local value
    value=$("$SETPRIO" "$1" "$2") || return 1
    [[ "$value" =~ ^[0-7]$ ]] || fail "Unsupported saved priority value: $value"
    printf '%s\n' "$value"
}

while (($#)); do
    case "$1" in
        --stepper-irq) STEPPER_IRQ="${2:?missing IRQ}"; shift 2 ;;
        --stepper-source) STEPPER_SOURCE="${2:?missing source}"; shift 2 ;;
        --noise-sources) NOISE_SOURCES="${2:?missing sources}"; shift 2 ;;
        --stepper-priority) STEPPER_PRIO="${2:?missing priority}"; shift 2 ;;
        --noise-priority) NOISE_PRIO="${2:?missing priority}"; shift 2 ;;
        --isolate-hart|--isolate-cpu) ISOLATE_CPU="${2:?missing CPU}"; shift 2 ;;
        --plic-base) PLIC_BASE="${2:?missing base}"; shift 2 ;;
        --restore) RESTORE=true; shift ;;
        --dry-run) DRY_RUN=true; shift ;;
        -h|--help) sed -n '/^# Usage:/,/^$/p' "$0" | sed 's/^# *//'; exit 0 ;;
        *) fail "Unknown option: $1" ;;
    esac
done

$DRY_RUN || [[ $EUID -eq 0 ]] || fail "Run as root to apply/restore changes"
if $RESTORE; then
    [[ -f "$STATE_FILE" ]] || fail "No saved state: $STATE_FILE"
    [[ $(head -n 1 "$STATE_FILE") == '# irq-lab state v2' ]] ||
        fail "Legacy state mixes Linux IRQ and PLIC IDs; inspect it manually before restoring"
    # State is generated with shell escaping before any writes (root-owned).
    source "$STATE_FILE"
    restore_failed=false
    for item in "${SAVED_AFFINITIES[@]}"; do
        if ! write_affinity "${item%%:*}" "${item#*:}"; then
            echo "[FAIL] Could not restore Linux IRQ ${item%%:*}; continuing" >&2
            restore_failed=true
        fi
    done
    for item in "${SAVED_PRIORITIES[@]}"; do
        if ! run "$SETPRIO" "$SAVED_PLIC_BASE" "${item%%:*}" "${item#*:}"; then
            echo "[FAIL] Could not restore PLIC source ${item%%:*}; continuing" >&2
            restore_failed=true
        fi
    done
    $restore_failed && fail "Restore incomplete; saved state retained for retry: $STATE_FILE"
    run rm -f -- "$STATE_FILE"
    exit 0
fi

STEPPER_IRQ=$(number --stepper-irq "$STEPPER_IRQ" 1 2147483647)
ISOLATE_CPU=$(number --isolate-cpu "$ISOLATE_CPU" 0 4095)
STEPPER_PRIO=$(number --stepper-priority "$STEPPER_PRIO" 0 7)
NOISE_PRIO=$(number --noise-priority "$NOISE_PRIO" 0 7)
declare -a PRIORITY_PLAN=() SAVED_AFFINITIES=() SAVED_PRIORITIES=()
if [[ -n "$STEPPER_SOURCE" ]]; then
    STEPPER_SOURCE=$(number --stepper-source "$STEPPER_SOURCE" 1 1023)
    PRIORITY_PLAN+=("$STEPPER_SOURCE:$STEPPER_PRIO")
fi
if [[ -n "$NOISE_SOURCES" ]]; then
    [[ "$NOISE_SOURCES" =~ ^[0-9]+(,[0-9]+)*$ ]] || fail "Invalid --noise-sources list"
    IFS=, read -r -a sources <<< "$NOISE_SOURCES"
    declare -A seen=()
    for src in "${sources[@]}"; do
        src=$(number --noise-sources "$src" 1 1023)
        [[ "$src" != "$STEPPER_SOURCE" ]] || fail "Stepper source must not be lowered as noise"
        [[ -z "${seen[$src]:-}" ]] || fail "Duplicate noise source $src"
        seen[$src]=1
        PRIORITY_PLAN+=("$src:$NOISE_PRIO")
    done
fi
if ((${#PRIORITY_PLAN[@]})); then
    [[ "$PLIC_BASE" =~ ^(0x)?[0-9a-fA-F]{1,16}$ ]] || fail "Explicit --plic-base HEX is required"
    PLIC_BASE=$(python3 -c 'import sys; n=int(sys.argv[1],16); assert 0<n<=(1<<63)-4096 and n%4==0; print(hex(n))' "$PLIC_BASE") || fail "Invalid PLIC base"
    if ! $DRY_RUN && [[ ! -x "$SETPRIO" ]]; then
        cc -O2 -Wall -o "$SETPRIO" "$SCRIPT_DIR/plic_setprio.c"
    fi
fi

# Compute all affinity changes before altering the stepper's affinity.
AFFINITY_PLAN=$(python3 "$SCRIPT_DIR/irq_affinity.py" --irq-root "$PROC_ROOT/irq" \
    --online "$CPU_ROOT/online" --stepper "$STEPPER_IRQ" --cpu "$ISOLATE_CPU")
while read -r irq original target; do
    SAVED_AFFINITIES+=("$irq:$original")
done <<< "$AFFINITY_PLAN"

if ! $DRY_RUN; then
    [[ ! -e "$STATE_FILE" ]] || fail "Existing state must be restored first: $STATE_FILE"
    for item in "${PRIORITY_PLAN[@]}"; do
        src="${item%%:*}"
        original=$(read_priority "$PLIC_BASE" "$src") || fail "Cannot save PLIC source $src priority"
        SAVED_PRIORITIES+=("$src:$original")
    done
    # Save before writes: partial failures remain recoverable with --restore.
    umask 077
    mkdir -p "$(dirname "$STATE_FILE")"
    state_tmp=$(mktemp "${STATE_FILE}.XXXXXX")
    trap 'rm -f -- "$state_tmp"' EXIT
    {
        echo '# irq-lab state v2'
        printf 'SAVED_PLIC_BASE=%q\n' "$PLIC_BASE"
        printf 'SAVED_AFFINITIES=('; printf ' %q' "${SAVED_AFFINITIES[@]}"; echo ' )'
        printf 'SAVED_PRIORITIES=('
        for item in "${SAVED_PRIORITIES[@]}"; do printf ' %q' "$item"; done
        echo ' )'
    } > "$state_tmp"
    mv -- "$state_tmp" "$STATE_FILE"
fi

while read -r irq original target; do
    write_affinity "$irq" "$target"
done <<< "$AFFINITY_PLAN"
for item in "${PRIORITY_PLAN[@]}"; do
    run "$SETPRIO" "$PLIC_BASE" "${item%%:*}" "${item#*:}"
done
if ((${#PRIORITY_PLAN[@]} == 0)); then
    echo 'Affinity-only plan: no PLIC source IDs supplied; no priority registers accessed.'
fi
echo "Plan complete. Verify effective_affinity_list and measure latency separately."
echo "Applied changes can be restored with: $0 --restore"
