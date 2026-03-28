obj-m += plic_latency.o

KDIR          ?= /lib/modules/$(shell uname -r)/build
ORANGEPI_KDIR ?= /workspace_riscv/linux-orangepi
PWD           := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

orangepi:
	$(MAKE) -C $(ORANGEPI_KDIR) M=$(PWD) \
		ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
		KBUILD_MODPOST_WARN=1 \
		modules

.PHONY: all clean orangepi
