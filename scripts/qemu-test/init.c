/* SPDX-License-Identifier: MIT
 * Guest smoke checks plus synthetic-handler regressions. No GPIO/IRQ requested.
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

#define DEBUGFS_BASE "/sys/kernel/debug/plic_latency"
#define REQUIRE(test) do { if (!(test)) { printf("[FAIL] %s: %s\n", #test, strerror(errno)); goto poweroff; } } while (0)
static int load(const char *path, const char *params)
{
    int fd=open(path,O_RDONLY), ret, error;
    if (fd<0) return -1;
    ret=syscall(SYS_finit_module,fd,params,0);
    error=errno; close(fd); errno=error;
    return ret;
}
static int writefile(const char *path, const char *text)
{
    int fd=open(path,O_WRONLY);
    if(fd<0) return -1;
    ssize_t count=write(fd,text,strlen(text));
    close(fd);
    return count==(ssize_t)strlen(text) ? 0 : -1;
}
static int contains(const char *path, const char *needle)
{
    char buf[4096];
    int fd=open(path,O_RDONLY);
    if(fd<0) return 0;
    ssize_t count=read(fd,buf,sizeof(buf)-1);
    close(fd);
    if(count<0) return 0;
    buf[count]=0; puts(buf);
    return strstr(buf,needle)!=NULL;
}
int main(void)
{
    mkdir("/proc",0755); mkdir("/sys",0755); mkdir("/dev",0755);
    REQUIRE(mount("proc","/proc","proc",0,NULL)==0);
    REQUIRE(mount("sysfs","/sys","sysfs",0,NULL)==0);
    REQUIRE(mount("devtmpfs","/dev","devtmpfs",0,NULL)==0);
    REQUIRE(mount("debugfs","/sys/kernel/debug","debugfs",0,NULL)==0);
    REQUIRE(load("/lib/modules/plic_latency.ko","irq_num=0 num_samples=0")==-1 && errno==EINVAL);
    REQUIRE(load("/lib/modules/plic_latency.ko","irq_num=0 num_samples=3 warmup_samples=1")==0);
    REQUIRE(contains(DEBUGFS_BASE "/stats","samples  : 0"));
    REQUIRE(writefile(DEBUGFS_BASE "/cpu_freq_hz","2000000000")==0);
    REQUIRE(writefile(DEBUGFS_BASE "/trigger","1")==0);
    /* Smoke mode registers no IRQ: a trigger alone must not invent a sample. */
    REQUIRE(contains(DEBUGFS_BASE "/stats","samples  : 0"));
    REQUIRE(writefile(DEBUGFS_BASE "/reset","1")==0);
    REQUIRE(contains(DEBUGFS_BASE "/stats","p99      : 0 ns"));
    REQUIRE(contains(DEBUGFS_BASE "/histogram","# ns_floor"));
    REQUIRE(syscall(SYS_delete_module,"plic_latency",0)==0);
    REQUIRE(load("/lib/modules/latency_regression.ko","")==0);
    REQUIRE(syscall(SYS_delete_module,"latency_regression",0)==0);
    puts("IRQ-LAB GUEST PASS: smoke/debugfs/unload and synthetic handler checks");
poweroff:
    fflush(stdout);
    reboot(RB_POWER_OFF);
    return 0;
}
