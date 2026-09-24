/* Minimal display/input recorder for the real inspector loop. */
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#define stdscr 0
#define TRUE 1
#define FALSE 0
#define COLOR_RED 1
#define COLOR_GREEN 2
#define COLOR_CYAN 3
#define COLOR_YELLOW 4
#define COLOR_BLACK 5
#define A_BOLD 0
#define A_REVERSE 0
#define A_DIM 0
#define ACS_HLINE 0
#define COLOR_PAIR(x) 0
#define KEY_UP 256
#define KEY_DOWN 257
#define KEY_PPAGE 258
#define KEY_NPAGE 259
#define ERR -1
#define getmaxyx(w,r,c) do { (r)=24; (c)=120; } while (0)
#define initscr() ((void)0)
#define cbreak() ((void)0)
#define noecho() ((void)0)
#define echo() ((void)0)
#define keypad(...) ((void)0)
#define nodelay(...) ((void)0)
#define curs_set(...) ((void)0)
#define start_color() ((void)0)
#define use_default_colors() ((void)0)
#define init_pair(...) ((void)0)
#define attron(...) ((void)0)
#define attroff(...) ((void)0)
#define mvhline(...) ((void)0)
#define clrtoeol() ((void)0)
#define refresh() ((void)0)
#define endwin() ((void)0)
#define erase() ((void)0)
#define clear() ((void)0)
static char screen[24][120];
static int keys, prompts;
static void mvprintw(int r, int c, const char *fmt, ...) {
    if (r < 0 || r >= 24 || c < 0 || c >= 120) return;
    va_list args; va_start(args, fmt);
    vsnprintf(screen[r]+c, 120-c, fmt, args); va_end(args);
}
#define mvaddstr(r,c,s) mvprintw(r,c,"%s",s)
static int getch(void) { return keys++ == 0 ? 't' : 'q'; }
static int getnstr(char *s, int n) { snprintf(s, n+1, "%s", prompts++ ? "7" : "0"); return 0; }
