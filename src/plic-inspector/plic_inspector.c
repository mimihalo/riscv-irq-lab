/* SPDX-License-Identifier: MIT */
#define _XOPEN_SOURCE  600
#define _BSD_SOURCE         /* getpagesize on glibc < 2.20 */
#define _DEFAULT_SOURCE     /* getpagesize on glibc >= 2.20 */
/*
 * plic_inspector.c — Real-time ncurses TUI for PLIC register state
 *
 * Displays per-source priority, pending status, per-hart enable bits,
 * and per-hart threshold. Allows interactive priority and threshold edits.
 *
 * Requires root (CAP_SYS_RAWIO) for /dev/mem access.
 * Requires CONFIG_STRICT_DEVMEM=n or /proc/sys/vm/mmap_min_addr=0 on some boards.
 *
 * Build:  make
 * Usage:  sudo ./plic-inspector --board milkvmars
 *         sudo ./plic-inspector --base 0x0C000000 --harts 4
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <ctype.h>
#include <ncurses.h>

#include "plic.h"

/* ------------------------------------------------------------------ */
/* IRQ name table (parsed from /proc/interrupts)                       */
/* ------------------------------------------------------------------ */

#define MAX_IRQS 256
#define NAME_LEN  64

struct irq_entry {
	int    id;
	char   name[NAME_LEN];
	long   counts[8];   /* per-CPU counts, up to 8 CPUs */
};

static struct irq_entry irq_table[MAX_IRQS];
static int              irq_table_size;

static void parse_proc_interrupts(void)
{
	FILE *f = fopen("/proc/interrupts", "r");
	char  line[512];
	int   ncpus = 0;

	if (!f)
		return;

	irq_table_size = 0;

	while (fgets(line, sizeof(line), f)) {
		char *p = line;

		/* Header line — count CPUs */
		if (strncmp(p, "           ", 11) == 0) {
			char *tok = strtok(line, " \t\n");
			ncpus = 0;
			while (tok) {
				if (strncmp(tok, "CPU", 3) == 0)
					ncpus++;
				tok = strtok(NULL, " \t\n");
			}
			continue;
		}

		/* IRQ line format: "  65:    1234    5678  SiFive PLIC  65  gpio-65" */
		int irq_id = atoi(p);
		if (irq_id <= 0)
			continue;
		if (irq_table_size >= MAX_IRQS)
			break;

		struct irq_entry *e = &irq_table[irq_table_size];
		e->id = irq_id;
		memset(e->counts, 0, sizeof(e->counts));
		e->name[0] = '\0';

		/* Skip IRQ number */
		while (*p && !isspace(*p)) p++;
		while (*p && *p == ':')   p++;

		/* Read per-CPU counts */
		int i;
		for (i = 0; i < ncpus && i < 8; i++) {
			while (*p && isspace(*p)) p++;
			e->counts[i] = strtol(p, &p, 10);
		}

		/* Skip controller name tokens (up to the last field which is the IRQ name) */
		/* Find last token on line */
		char *last_token = NULL;
		char *tok = strtok(p, "\n");
		if (tok) {
			/* Advance past interrupt controller name columns */
			char *prev = NULL;
			char tmp[256];
			strncpy(tmp, tok, sizeof(tmp) - 1);
			tok = strtok(tmp, ",");
			while (tok) {
				while (*tok == ' ') tok++;
				prev = tok;
				tok = strtok(NULL, ",");
			}
			if (prev)
				last_token = prev;
		}

		if (last_token)
			snprintf(e->name, NAME_LEN, "%s", last_token);
		else
			snprintf(e->name, NAME_LEN, "irq%d", irq_id);

		irq_table_size++;
	}

	fclose(f);
}

static const char *irq_name(int id)
{
	int i;
	for (i = 0; i < irq_table_size; i++)
		if (irq_table[i].id == id)
			return irq_table[i].name;
	return "";
}

/* ------------------------------------------------------------------ */
/* /dev/mem PLIC mapping                                               */
/* ------------------------------------------------------------------ */

static volatile void *plic_base;
static void          *plic_map_start;  /* actual mmap() base for munmap() */
static size_t         plic_map_size;
static int devmem_fd = -1;

static int plic_map(uint64_t base_phys)
{
	off_t   page_off  = base_phys & ~(off_t)(getpagesize() - 1);
	size_t  map_size  = PLIC_MMAP_SIZE + (size_t)(base_phys - page_off);

	devmem_fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (devmem_fd < 0) {
		fprintf(stderr, "open(/dev/mem): %s\n"
			"Hint: run as root; ensure CONFIG_STRICT_DEVMEM=n\n",
			strerror(errno));
		return -1;
	}

	void *p = mmap(NULL, map_size, PROT_READ | PROT_WRITE,
		       MAP_SHARED, devmem_fd, page_off);
	if (p == MAP_FAILED) {
		fprintf(stderr, "mmap failed: %s\n", strerror(errno));
		close(devmem_fd);
		return -1;
	}

	plic_map_start = p;
	plic_map_size  = map_size;
	plic_base = (volatile char *)p + (base_phys - page_off);
	return 0;
}

static void plic_unmap(void)
{
	if (plic_map_start)
		munmap(plic_map_start, plic_map_size);
	if (devmem_fd >= 0)
		close(devmem_fd);
}

/* ------------------------------------------------------------------ */
/* Display configuration                                               */
/* ------------------------------------------------------------------ */

struct inspector_config {
	uint64_t plic_phys;
	int      num_harts;
	int      num_sources;
	int      interval_ms;
	char     board_name[32];
};

/* ------------------------------------------------------------------ */
/* ncurses UI helpers                                                   */
/* ------------------------------------------------------------------ */

#define COLOR_PENDING  1
#define COLOR_ENABLED  2
#define COLOR_HEADER   3
#define COLOR_TITLE    4
#define COLOR_EDIT     5

static void init_colors(void)
{
	start_color();
	use_default_colors();
	init_pair(COLOR_PENDING, COLOR_RED,    -1);
	init_pair(COLOR_ENABLED, COLOR_GREEN,  -1);
	init_pair(COLOR_HEADER,  COLOR_CYAN,   -1);
	init_pair(COLOR_TITLE,   COLOR_YELLOW, -1);
	init_pair(COLOR_EDIT,    COLOR_BLACK,  COLOR_YELLOW);
}

static void draw_hline(int row, int col, int width)
{
	mvhline(row, col, ACS_HLINE, width);
}

/* ------------------------------------------------------------------ */
/* Main display loop                                                    */
/* ------------------------------------------------------------------ */

static volatile int running = 1;

static void handle_sigint(int sig)
{
	(void)sig;
	running = 0;
}

static void run_inspector(const struct inspector_config *cfg)
{
	int selected_src = 1;   /* currently highlighted IRQ source */
	int scroll_top   = 0;   /* first visible source row */

	initscr();
	cbreak();
	noecho();
	keypad(stdscr, TRUE);
	nodelay(stdscr, TRUE);
	curs_set(0);
	init_colors();

	while (running) {
		int rows, cols;
		getmaxyx(stdscr, rows, cols);

		/* How many IRQ rows fit on screen */
		int header_rows  = 4;
		int footer_rows  = 3;
		int visible_rows = rows - header_rows - footer_rows;
		if (visible_rows < 1)
			visible_rows = 1;

		/* Clamp selected source */
		if (selected_src < 1) selected_src = 1;
		if (selected_src >= cfg->num_sources) selected_src = cfg->num_sources - 1;

		/* Auto-scroll */
		if (selected_src - scroll_top >= visible_rows)
			scroll_top = selected_src - visible_rows + 1;
		if (selected_src < scroll_top)
			scroll_top = selected_src;

		erase();

		/* ---- Title bar ---- */
		attron(COLOR_PAIR(COLOR_TITLE) | A_BOLD);
		mvprintw(0, 0, " PLIC Inspector  [%s]  base=0x%08lX  harts=%d",
			 cfg->board_name, (unsigned long)cfg->plic_phys,
			 cfg->num_harts);
		attroff(COLOR_PAIR(COLOR_TITLE) | A_BOLD);

		/* ---- Column headers ---- */
		attron(COLOR_PAIR(COLOR_HEADER));
		int col_irq   = 1;
		int col_name  = 6;
		int col_prio  = 30;
		int col_pend  = 37;
		int col_en    = 44;   /* enable bits start here, 3 chars per hart */

		mvprintw(2, col_irq,  "IRQ");
		mvprintw(2, col_name, "%-23s", "Name");
		mvprintw(2, col_prio, "Prio");
		mvprintw(2, col_pend, "Pend");
		int h;
		for (h = 0; h < cfg->num_harts && h < 8; h++)
			mvprintw(2, col_en + h * 3, "H%d", h);
		attroff(COLOR_PAIR(COLOR_HEADER));

		draw_hline(3, 0, cols);

		/* ---- IRQ source rows ---- */
		int row;
		for (row = 0; row < visible_rows; row++) {
			int src = scroll_top + row;
			if (src < 1 || src >= cfg->num_sources)
				break;

			int screen_row = header_rows + row;
			bool is_selected = (src == selected_src);

			uint32_t prio    = plic_priority(plic_base, src);
			int      pending = plic_pending(plic_base, src);

			if (is_selected)
				attron(A_REVERSE);

			/* IRQ ID */
			mvprintw(screen_row, col_irq, "%3d", src);

			/* Name */
			const char *name = irq_name(src);
			mvprintw(screen_row, col_name, "%-23.23s", name);

			/* Priority */
			if (prio == 0)
				mvprintw(screen_row, col_prio, "  -");
			else
				mvprintw(screen_row, col_prio, "%3u", prio);

			/* Pending indicator */
			if (pending) {
				if (is_selected) attroff(A_REVERSE);
				attron(COLOR_PAIR(COLOR_PENDING) | A_BOLD);
				mvaddstr(screen_row, col_pend, "  ●");
				attroff(COLOR_PAIR(COLOR_PENDING) | A_BOLD);
				if (is_selected) attron(A_REVERSE);
			} else {
				mvaddstr(screen_row, col_pend, "  .");
			}

			/* Per-hart enable bits */
			for (h = 0; h < cfg->num_harts && h < 8; h++) {
				int ctx = plic_smode_ctx(h);
				int en  = plic_enabled(plic_base, ctx, src);

				if (en) {
					if (is_selected) attroff(A_REVERSE);
					attron(COLOR_PAIR(COLOR_ENABLED));
					mvprintw(screen_row, col_en + h * 3, " ✓");
					attroff(COLOR_PAIR(COLOR_ENABLED));
					if (is_selected) attron(A_REVERSE);
				} else {
					mvprintw(screen_row, col_en + h * 3, "  .");
				}
			}

			if (is_selected)
				attroff(A_REVERSE);
		}

		/* ---- Threshold row ---- */
		int thr_row = rows - footer_rows;
		draw_hline(thr_row, 0, cols);
		mvprintw(thr_row + 1, 1, "Threshold:");
		for (h = 0; h < cfg->num_harts && h < 8; h++) {
			int ctx = plic_smode_ctx(h);
			uint32_t thr = plic_threshold(plic_base, ctx);
			mvprintw(thr_row + 1, 12 + h * 7, "H%d=%-3u", h, thr);
		}

		/* ---- Key bindings bar ---- */
		attron(A_DIM);
		mvprintw(rows - 1, 0,
			 " [q]uit  [r]eset-stats  [↑↓]select  [+/-]priority  [t]threshold  [?]help");
		attroff(A_DIM);

		refresh();

		/* ---- Handle input ---- */
		int ch = getch();
		switch (ch) {
		case 'q': case 'Q':
			running = 0;
			break;

		case KEY_UP:   case 'k':
			selected_src--;
			break;

		case KEY_DOWN: case 'j':
			selected_src++;
			break;

		case KEY_PPAGE:
			selected_src -= visible_rows;
			break;

		case KEY_NPAGE:
			selected_src += visible_rows;
			break;

		case '+': case '=': {
			uint32_t p = plic_priority(plic_base, selected_src);
			if (p < 7)
				plic_set_priority((volatile void *)plic_base,
						  selected_src, p + 1);
			break;
		}

		case '-': {
			uint32_t p = plic_priority(plic_base, selected_src);
			if (p > 0)
				plic_set_priority((volatile void *)plic_base,
						  selected_src, p - 1);
			break;
		}

		case 't': {
			/* Prompt for hart and new threshold value */
			curs_set(1);
			echo();
			char input[16] = {0};
			attron(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
			mvprintw(rows - 1, 0,
				 " Hart [0-%d]: ", cfg->num_harts - 1);
			attroff(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
			clrtoeol();
			refresh();
			getnstr(input, 4);
			int hart = atoi(input);

			if (hart >= 0 && hart < cfg->num_harts) {
				attron(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
				mvprintw(rows - 1, 0,
					 " New threshold [0-7]: ");
				attroff(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
				clrtoeol();
				refresh();
				memset(input, 0, sizeof(input));
				getnstr(input, 4);
				int thr = atoi(input);
				if (thr >= 0 && thr <= 7) {
					int ctx = plic_smode_ctx(hart);
					plic_set_threshold(
						(volatile void *)plic_base,
						ctx, (uint32_t)thr);
				}
			}
			noecho();
			curs_set(0);
			break;
		}

		case 'r':
			/* Trigger a stats refresh by re-parsing /proc/interrupts */
			parse_proc_interrupts();
			break;

		case '?': {
			clear();
			mvprintw(2, 2, "PLIC Inspector — Key Bindings");
			mvprintw(4, 4, "q / Q        Quit");
			mvprintw(5, 4, "↑ / k        Select previous IRQ source");
			mvprintw(6, 4, "↓ / j        Select next IRQ source");
			mvprintw(7, 4, "PgUp/PgDn    Scroll by page");
			mvprintw(8, 4, "+  /  =      Increase selected source priority");
			mvprintw(9, 4, "-            Decrease selected source priority");
			mvprintw(10, 4, "t            Edit hart threshold (interactive)");
			mvprintw(11, 4, "r            Refresh IRQ names from /proc/interrupts");
			mvprintw(12, 4, "?            This help screen");
			mvprintw(15, 4, "Priority 0 = source disabled. Max priority = 7.");
			mvprintw(16, 4, "Threshold N = IRQs with priority <= N are masked.");
			mvprintw(18, 2, "Press any key to return...");
			nodelay(stdscr, FALSE);
			getch();
			nodelay(stdscr, TRUE);
			break;
		}

		case ERR:
			/* No input — sleep for interval */
			{
				struct timespec ts = {
					.tv_sec  = 0,
					.tv_nsec = cfg->interval_ms * 1000000L,
				};
				nanosleep(&ts, NULL);
			}
			break;

		default:
			break;
		}
	}

	endwin();
}

/* ------------------------------------------------------------------ */
/* Entry point                                                          */
/* ------------------------------------------------------------------ */

static void usage(const char *argv0)
{
	fprintf(stderr,
		"Usage: %s [options]\n"
		"\n"
		"Options:\n"
		"  --board <name>     Preset: milkvmars, qemu, orangepirv2\n"
		"  --base <hex>       PLIC physical base address\n"
		"  --harts <n>        Number of Linux harts (default: 4)\n"
		"  --max-irq <n>      Highest IRQ source to display (default: 64)\n"
		"  --interval <ms>    Refresh interval in ms (default: 100)\n"
		"  --list-boards      Show known board presets and exit\n"
		"\n"
		"Examples:\n"
		"  sudo %s --board milkvmars\n"
		"  sudo %s --base 0x0C000000 --harts 4 --max-irq 127\n",
		argv0, argv0, argv0);
}

int main(int argc, char *argv[])
{
	struct inspector_config cfg = {
		.plic_phys   = 0,
		.num_harts   = 4,
		.num_sources = 64,
		.interval_ms = 100,
	};
	strncpy(cfg.board_name, "unknown", sizeof(cfg.board_name) - 1);

	/* Parse arguments */
	int i;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--board") == 0 && i + 1 < argc) {
			i++;
			const struct plic_board *b = plic_boards;
			while (b->name) {
				if (strcmp(argv[i], b->name) == 0) {
					cfg.plic_phys   = b->base;
					cfg.num_harts   = b->num_harts;
					cfg.num_sources = b->num_sources;
					strncpy(cfg.board_name, b->name,
						sizeof(cfg.board_name) - 1);
					break;
				}
				b++;
			}
			if (!b->name) {
				fprintf(stderr, "Unknown board: %s\n", argv[i]);
				return 1;
			}

		} else if (strcmp(argv[i], "--base") == 0 && i + 1 < argc) {
			cfg.plic_phys = strtoull(argv[++i], NULL, 16);
			strncpy(cfg.board_name, "custom", sizeof(cfg.board_name) - 1);

		} else if (strcmp(argv[i], "--harts") == 0 && i + 1 < argc) {
			cfg.num_harts = atoi(argv[++i]);

		} else if (strcmp(argv[i], "--max-irq") == 0 && i + 1 < argc) {
			cfg.num_sources = atoi(argv[++i]) + 1;

		} else if (strcmp(argv[i], "--interval") == 0 && i + 1 < argc) {
			cfg.interval_ms = atoi(argv[++i]);

		} else if (strcmp(argv[i], "--list-boards") == 0) {
			printf("Known board presets:\n");
			const struct plic_board *b = plic_boards;
			while (b->name) {
				printf("  %-14s  base=0x%08lX  harts=%d  sources=%d\n",
				       b->name, (unsigned long)b->base,
				       b->num_harts, b->num_sources);
				b++;
			}
			return 0;

		} else {
			fprintf(stderr, "Unknown option: %s\n", argv[i]);
			usage(argv[0]);
			return 1;
		}
	}

	if (cfg.plic_phys == 0) {
		/* Auto-detect from /proc/iomem */
		FILE *f = fopen("/proc/iomem", "r");
		char  line[256];
		if (f) {
			while (fgets(line, sizeof(line), f)) {
				if (strstr(line, "plic") || strstr(line, "PLIC")) {
					uint64_t start, end;
					if (sscanf(line, " %lx-%lx", &start, &end) == 2) {
						cfg.plic_phys = start;
						fprintf(stderr,
							"Auto-detected PLIC at 0x%lX\n",
							(unsigned long)cfg.plic_phys);
						break;
					}
				}
			}
			fclose(f);
		}
	}

	if (cfg.plic_phys == 0) {
		fprintf(stderr,
			"Error: PLIC base address not specified and auto-detection failed.\n"
			"Use --board <name> or --base <hex>.\n");
		usage(argv[0]);
		return 1;
	}

	if (cfg.num_sources > PLIC_MAX_SOURCES)
		cfg.num_sources = PLIC_MAX_SOURCES;
	if (cfg.num_harts   > PLIC_MAX_CONTEXTS / 2)
		cfg.num_harts   = PLIC_MAX_CONTEXTS / 2;

	/* Map PLIC */
	if (plic_map(cfg.plic_phys) < 0)
		return 1;

	/* Load IRQ names */
	parse_proc_interrupts();

	/* Set up SIGINT handler for clean ncurses exit */
	signal(SIGINT,  handle_sigint);
	signal(SIGTERM, handle_sigint);

	run_inspector(&cfg);

	plic_unmap();
	return 0;
}
