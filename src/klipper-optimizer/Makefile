CC     ?= gcc
CFLAGS := -O2 -Wall -Wextra -std=c11

all: plic_setprio

plic_setprio: plic_setprio.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f plic_setprio

.PHONY: all clean
