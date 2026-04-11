#!/bin/bash
# sync-orangepi-config.sh — Fetch the running kernel .config from Orange Pi RV2,
# apply mandatory out-of-tree module overrides, and regenerate build headers.
#
# Root cause this solves:
#   struct module layout mismatches between linux-orangepi/.config and the
#   running kernel cause kernel Oops in m_show (lsmod / /proc/modules) because
#   the kernel accesses module struct fields at wrong offsets.  The only safe
#   fix is to use the EXACT config that was used to compile the running kernel.
#
# Usage:
#   ./scripts/sync-orangepi-config.sh SSH=orangepi@orangepirv2
#   ./scripts/sync-orangepi-config.sh CONFIG=/path/to/already-fetched.config

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KDIR="${KDIR:-/workspace_riscv/linux-orangepi}"
SSH=""
CONFIG_SRC=""

for arg in "$@"; do
    case "$arg" in
        SSH=*)    SSH="${arg#SSH=}" ;;
        CONFIG=*) CONFIG_SRC="${arg#CONFIG=}" ;;
        KDIR=*)   KDIR="${arg#KDIR=}" ;;
        *) echo "Unknown argument: $arg" >&2; exit 1 ;;
    esac
done

if [[ -z "$SSH" && -z "$CONFIG_SRC" ]]; then
    cat <<EOF
Usage:
  $0 SSH=user@host        Fetch config from running kernel on board
  $0 CONFIG=/path/to/cfg  Use a config file you already copied

The script will:
  1. Copy the running kernel .config to $KDIR/.config
  2. Apply mandatory out-of-tree module overrides:
       CONFIG_MODVERSIONS=n  (avoid CRC symbol mismatch)
       CONFIG_UBSAN=n        (avoid __ubsan_handle_* undefined symbols)
  3. Run 'make olddefconfig' to resolve any new/removed symbols
  4. Run 'make prepare modules_prepare LOCALVERSION=-ky' to regenerate headers
  5. Print a diff of what changed vs. the board's original config
EOF
    exit 1
fi

# ── Step 1: get config ─────────────────────────────────────────────────
TMPCONFIG="$(mktemp)"
trap 'rm -f "$TMPCONFIG"' EXIT

if [[ -n "$CONFIG_SRC" ]]; then
    echo "==> Using local config: $CONFIG_SRC"
    cp "$CONFIG_SRC" "$TMPCONFIG"
else
    echo "==> Fetching running kernel config from $SSH ..."
    # Try /boot/config-$(uname -r) first, then /proc/config.gz
    if ssh "$SSH" 'test -f /boot/config-$(uname -r)' 2>/dev/null; then
        ssh "$SSH" 'cat /boot/config-$(uname -r)' > "$TMPCONFIG"
        echo "    Source: /boot/config-\$(uname -r)"
    elif ssh "$SSH" 'test -r /proc/config.gz' 2>/dev/null; then
        ssh "$SSH" 'zcat /proc/config.gz' > "$TMPCONFIG"
        echo "    Source: /proc/config.gz"
    else
        echo "ERROR: Neither /boot/config-* nor /proc/config.gz found on $SSH" >&2
        echo "  Try: CONFIG_IKCONFIG_PROC — check if it's compiled in" >&2
        exit 1
    fi
fi

echo "    $(grep -c 'CONFIG_.*=y' "$TMPCONFIG") options enabled"

# ── Step 2: apply mandatory overrides ─────────────────────────────────
echo ""
echo "==> Applying mandatory out-of-tree module overrides ..."

apply_override() {
    local key="$1"
    if grep -q "^${key}=" "$TMPCONFIG" 2>/dev/null; then
        sed -i "s|^${key}=.*|# ${key} is not set|" "$TMPCONFIG"
    elif grep -q "^# ${key} is not set" "$TMPCONFIG" 2>/dev/null; then
        : # already disabled
    else
        echo "# ${key} is not set" >> "$TMPCONFIG"
    fi
    echo "    ${key}=n  (was: $(grep "^${key}" /workspace_riscv/linux-orangepi/.config 2>/dev/null || echo 'not set'))"
}

# CONFIG_MODVERSIONS=n: the running kernel was built without it;
# keeping it on adds CRC checksums that the kernel can't verify → load failure.
apply_override CONFIG_MODVERSIONS
apply_override CONFIG_ASM_MODVERSIONS

# CONFIG_UBSAN=n: running kernel has no UBSan runtime → __ubsan_handle_*
# symbols are missing → Unknown symbol on insmod.
apply_override CONFIG_UBSAN
apply_override CONFIG_UBSAN_BOUNDS
apply_override CONFIG_UBSAN_BOUNDS_STRICT
apply_override CONFIG_UBSAN_SHIFT
apply_override CONFIG_UBSAN_BOOL
apply_override CONFIG_UBSAN_ENUM
apply_override CONFIG_UBSAN_SANITIZE_ALL

# ── Step 3: install config ─────────────────────────────────────────────
echo ""
echo "==> Installing config into $KDIR/.config ..."
sudo cp "$TMPCONFIG" "$KDIR/.config"

# ── Step 4: olddefconfig + modules_prepare ────────────────────────────
echo ""
echo "==> Running olddefconfig (resolves new/removed symbols) ..."
sudo make -C "$KDIR" \
    ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
    LOCALVERSION=-ky \
    olddefconfig 2>&1 | grep -v '^#' | head -20 || true

echo ""
echo "==> Running prepare + modules_prepare ..."
sudo make -C "$KDIR" \
    ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
    LOCALVERSION=-ky \
    prepare modules_prepare 2>&1 | tail -8

echo ""
echo "==> kernel.release: $(cat "$KDIR/include/config/kernel.release")"
echo ""
echo "Done.  Rebuild the module:"
echo "  make -C $(dirname "$SCRIPT_DIR") orangepi"
