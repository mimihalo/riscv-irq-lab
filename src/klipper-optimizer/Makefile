CC     ?= gcc
CFLAGS := -O2 -Wall -Wextra -std=c11

# Cross-compiler for Orange Pi RV2 (riscv64)
ORANGEPI_CC := riscv64-linux-gnu-gcc

all: plic_setprio

plic_setprio: plic_setprio.c
	$(CC) $(CFLAGS) -o $@ $<

# Cross-compiled binary for Orange Pi RV2 (SpacemiT K1, riscv64)
orangepi: plic_setprio.c
	$(ORANGEPI_CC) $(CFLAGS) -o plic_setprio-riscv64 $<
	@echo "Built: plic_setprio-riscv64  (riscv64)"

# Cross-compiled binary for Milk-V Mars (StarFive JH7110, riscv64)
mars: plic_setprio.c
	$(ORANGEPI_CC) $(CFLAGS) -o plic_setprio-riscv64 $<
	@echo "Built: plic_setprio-riscv64  (riscv64)"

clean:
	rm -f plic_setprio plic_setprio-riscv64

.PHONY: all clean orangepi mars
