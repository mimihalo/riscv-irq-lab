obj-m += plic_latency.o

KDIR          ?= /lib/modules/$(shell uname -r)/build
ORANGEPI_KDIR ?= /workspace_riscv/linux-orangepi
MARS_KDIR     ?= /workspace_riscv/mars-buildroot-sdk/linux
PWD           := $(shell pwd)

# orangepi build dir: ORANGEPI_KDIR by default; KDIR= on command line overrides.
_OP_KDIR = $(if $(filter command line,$(origin KDIR)),$(KDIR),$(ORANGEPI_KDIR))
_MARS_KDIR = $(if $(filter command line,$(origin KDIR)),$(KDIR),$(MARS_KDIR))

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

orangepi:
	$(MAKE) -C $(_OP_KDIR) M=$(PWD) \
		ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
		LOCALVERSION=-ky \
		KBUILD_MODPOST_WARN=1 \
		modules

mars:
	$(MAKE) -C $(_MARS_KDIR) M=$(PWD) \
		ARCH=riscv CROSS_COMPILE=riscv64-linux-gnu- \
		modules

.PHONY: all clean orangepi mars
