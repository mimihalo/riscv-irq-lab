/* SPDX-License-Identifier: MIT */
/*
 * plic_setprio.c — Set PLIC source priority via /dev/mem
 *
 * Userspace helper for klipper-optimize.sh. Writes a 32-bit priority
 * value to the PLIC source priority register for a given IRQ source.
 *
 * Usage:
 *   plic_setprio <plic_base_hex> <source_id> [priority 0-7]
 * Omit priority to read the raw register without writing.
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
#include <ctype.h>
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
	if (argc != 3 && argc != 4) {
		fprintf(stderr,
			"Usage: %s <plic_base_hex> <source_id> [priority]\n"
			"\n"
			"  plic_base_hex  PLIC physical base address (e.g. 0x0C000000)\n"
			"  source_id      PLIC hardware source (1-indexed, NOT the Linux IRQ)\n"
			"  priority       Priority level 0-7 (0 = disabled, 7 = highest)\n"
			"\n"
			"Example:\n"
			"  sudo %s 0x0C000000 32 6    # set verified PLIC source 32 to priority 6\n"
			"  sudo %s 0x0C000000 101 2   # set verified PLIC source 101 to priority 2\n",
			argv[0], argv[0], argv[0]);
		return 1;
	}

	char *end;
	errno = 0;
	uint64_t plic_base = strtoull(argv[1], &end, 16);
	if (errno || *end || !isxdigit((unsigned char)argv[1][0]) ||
		!plic_base || (plic_base & 3) || plic_base > INT64_MAX - MAP_SIZE) {
		fprintf(stderr, "Error: invalid/alignment/overflow in PLIC base\n");
		return 1;
	}
	errno = 0;
	long source = strtol(argv[2], &end, 10);
	if (errno || *end || argv[2][0] < '0' || argv[2][0] > '9' || source < 1 || source > 1023) {
		fprintf(stderr, "Error: source_id must be a decimal PLIC source in 1..1023\n");
		return 1;
	}
	long priority = 0;
	if (argc == 4) {
		errno = 0;
		priority = strtol(argv[3], &end, 10);
		if (errno || *end || argv[3][0] < '0' || argv[3][0] > '9' || priority < 0 || priority > 7) {
			fprintf(stderr, "Error: priority must be a decimal integer in 0..7\n");
			return 1;
		}
	}

	/* Register physical address */
	uint64_t reg_phys  = plic_base + PLIC_PRIORITY_OFF(source);
	off_t    page_base = reg_phys & ~MAP_MASK;
	off_t    reg_off   = reg_phys & MAP_MASK;

	int fd = open("/dev/mem", (argc == 4 ? O_RDWR : O_RDONLY) | O_SYNC);
	if (fd < 0) {
		fprintf(stderr, "open(/dev/mem): %s\n"
			"Hint: run as root; ensure CONFIG_STRICT_DEVMEM=n\n",
			strerror(errno));
		return 1;
	}

	void *map = mmap(NULL, MAP_SIZE, PROT_READ | (argc == 4 ? PROT_WRITE : 0),
			 MAP_SHARED, fd, page_base);
	if (map == MAP_FAILED) {
		fprintf(stderr, "mmap: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	volatile uint32_t *reg = (volatile uint32_t *)((char *)map + reg_off);

	uint32_t old = *reg;
	int result = 0;
	if (argc == 3) {
		printf("%u\n", old);
	} else {
		*reg = (uint32_t)priority;
		uint32_t actual = *reg;
		printf("PLIC[0x%lX] source %ld priority: %u → %u\n",
			   (unsigned long)reg_phys, source, old, actual);
		if (actual != (uint32_t)priority) {
			fprintf(stderr, "Error: readback mismatch (expected %ld, got %u)\n", priority, actual);
			result = 1;
		}
	}

	munmap(map, MAP_SIZE);
	close(fd);
	return result;
}
