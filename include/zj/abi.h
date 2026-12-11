/* The contract between the kernel and user programs: syscall numbers and the
 * structures that cross the boundary. Included by both sides, C and C++. */
#ifndef ZJ_ABI_H
#define ZJ_ABI_H
#include <stdint.h>

/* Number in a7, arguments in a0..a5, result in a0 (negative means -errno). */
enum zj_syscall {
    SYS_exit = 1, SYS_fork, SYS_exec, SYS_wait, SYS_getpid, SYS_yield, SYS_sleep,
    SYS_sbrk, SYS_write, SYS_read, SYS_open, SYS_close, SYS_unlink, SYS_mkdir,
    SYS_readdir, SYS_time, SYS_thread, SYS_affinity, SYS_mmap, SYS_munmap,
    SYS_pin, SYS_hartstat, SYS_trace_read, SYS_settickets, SYS_kill,
    SYS_poweroff, SYS_olog_append, SYS_olog_commit, SYS_olog_read,
    SYS_olog_info, SYS_sysinfo, SYS_ps, SYS_pmu, SYS_sync, SYS_NR
};

#define ZJ_EPERM   1
#define ZJ_ENOENT  2
#define ZJ_EIO     5
#define ZJ_EBADF   9
#define ZJ_ECHILD  10
#define ZJ_ENOMEM  12
#define ZJ_EFAULT  14
#define ZJ_EBUSY   16
#define ZJ_EEXIST  17
#define ZJ_ENOTDIR 20
#define ZJ_EISDIR  21
#define ZJ_EINVAL  22
#define ZJ_EMFILE  24
#define ZJ_ENOSPC  28
#define ZJ_ENOSYS  38

/* open() flags */
#define ZJ_O_READ   1
#define ZJ_O_WRITE  2
#define ZJ_O_CREATE 4
#define ZJ_O_TRUNC  8

/* mmap() flags. Anonymous memory only. */
#define ZJ_MAP_HUGE     1   /* back with 2 MiB pages */
#define ZJ_MAP_POPULATE 2   /* fault everything in now */
#define ZJ_MAP_SHARED   4   /* stays shared across fork instead of copy-on-write */

/* How a process ended, as seen by wait(). */
#define ZJ_STATUS_KILLED 0x100  /* set when the kernel killed it; low byte is scause */

struct zj_procstat {            /* times are in time-CSR units */
    uint64_t created, first_run, finished, utime, stime, switches;
    int32_t pid, status;
};

struct zj_hartstat {
    uint64_t traps;             /* every entry into the kernel from this hart */
    uint64_t timer, ipi, external, ecalls, faults, other;
    uint64_t ticks, switches;
    uint64_t shootdowns;        /* remote fences aimed here: they trap into M-mode,
                                   so the S-mode tracer alone would never see them */
    uint64_t idle_time;
    uint32_t hartid, online, isolated, tick_on;
};

/* One entry in a hart's trap tracer. */
struct zj_trace {
    uint64_t cycle;             /* rdcycle at kernel entry */
    uint64_t epc;
    uint32_t duration;          /* cycles in the handler, time switched out excluded */
    uint16_t cause;             /* scause code; bit 15 set for interrupts */
    uint16_t pid;
};
#define ZJ_TRACE_INTR 0x8000

struct zj_sysinfo {
    uint64_t timebase, ram_bytes, free_bytes, hz, vm_faults;
    uint32_t ncpu, isolated_mask, online_mask, tick_mode;  /* 0 periodic 1 idle 2 full */
    char sched[16];
};

struct zj_dirent { uint32_t ino; uint32_t type; uint64_t size; char name[32]; };

struct zj_psinfo {
    int32_t pid, ppid, state, cpu;
    uint64_t utime, stime, switches;
    char name[16];
};

/* Order-log record types that user programs write. */
#define ZJ_REC_ORDERS 1
#define ZJ_REC_EVENTS 2
#define ZJ_REC_DIGEST 3
#define ZJ_REC_MAX    32768     /* largest payload */

struct zj_olog_rec { uint64_t seq; uint32_t len, type; };
struct zj_olog_info { uint64_t last_seq, committed_bytes, capacity_bytes, recovered_seq, discarded; };

/* Events the pmu syscall understands. */
enum zj_pmu_event { ZJ_PMU_DTLB_LOAD_MISS = 0, ZJ_PMU_DTLB_STORE_MISS, ZJ_PMU_ITLB_MISS, ZJ_PMU_CACHE_MISS, ZJ_PMU_BRANCH_MISS, ZJ_PMU_NR };

#endif
