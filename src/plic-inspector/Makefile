CC      ?= gcc
CFLAGS  := -O2 -Wall -Wextra -std=c11
LDFLAGS := -lncurses

TARGET  := plic-inspector
SRCS    := plic_inspector.c
HEADERS := plic.h config.h

# Cross-compiler and sysroot for Orange Pi RV2 (riscv64, Ubuntu multiarch)
# Requires: sudo dpkg --add-architecture riscv64 && sudo apt-get install libncurses-dev:riscv64
ORANGEPI_CC     := riscv64-linux-gnu-gcc
ORANGEPI_CFLAGS := $(CFLAGS)
ORANGEPI_LDFLAGS := -L/usr/lib/riscv64-linux-gnu -lncursesw

all: $(TARGET)

$(TARGET): $(SRCS) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

# Cross-compiled binary for Orange Pi RV2 (SpacemiT K1, riscv64)
orangepi: $(SRCS) $(HEADERS)
	$(ORANGEPI_CC) $(ORANGEPI_CFLAGS) \
		-o $(TARGET)-riscv64 $(SRCS) $(ORANGEPI_LDFLAGS)
	@echo "Built: $(TARGET)-riscv64  (riscv64, uses --board orangepirv2)"

# Cross-compiled binary for Milk-V Mars (StarFive JH7110, riscv64)
mars: $(SRCS) $(HEADERS)
	$(ORANGEPI_CC) $(ORANGEPI_CFLAGS) \
		-o $(TARGET)-riscv64 $(SRCS) $(ORANGEPI_LDFLAGS)
	@echo "Built: $(TARGET)-riscv64  (riscv64, uses --board milkvmars)"

clean:
	rm -f $(TARGET) $(TARGET)-riscv64

install: $(TARGET)
	install -m 755 $(TARGET) /usr/local/bin/

.PHONY: all clean install orangepi mars
