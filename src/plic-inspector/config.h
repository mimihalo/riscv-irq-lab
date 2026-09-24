/* SPDX-License-Identifier: MIT */
#ifndef PLIC_CONFIG_H
#define PLIC_CONFIG_H
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "plic.h"

struct inspector_config {
	uint64_t plic_phys;
	int num_harts, num_sources, interval_ms, show_config;
	int contexts[PLIC_MAX_HARTS];
	int hart_ids[PLIC_MAX_HARTS]; /* -1 for a custom context */
	const char *board_name;
};

static int parse_number(const char *s, int min, int max)
{
	char *end;
	long n;
	if (!s || *s < '0' || *s > '9') return -1;
	errno = 0;
	n = strtol(s, &end, 10);
	return errno || *end || n < min || n > max ? -1 : (int)n;
}

static int parse_contexts(const char *s, int *contexts)
{
	int count = 0;
	while (*s) {
		char *end;
		long n;
		if (count == PLIC_MAX_HARTS || *s < '0' || *s > '9') return -1;
		errno = 0;
		n = strtol(s, &end, 10);
		if (errno || n < 0 || n >= PLIC_MAX_CONTEXTS ||
			(*end && *end != ',')) return -1;
		for (int i = 0; i < count; i++) if (contexts[i] == n) return -1;
		contexts[count++] = (int)n;
		if (!*end) return count;
		s = end + 1;
		if (!*s) return -1;
	}
	return -1;
}

static void print_config(const struct inspector_config *cfg)
{
	printf("PLIC %s base=0x%llx sources=1..%d\n", cfg->board_name,
		   (unsigned long long)cfg->plic_phys, cfg->num_sources);
	for (int i = 0; i < cfg->num_harts; i++) {
		printf("column=%d context=%d", i, cfg->contexts[i]);
		if (cfg->hart_ids[i] >= 0) printf(" hart=%d", cfg->hart_ids[i]);
		printf(" enable=0x%x threshold=0x%x\n",
			   PLIC_ENABLE_OFF(cfg->contexts[i], 0), PLIC_THRESHOLD_OFF(cfg->contexts[i]));
	}
	puts("Columns identify PLIC contexts, not Linux CPU IDs. Verify the running DT before edits.");
}

static int parse_config(int argc, char **argv, struct inspector_config *cfg)
{
	const struct plic_board *board = NULL;
	const char *contexts = NULL;
	int base_set = 0, requested_harts = -1, max_source = -1;
	memset(cfg, 0, sizeof(*cfg));
	cfg->num_sources = 64;
	cfg->interval_ms = 100;
	cfg->board_name = "custom";
	for (int i = 0; i < PLIC_MAX_HARTS; i++) cfg->hart_ids[i] = -1;
	for (int i = 1; i < argc; i++) {
		const char *arg = argv[i];
		if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
			printf("Usage: %s --board NAME [options]\n"
				   "       %s --base HEX --contexts C0,C1,... [options]\n"
				   "  --harts N       Use first N configured contexts (legacy option)\n"
				   "  --max-irq N     Highest PLIC source ID, inclusive (1..1023)\n"
				   "  --interval MS   Refresh interval (1..60000)\n"
				   "  --show-config   Print resolved registers without /dev/mem access\n"
				   "  --list-boards   List presets\n", argv[0], argv[0]);
			return 1;
		}
		if (!strcmp(arg, "--list-boards")) {
			for (const struct plic_board *b = plic_boards; b->name; b++) {
				printf("%s base=0x%llx max-source=%d contexts=", b->name,
					   (unsigned long long)b->base, b->num_sources);
				for (int h = 0; h < b->num_harts; h++)
					printf("%s%d", h ? "," : "", plic_smode_ctx(b, h));
				puts("");
			}
			return 1;
		}
		if (!strcmp(arg, "--show-config")) { cfg->show_config = 1; continue; }
		if (i + 1 == argc) goto invalid;
		const char *value = argv[++i];
		if (!strcmp(arg, "--board")) {
			for (board = plic_boards; board->name; board++)
				if (!strcmp(value, board->name)) break;
			if (!board->name) goto invalid;
		} else if (!strcmp(arg, "--base")) {
			char *end;
			if (!isxdigit((unsigned char)*value)) goto invalid;
			errno = 0;
			cfg->plic_phys = strtoull(value, &end, 16);
			if (errno || *end || !cfg->plic_phys || (cfg->plic_phys & 3) ||
				cfg->plic_phys > INT64_MAX - PLIC_MMAP_SIZE) goto invalid;
			base_set = 1;
		} else if (!strcmp(arg, "--contexts")) {
			contexts = value;
		} else if (!strcmp(arg, "--harts")) {
			requested_harts = parse_number(value, 1, PLIC_MAX_HARTS);
			if (requested_harts < 0) goto invalid;
		} else if (!strcmp(arg, "--max-irq")) {
			max_source = parse_number(value, 1, PLIC_MAX_SOURCES);
			if (max_source < 0) goto invalid;
		} else if (!strcmp(arg, "--interval")) {
			cfg->interval_ms = parse_number(value, 1, 60000);
			if (cfg->interval_ms < 0) goto invalid;
		} else goto invalid;
	}
	if (board) {
		if (!base_set) cfg->plic_phys = board->base;
		cfg->num_sources = board->num_sources;
		cfg->board_name = board->name;
		cfg->num_harts = board->num_harts;
		memcpy(cfg->contexts, board->smode_contexts, sizeof(cfg->contexts));
		memcpy(cfg->hart_ids, board->hart_ids, sizeof(cfg->hart_ids));
	}
	if (contexts) {
		cfg->num_harts = parse_contexts(contexts, cfg->contexts);
		if (cfg->num_harts < 0) goto invalid;
		for (int i = 0; i < PLIC_MAX_HARTS; i++) cfg->hart_ids[i] = -1;
	} else if (!board || base_set) {
		fprintf(stderr, "Custom bases require an explicit --contexts list from the platform DT.\n");
		return -1;
	}
	if (!cfg->plic_phys) goto invalid;
	if (base_set) cfg->board_name = "custom";
	if (requested_harts > cfg->num_harts) goto invalid;
	if (requested_harts > 0) cfg->num_harts = requested_harts;
	if (max_source > 0) {
		if (board && !base_set && max_source > board->num_sources) goto invalid;
		cfg->num_sources = max_source;
	}
	return 0;
invalid:
	fprintf(stderr, "Invalid or incomplete configuration; use --help.\n");
	return -1;
}
#endif
