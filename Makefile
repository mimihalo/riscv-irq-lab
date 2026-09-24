KDIR          ?= /lib/modules/$(shell uname -r)/build
ARCH          ?= riscv
CROSS_COMPILE ?= riscv64-linux-gnu-
ORANGEPI_KDIR ?= /workspace_riscv/linux-orangepi
MARS_KDIR     ?= /workspace_riscv/mars-buildroot-sdk/linux

# orangepi build dir: use KDIR if explicitly given on command line,
# otherwise fall back to ORANGEPI_KDIR (default: /workspace_riscv/linux-orangepi).
# Usage: make orangepi                          → uses ORANGEPI_KDIR
#        make orangepi KDIR=/other/riscv-tree   → uses that tree instead
_OP_KDIR = $(if $(filter command line,$(origin KDIR)),$(KDIR),$(ORANGEPI_KDIR))
_MARS_KDIR = $(if $(filter command line,$(origin KDIR)),$(KDIR),$(MARS_KDIR))

# Native compiler for host-side userspace tools (plic-inspector, klipper-optimizer)
CC_NATIVE ?= gcc

# Detect whether KDIR is a RISC-V kernel tree (requires CONFIG_RISCV=y in .config).
# Prevents accidentally feeding x86 host kernel headers to the RISC-V cross-compiler,
# which produces errors like "missing argument to -march=" and "-mrecord-mcount".
_KDIR_IS_RISCV := $(shell grep -qs '^CONFIG_RISCV=y' $(KDIR)/.config 2>/dev/null && echo y)

.PHONY: all modules userspace orangepi mars clean test check list-irqs sync-config

all: modules userspace

# ── Kernel module ─────────────────────────────────────────────────────
modules:
ifneq ($(_KDIR_IS_RISCV),y)
	@echo ""
	@echo "ERROR: KDIR=$(KDIR) is not a RISC-V kernel tree (CONFIG_RISCV=y not found)."
	@echo "  Cross-compile against a RISC-V tree:"
	@echo "    make modules KDIR=/path/to/riscv-linux"
	@echo "  Orange Pi RV2 (linux-orangepi):"
	@echo "    make orangepi"
	@echo ""
	@exit 1
endif
	$(MAKE) -C src/latency-profiler KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE)

# ── Userspace tools (built natively; run on target or host) ──────────
# plic-inspector: ncurses PLIC TUI
# klipper-optimizer: plic_setprio utility
userspace:
	$(MAKE) -C src/plic-inspector    CC=$(CC_NATIVE)
	$(MAKE) -C src/klipper-optimizer CC=$(CC_NATIVE)

# Host-only regressions; never access real /dev/mem or IRQ settings.
check: userspace
	CC_NATIVE=$(CC_NATIVE) python3 tests/run_tests.py

# ── Orange Pi RV2 (SpacemiT K1, kernel 6.6.63-ky) ─────────────────────
# Builds all components that can run on the board:
#   - plic_latency.ko      (kernel module: IRQ latency profiler)
#   - plic-inspector-riscv64 (userspace: live PLIC register TUI)
#   - plic_setprio-riscv64   (userspace: PLIC priority setter for klipper)
orangepi:
	$(MAKE) -C src/latency-profiler KDIR=$(_OP_KDIR) \
		ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
		LOCALVERSION=-ky \
		KBUILD_MODPOST_WARN=1
	$(MAKE) -C src/plic-inspector    orangepi
	$(MAKE) -C src/klipper-optimizer orangepi

# ── Milk-V Mars (StarFive JH7110, kernel 5.15) ───────────────────────
# Builds all components that can run on the board:
#   - plic_latency.ko        (kernel module: IRQ latency profiler)
#   - plic-inspector-riscv64  (userspace: live PLIC register TUI)
#   - plic_setprio-riscv64    (userspace: PLIC priority setter)
mars:
	$(MAKE) -C src/latency-profiler KDIR=$(_MARS_KDIR) \
		ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu-
	@# Strip .eh_frame to avoid R_RISCV_SET6/SUB6 relocations unsupported by 5.15 module loader
	find src/latency-profiler -name '*.ko' -exec riscv64-linux-gnu-objcopy --remove-section=.eh_frame --remove-section=.rela.eh_frame {} \;
	$(MAKE) -C src/plic-inspector    mars
	$(MAKE) -C src/klipper-optimizer mars

# ── On-board test targets (run on Orange Pi RV2, requires sudo) ───────
# Quick smoke test — verifies module loads and all debugfs entries exist:
#   make test
# Profile a specific IRQ with GPIO loopback:
#   make test IRQ=42 GPIO=7
# Monitor an IRQ without GPIO (external trigger source):
#   make test IRQ=42
IRQ     ?= 0
GPIO    ?= -1
test:
	sudo bash scripts/run-latency-test.sh \
		$(if $(filter 0,$(IRQ)),--smoke, \
			--irq $(IRQ) \
			$(if $(filter-out -1,$(GPIO)),--gpio $(GPIO))) \
		$(EXTRA_ARGS)

list-irqs:
	bash scripts/run-latency-test.sh --list-irqs

# Fetch the running kernel .config from the board and rebuild headers.
# Fixes struct module layout mismatch (Oops in m_show / lsmod).
# Usage:
#   make sync-config SSH=orangepi@orangepirv2
#   make sync-config CONFIG=/path/to/config   (if already scp'd)
SSH    ?=
CONFIG ?=
sync-config:
	@if [ -z "$(SSH)$(CONFIG)" ]; then \
		echo "Usage: make sync-config SSH=user@host"; \
		echo "       make sync-config CONFIG=/path/to/config"; \
		exit 1; \
	fi
	bash scripts/sync-orangepi-config.sh \
		$(if $(SSH),SSH=$(SSH)) \
		$(if $(CONFIG),CONFIG=$(CONFIG)) \
		KDIR=$(ORANGEPI_KDIR)
	$(MAKE) orangepi

clean:
	$(MAKE) -C src/latency-profiler    clean KDIR=$(KDIR)
	$(MAKE) -C src/plic-inspector      clean
	$(MAKE) -C src/klipper-optimizer   clean
