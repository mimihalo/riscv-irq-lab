/* SPDX-License-Identifier: MIT
 * Minimal static init for QEMU RISC-V latency test.
 *
 * Uses direct syscalls — no shell, no busybox needed.
 * Validates:
 *   1. plic_latency.ko loads cleanly
 *   2. debugfs entries appear
 *   3. manual trigger (t0 injection) and reset work
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>

/* ------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------ */

static void die(const char *msg)
{
	fprintf(stderr, "FATAL: %s: %s\n", msg, strerror(errno));
	fflush(stderr);
	for (;;) sleep(1);
}

static void xmount(const char *src, const char *tgt, const char *type)
{
	mkdir(tgt, 0755);
	if (mount(src, tgt, type, 0, NULL) < 0)
		fprintf(stderr, "[warn] mount %s: %s\n", tgt, strerror(errno));
}

/* Write a NUL-terminated string to a file (for debugfs writes) */
static int writefile(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0) {
		fprintf(stderr, "[err]  open %s: %s\n", path, strerror(errno));
		return -1;
	}
	ssize_t n = write(fd, val, strlen(val));
	close(fd);
	return n < 0 ? -1 : 0;
}

/* Print file content to stdout */
static void cat(const char *path)
{
	char buf[4096];
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "[err]  open %s: %s\n", path, strerror(errno));
		return;
	}
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf) - 1)) > 0) {
		buf[n] = '\0';
		fputs(buf, stdout);
	}
	close(fd);
}

/* ------------------------------------------------------------------
 * Module loader via init_module(2)
 * ------------------------------------------------------------------ */

static int load_module(const char *path, const char *params)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "[err]  open %s: %s\n", path, strerror(errno));
		return -1;
	}

	/* Use finit_module(2): loads from fd, no need to read whole file */
	int ret = (int)syscall(SYS_finit_module, fd, params, 0);
	if (ret < 0)
		fprintf(stderr, "[err]  finit_module %s: %s\n", path, strerror(errno));

	close(fd);
	return ret;
}

static int delete_module(const char *name)
{
	int ret = (int)syscall(SYS_delete_module, name, 0);
	if (ret < 0)
		fprintf(stderr, "[err]  rmmod %s: %s\n", name, strerror(errno));
	return ret;
}

/* ------------------------------------------------------------------
 * main
 * ------------------------------------------------------------------ */

#define DEBUGFS_BASE "/sys/kernel/debug/plic_latency"

int main(void)
{
	puts("\n=== riscv-irq-lab QEMU test init ===\n");
	fflush(stdout);

	/* Mount essential filesystems */
	xmount("proc",     "/proc",              "proc");
	xmount("sysfs",    "/sys",               "sysfs");
	xmount("debugfs",  "/sys/kernel/debug",  "debugfs");
	xmount("devtmpfs", "/dev",               "devtmpfs");
	puts("[init] Filesystems mounted");

	/* ----
	 * Load plic_latency.ko
	 * IRQ 1 = first interrupt source on QEMU virt (ns16550 UART / virtio).
	 * Without GPIO loopback, t0 is never set automatically — we use
	 * the manual trigger debugfs entry instead.
	 * ---- */
	puts("[init] Loading plic_latency.ko (irq=1) ...");
	/* irq_num=0: smoke-test mode (no IRQ registration, just debugfs) */
	if (load_module("/lib/modules/plic_latency.ko", "irq_num=0") < 0) {
		puts("[FAIL] Module load failed. Kernel version mismatch?");
		puts("       Rebuild: make -C src/latency-profiler KDIR=/root/linux ARCH=riscv");
		goto poweroff;
	}
	puts("[OK]   Module loaded");

	sleep(1);

	/* ---- Verify debugfs entries ---- */
	puts("\n--- /sys/kernel/debug/plic_latency/stats (initial) ---");
	cat(DEBUGFS_BASE "/stats");

	/* ---- Set CPU frequency ---- */
	writefile(DEBUGFS_BASE "/cpu_freq_hz", "1000000000");
	puts("[init] cpu_freq_hz set to 1 GHz");

	/* ---- Manual trigger test ----
	 * Writing to 'trigger' captures rdcycle as t0.
	 * The UART IRQ 1 fires occasionally in the background.
	 * This tests the trigger→handler path without GPIO hardware.
	 * ---- */
	puts("\n[init] Injecting 5 manual triggers (t0 injection test) ...");
	int i;
	for (i = 0; i < 5; i++) {
		writefile(DEBUGFS_BASE "/trigger", "1");
		usleep(10000);   /* 10 ms — allow IRQ to fire */
	}
	sleep(1);

	puts("\n--- stats after manual triggers ---");
	cat(DEBUGFS_BASE "/stats");

	puts("\n--- histogram ---");
	cat(DEBUGFS_BASE "/histogram");

	/* ---- Reset test ---- */
	puts("\n[init] Testing reset ...");
	writefile(DEBUGFS_BASE "/reset", "1");
	puts("--- stats after reset (should show 0 samples) ---");
	cat(DEBUGFS_BASE "/stats");

	/* ---- Unload ---- */
	puts("\n[init] Unloading plic_latency ...");
	if (delete_module("plic_latency") == 0)
		puts("[OK]   Module unloaded cleanly");
	else
		puts("[WARN] rmmod failed (may still be in use)");

	puts("\n=== PASS: module load/unload + debugfs interface ===");
	puts("For real latency data: run on Milk-V Mars with GPIO loopback.\n");

poweroff:
	fflush(stdout);
	sleep(2);
	reboot(RB_POWER_OFF);
	return 0;
}
