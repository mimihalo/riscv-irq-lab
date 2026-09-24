/* SPDX-License-Identifier: MIT */
#define _XOPEN_SOURCE  600
#define _BSD_SOURCE         /* getpagesize on glibc < 2.20 */
#define _DEFAULT_SOURCE     /* getpagesize on glibc >= 2.20 */
/*
 * plic_inspector.c — Real-time ncurses TUI for PLIC register state
 *
 * Displays per-source priority, pending status, per-context enable bits,
 * and per-context threshold. Allows interactive priority and threshold edits.
 *
 * Requires root (CAP_SYS_RAWIO) for /dev/mem access.
 * Access remains subject to the kernel devmem policy.
 *
 * Build:  make
 * Usage:  sudo ./plic-inspector --board milkvmars
 *         sudo ./plic-inspector --base 0x0C000000 --contexts 2,4,6,8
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
#include "config.h"

/* Linux IRQ names cannot be keyed by PLIC source number. Only hardware
 * source IDs are shown until a controller-specific IRQ-domain map is supplied.
 */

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
	int scroll_top   = 1;   /* first visible source row */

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
		if (selected_src > cfg->num_sources) selected_src = cfg->num_sources;

		/* Auto-scroll */
		if (selected_src - scroll_top >= visible_rows)
			scroll_top = selected_src - visible_rows + 1;
		if (selected_src < scroll_top)
			scroll_top = selected_src;

		erase();

		/* ---- Title bar ---- */
		attron(COLOR_PAIR(COLOR_TITLE) | A_BOLD);
		mvprintw(0, 0, " PLIC Inspector  [%s]  base=0x%08lX  contexts=%d",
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

		mvprintw(2, col_irq,  "Src");
		mvprintw(2, col_name, "%-23s", "Hardware source");
		mvprintw(2, col_prio, "Prio");
		mvprintw(2, col_pend, "Pend");
		int h;
		for (h = 0; h < cfg->num_harts && h < 8; h++)
			mvprintw(2, col_en + h * 3, "C%d", cfg->contexts[h]);
		attroff(COLOR_PAIR(COLOR_HEADER));

		draw_hline(3, 0, cols);

		/* ---- IRQ source rows ---- */
		int row;
		for (row = 0; row < visible_rows; row++) {
			int src = scroll_top + row;
			if (src < 1 || src > cfg->num_sources)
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
			const char *name = "(Linux IRQ unmapped)";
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
				int ctx = cfg->contexts[h];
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
			int ctx = cfg->contexts[h];
			uint32_t thr = plic_threshold(plic_base, ctx);
			mvprintw(thr_row + 1, 12 + h * 7, "C%d=%-3u", ctx, thr);
		}

		/* ---- Key bindings bar ---- */
		attron(A_DIM);
		mvprintw(rows - 1, 0,
			 " [q]uit  [↑↓]select  [+/-]priority  [t]threshold  [?]help");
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
				 " Column index [0-%d]: ", cfg->num_harts - 1);
			attroff(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
			clrtoeol();
			refresh();
			nodelay(stdscr, FALSE);
			getnstr(input, 4);
			int hart = parse_number(input, 0, cfg->num_harts - 1);

			if (hart >= 0 && hart < cfg->num_harts) {
				attron(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
				mvprintw(rows - 1, 0,
					 " New threshold [0-7]: ");
				attroff(COLOR_PAIR(COLOR_EDIT) | A_BOLD);
				clrtoeol();
				refresh();
				memset(input, 0, sizeof(input));
				getnstr(input, 4);
				int thr = parse_number(input, 0, 7);
				if (thr >= 0 && thr <= 7) {
					int ctx = cfg->contexts[hart];
					plic_set_threshold(
						(volatile void *)plic_base,
						ctx, (uint32_t)thr);
				}
			}
			noecho();
			curs_set(0);
			nodelay(stdscr, TRUE);
			break;
		}

		case '?': {
			clear();
			mvprintw(2, 2, "PLIC Inspector — Key Bindings");
			mvprintw(4, 4, "q / Q        Quit");
			mvprintw(5, 4, "↑ / k        Select previous IRQ source");
			mvprintw(6, 4, "↓ / j        Select next IRQ source");
			mvprintw(7, 4, "PgUp/PgDn    Scroll by page");
			mvprintw(8, 4, "+  /  =      Increase selected source priority");
			mvprintw(9, 4, "-            Decrease selected source priority");
			mvprintw(10, 4, "t            Edit context threshold by column");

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
					.tv_sec  = cfg->interval_ms / 1000,
					.tv_nsec = (cfg->interval_ms % 1000) * 1000000L,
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

int main(int argc, char *argv[])
{
	struct inspector_config cfg;
	int ret = parse_config(argc, argv, &cfg);
	if (ret != 0)
		return ret < 0 ? 1 : 0;
	print_config(&cfg);
	if (cfg.show_config)
		return 0;
	if (plic_map(cfg.plic_phys) < 0)
		return 1;
	signal(SIGINT, handle_sigint);
	signal(SIGTERM, handle_sigint);
	run_inspector(&cfg);
	plic_unmap();
	return 0;
}
