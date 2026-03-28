/* SPDX-License-Identifier: MIT */
/*
 * plic_setprio.c — Set PLIC source priority via /dev/mem
 *
 * Userspace helper for klipper-optimize.sh. Writes a 32-bit priority
 * value to the PLIC source priority register for a given IRQ source.
 *
 * Usage:
 *   plic_setprio <plic_base_hex> <source_id> <priority 0-7>
 *
 * Example (Milk-V Mars, raise GPIO timer to priority 6):
 *   sudo ./plic_setprio 0x0C000000 32 6
 *
 * Requires: root or CAP_SYS_RAWIO, CONFIG_STRICT_DEVMEM=n
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

/* PLIC source priority register offset: 4 bytes per source */
#define PLIC_PRIORITY_OFF(src) ((src) * 4)

/* Map size: cover source priority region (source 0–511 = 2048 bytes, round up to page) */
#define MAP_SIZE   4096UL
#define MAP_MASK   (MAP_SIZE - 1)

int main(int argc, char *argv[])
{
	if (argc != 4) {
		fprintf(stderr,
			"Usage: %s <plic_base_hex> <source_id> <priority>\n"
			"\n"
			"  plic_base_hex  PLIC physical base address (e.g. 0x0C000000)\n"
			"  source_id      IRQ source number (1-indexed; see /proc/interrupts)\n"
			"  priority       Priority level 0-7 (0 = disabled, 7 = highest)\n"
			"\n"
			"Example:\n"
			"  sudo %s 0x0C000000 32 6    # set timer IRQ 32 to priority 6\n"
			"  sudo %s 0x0C000000 101 2   # set USB IRQ 101 to priority 2\n",
			argv[0], argv[0], argv[0]);
		return 1;
	}

	uint64_t plic_base = strtoull(argv[1], NULL, 16);
	int      source    = atoi(argv[2]);
	int      priority  = atoi(argv[3]);

	if (source < 1 || source > 1023) {
		fprintf(stderr, "Error: source_id must be 1–1023 (got %d)\n", source);
		return 1;
	}
	if (priority < 0 || priority > 7) {
		fprintf(stderr, "Error: priority must be 0–7 (got %d)\n", priority);
		return 1;
	}

	/* Register physical address */
	uint64_t reg_phys  = plic_base + PLIC_PRIORITY_OFF(source);
	off_t    page_base = reg_phys & ~MAP_MASK;
	off_t    reg_off   = reg_phys & MAP_MASK;

	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		fprintf(stderr, "open(/dev/mem): %s\n"
			"Hint: run as root; ensure CONFIG_STRICT_DEVMEM=n\n",
			strerror(errno));
		return 1;
	}

	void *map = mmap(NULL, MAP_SIZE, PROT_READ | PROT_WRITE,
			 MAP_SHARED, fd, page_base);
	if (map == MAP_FAILED) {
		fprintf(stderr, "mmap: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	volatile uint32_t *reg = (volatile uint32_t *)((char *)map + reg_off);

	uint32_t old = *reg;
	*reg = (uint32_t)priority;
	uint32_t new = *reg;

	printf("PLIC[0x%lX] source %d priority: %u → %u\n",
	       (unsigned long)reg_phys, source, old & 0x7, new & 0x7);

	if ((new & 0x7) != (uint32_t)priority) {
		fprintf(stderr, "Warning: readback mismatch (expected %d, got %u)\n",
			priority, new & 0x7);
	}

	munmap(map, MAP_SIZE);
	close(fd);
	return 0;
}
