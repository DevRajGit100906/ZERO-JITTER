/* Everything the kernel's files share. Grouped by the file that implements it. */
#ifndef KERNEL_H
#define KERNEL_H
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "layout.h"
#include "riscv.h"
#include "zj/abi.h"

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int32_t i32; typedef int64_t i64;
typedef u64 pte_t;

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ALIGN_UP(x, a)   (((u64)(x) + ((u64)(a) - 1)) & ~((u64)(a) - 1))
#define ALIGN_DOWN(x, a) ((u64)(x) & ~((u64)(a) - 1))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define READ_ONCE(x)     (*(volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#define NORETURN __attribute__((noreturn))
#define PRINTF(a, b) __attribute__((format(printf, a, b)))
#define INF_TIME (~0UL)

static inline void *pa2va(u64 pa) { return (void *)(pa + DIRECT_BASE); }
static inline u64 va2pa(const void *va) { return (u64)va - DIRECT_BASE; }   /* direct map only */

/* Intrusive doubly linked list with a sentinel head. */
struct list { struct list *next, *prev; };
static inline void list_init(struct list *l) { l->next = l->prev = l; }
static inline bool list_empty(const struct list *l) { return l->next == l; }
static inline void list_add(struct list *at, struct list *n) { n->next = at->next; n->prev = at; at->next->prev = n; at->next = n; }
static inline void list_add_tail(struct list *h, struct list *n) { list_add(h->prev, n); }
static inline void list_del(struct list *n) { n->prev->next = n->next; n->next->prev = n->prev; n->next = n->prev = n; }

struct proc; struct cpu; struct mm;

/* ---------- string.c, printf.c ---------- */
void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
int   memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int   strcmp(const char *, const char *);
int   strncmp(const char *, const char *, size_t);
char *strlcpy(char *, const char *, size_t);
u64   strtou(const char *, const char **end);
void  crc32c_init(void);
u32   crc32c(u32 crc, const void *buf, size_t n);
void  isort(u64 *a, size_t n);                  /* shell sort, for percentile tables */

void  kprintf(const char *fmt, ...) PRINTF(1, 2);
int   ksnprintf(char *, size_t, const char *, ...) PRINTF(3, 4);
void  kputs_n(const char *, size_t);
void  panic(const char *fmt, ...) PRINTF(1, 2) NORETURN;
void  backtrace(u64 fp);
void  halt_if_panicked(void);
#define ASSERT(x) do { if (!(x)) panic("assertion failed: %s (%s:%d)", #x, __FILE__, __LINE__); } while (0)

/* ---------- sbi.c ---------- */
struct sbiret { long error, value; };
struct sbiret sbi_call(u64 ext, u64 fid, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5);
bool sbi_probe(u64 ext);
void sbi_putchar(char c);
void sbi_set_timer(u64 when);
void sbi_send_ipi(u32 hartid);
void sbi_remote_sfence(u64 hartmask, u64 va, u64 size);
long sbi_hart_start(u32 hartid, u64 pa, u64 opaque);
void sbi_shutdown(bool failure) NORETURN;
#define SBI_EXT_BASE 0x10
#define SBI_EXT_TIME 0x54494D45
#define SBI_EXT_IPI  0x735049
#define SBI_EXT_RFNC 0x52464E43
#define SBI_EXT_HSM  0x48534D
#define SBI_EXT_SRST 0x53525354
#define SBI_EXT_DBCN 0x4442434E
#define SBI_EXT_PMU  0x504D55

/* ---------- fdt.c: what the device tree says this machine is ---------- */
#define MAX_VIRTIO 16
#define MAX_RESV   16
struct machine {
    u64 ram_base, ram_size;
    u64 dtb_pa, dtb_size;
    u64 kernel_pa;
    u32 timebase;
    int ncpu;
    struct { u32 hartid, intc_phandle; bool sstc; } cpu[NCPU];
    struct { u64 base; u32 irq, shift, width; } uart;
    struct { u64 base; u32 ndev; int ctx[NCPU]; } plic;    /* S-mode context per cpu */
    struct { u64 base; u32 irq; } virtio[MAX_VIRTIO];
    int nvirtio;
    struct { u64 base, size; } resv[MAX_RESV];
    int nresv;
    char model[64];
    char bootargs[256];
};
extern struct machine machine;
void fdt_parse(u64 dtb_pa);
bool bootarg(const char *key, char *out, size_t n);        /* key=value */
u64  bootarg_u64(const char *key, u64 dflt);
u32  bootarg_cpulist(const char *key);                     /* "1-3" or "1,3" to a mask */
static inline u64 ms_to_time(u64 ms) { return ms * machine.timebase / 1000; }
static inline u64 us_to_time(u64 us) { return us * machine.timebase / 1000000; }
static inline u64 time_to_us(u64 t)  { return t * 1000000 / machine.timebase; }

/* ---------- uart.c, plic.c ---------- */
void uart_init(void);
void uart_enable_rx(void);
void uart_putc(char c);
void uart_intr(void);
int  console_read(u64 ubuf, u64 n);
void plic_init(void);
void plic_init_hart(void);
void plic_enable(u32 irq);
void plic_intr(void);

/* ---------- lock.c ---------- */
struct spinlock {
    u32 locked;
    u16 class;                  /* index into the lock-order graph */
    struct cpu *owner;
    const char *name;
};
void spin_init(struct spinlock *, const char *name);
void spin_lock(struct spinlock *);
void spin_unlock(struct spinlock *);
bool spin_held(struct spinlock *);
void push_off(void);            /* nestable interrupt disable */
void pop_off(void);
int  lockdep_expect_violation(void (*fn)(void));           /* for the self-test */

/* ---------- sync.c: blocking primitives, all on wait queues ---------- */
struct waitq { struct spinlock lock; struct list head; };
void wq_init(struct waitq *, const char *name);
void wq_sleep(struct waitq *, struct spinlock *lk);        /* releases lk while asleep */
int  wq_wake(struct waitq *, int n);                       /* returns how many woke */
#define WAKE_ALL 0x7fffffff
struct sleeplock { struct spinlock lk; struct waitq wq; bool locked; struct proc *owner; };
void sleep_init(struct sleeplock *, const char *name);
void sleep_lock(struct sleeplock *);
void sleep_unlock(struct sleeplock *);
struct condvar { struct waitq wq; };
void cond_init(struct condvar *, const char *name);
void cond_wait(struct condvar *, struct spinlock *);
void cond_signal(struct condvar *);
void cond_broadcast(struct condvar *);
struct semaphore { struct spinlock lk; struct waitq wq; i64 count; };
void sem_init(struct semaphore *, const char *name, i64 count);
void sem_wait(struct semaphore *);
void sem_post(struct semaphore *);

/* ---------- buddy.c, kalloc.c ---------- */
#define MAX_ORDER 9             /* 2^9 pages is 2 MiB, one superpage */
enum { PG_RESERVED = 0, PG_FREE, PG_USED, PG_SLAB, PG_LARGE };
struct page {
    struct list link;           /* free list, or a slab's place on its partial list */
    void *freelist;             /* slab: first free object */
    u32 ref;
    u16 inuse;                  /* slab: live objects */
    u8  order, state;
};
extern struct page *pages;
struct page *pa2page(u64 pa);
void  buddy_init(void);
void *page_alloc(int order);    /* direct-map address or NULL; contents undefined */
void *page_zalloc(int order);
void  page_free(void *va, int order);
void  page_get(u64 pa);
void  page_put(u64 pa, int order);                         /* frees at the last reference */
u64   pages_free(void);
u64   pages_total(void);
void  buddy_stats(u64 nfree[MAX_ORDER + 1]);
void  kmalloc_init(void);
void *kmalloc(size_t);
void *kzalloc(size_t);
void  kfree(void *);
void  kmalloc_stats(u64 *live_bytes, u64 *slab_bytes);

/* ---------- vm.c ---------- */
#define NVMA 24
#define VMA_HUGE   1
#define VMA_SHARED 2
#define VMA_PINNED 4
struct vma { u64 start, end; u32 perm, flags; };           /* perm is PTE_R|W|X */
struct mm {
    struct spinlock lock;
    u32 ref;
    pte_t *root;
    struct vma vma[NVMA];
    int nvma;
    u64 brk_start, brk, mmap_next;
    u32 active;                 /* cpus whose satp points here: shootdown targets */
    bool pinned;                /* unmapping refused: nothing may shoot this mm down */
    u64 faults;
};
extern u64 kernel_satp, kernel_pa_offset;
void   kvm_init(void);
pte_t *vm_walk(pte_t *root, u64 va, int *level, bool alloc);
int    vm_map(pte_t *root, u64 va, u64 pa, int level, u64 perm);
int    vm_map_range(pte_t *root, u64 va, u64 pa, u64 len, u64 perm, int maxlevel);
pte_t  vm_unmap(pte_t *root, u64 va, int *level);
pte_t *kernel_root(void);
int    kvm_count_wx(void);                                 /* pages both W and X: must be 0 */
struct mm *mm_create(void);
struct mm *mm_fork(struct mm *);
void   mm_get(struct mm *);
void   mm_put(struct mm *);
int    mm_add_vma(struct mm *, u64 start, u64 end, u32 perm, u32 flags);
int    mm_unmap(struct mm *, u64 start, u64 len);
int    mm_populate(struct mm *, u64 start, u64 end);
int    mm_pin(struct mm *, u64 start, u64 len);            /* start 0: the whole space */
i64    mm_sbrk(struct mm *, i64 delta);
void   mm_activate(struct mm *);
void   mm_deactivate(struct mm *);
int    vm_fault(struct mm *, u64 va, u64 cause);           /* 0 if the access can retry */
void   tlb_shootdown(struct mm *, u64 va, u64 len);
int    copyin(void *dst, u64 uva, u64 n);
int    copyout(u64 uva, const void *src, u64 n);
int    copyinstr(char *dst, u64 uva, u64 max);
int    __ucopy(void *, const void *, u64);
extern u64 vm_faults_total;

/* ---------- swap.c: the page-replacement experiment ---------- */
enum pager_policy { PAGER_FIFO, PAGER_CLOCK, PAGER_SECOND, PAGER_NR };
int  pager_fault(u64 va, u64 cause);
void pager_bench(void);
u64  pager_run(enum pager_policy, const u16 *refs, u32 nrefs, u32 npages, u32 nframes, u64 *lat, u64 *evicted_hash);

/* ---------- trap.c, trace.c ---------- */
struct trapframe { u64 x[32], sepc, sstatus, scause, stval; };  /* x[0] parks tp */
void trap_init(void);
void trap_entry(void);
void trap_exit(void);
void enter_user(struct trapframe *) NORETURN;
u64  trap_probe(void (*fn)(void), u64 *stval);             /* run fn, report its exception */
#define TRACE_LEN 65536
void trace_init(void);
void trace_record(u64 cycle, u64 epc, u64 duration, u64 scause, int pid);
void trace_dump(int cpu);
int  trace_copy(int cpu, u64 ubuf, u64 max);
void hartstat_get(int cpu, struct zj_hartstat *);
void run_on_stack(u64 sp, void (*fn)(void)) NORETURN;

/* ---------- timer.c ---------- */
enum tick_mode { TICK_PERIODIC, TICK_IDLE, TICK_FULL };
struct timer { u64 when; struct proc *p; struct timer *next; bool queued; };
extern enum tick_mode tick_mode;
extern u32 tick_hz;
extern u64 boot_time;
void timer_init(void);
void timer_update(void);        /* recompute this hart's next interrupt, possibly never */
void timer_intr(void);
void timer_add(struct timer *);
void timer_del(struct timer *);
u64  timer_next(void);
u64  jiffies(void);

/* ---------- sched.c and sched/ ---------- */
struct rq {
    struct spinlock lock;
    struct list all;            /* every queued thread, whatever the policy */
    u32 nr;
    struct list q[4];           /* round robin uses q[0], MLFQ all of them */
    u64 min_pass;               /* stride */
    u64 boost_epoch;            /* MLFQ */
};
struct sched_policy {
    const char *name;
    void (*enqueue)(struct rq *, struct proc *, bool wakeup);
    void (*dequeue)(struct rq *, struct proc *);
    struct proc *(*pick)(struct rq *);
    bool (*tick)(struct rq *, struct proc *, u64 ran);     /* true: preempt it now */
    void (*charge)(struct rq *, struct proc *, u64 ran);   /* leaving the hart, any reason */
    bool (*preempts)(struct proc *cur, struct proc *woken);
};
extern const struct sched_policy sched_rr, sched_mlfq, sched_stride;
extern const struct sched_policy *policy;
extern u32 isolated_mask, online_mask;
void sched_init(void);
void scheduler(void) NORETURN;
void sched(void);
void yield(void);
bool sched_tick(void);
void sched_enqueue(struct proc *p, bool wakeup);           /* holds p->lock */

/* ---------- proc.c ---------- */
struct context { u64 ra, sp, s[12]; };
enum pstate { UNUSED, EMBRYO, RUNNABLE, RUNNING, SLEEPING, ZOMBIE };
#define NOFILE 16
#define MAXARG 16
struct proc {
    struct spinlock lock;
    enum pstate state;
    int pid, tgid;              /* threads share a tgid: the first thread's pid */
    bool killed, kthread, fp_live;
    int kill_cause, xstatus;
    struct proc *parent;
    struct mm *mm;
    struct trapframe *tf;       /* registers of the user code we interrupted */
    u64 kstack;
    struct context ctx;         /* registers of our own kernel code, saved by swtch */
    u64 fp[33];
    char name[16];
    struct waitq *wq;           /* what we are asleep on */
    struct list wqn;
    struct waitq childq;
    struct timer timer;
    void (*kfn)(void *);
    void *karg;
    struct file *ofile[NOFILE];

    u32 affinity;
    int cpu;                    /* where we last ran */
    struct list rqn, alln;
    bool onrq;
    u64 charged;                /* time CSR when the policy last billed us */
    u64 slice;                  /* time used in the current slice */
    int level;                  /* MLFQ */
    u64 allot, epoch;
    u64 tickets, pass;          /* stride */

    u64 utime, stime, last;     /* accounting at kernel entry and exit, not by ticks */
    u64 created, first_run, finished, nswitch;
    u64 offcpu;                 /* cycles switched out inside the current trap */
};
extern struct proc procs[NPROC];
void proc_init(void);
struct proc *myproc(void);
struct proc *kthread_create(void (*fn)(void *), void *arg, const char *name, u32 affinity);
int  proc_spawn(const char *path, char *const argv[]);
int  proc_exec(const char *path, char *const argv[]);
int  proc_fork(void);
int  proc_thread(u64 entry, u64 a0, u64 a1, u64 sp);
void proc_exit(int status) NORETURN;
int  proc_wait(int *status, struct zj_procstat *);
int  proc_kill(int pid);
int  proc_affinity(u32 mask);
void proc_sleep_until(u64 when);
void proc_wake(struct proc *);
void proc_list(void);
int  proc_info(int idx, struct zj_psinfo *);
void sleep_ms(u64 ms);
void defer(void (*fn)(void *), void *arg);                 /* run later, always on hart 0 */
void defer_init(void);

/* ---------- smp.c ---------- */
struct hartstat_raw { u64 traps, timer, ipi, external, ecalls, faults, other, ticks, switches, shootdowns, idle_time; };
#define MAX_HELD 12
struct cpu {
    u64 ovstack, ovsp, schedsp; /* offsets fixed in layout.h */
    int id;
    u32 hartid;
    struct proc *proc;
    struct context ctx;         /* the scheduler loop */
    int noff;
    bool intena;
    bool online, isolated, idle, need_resched;
    bool tick_on;
    u64 next_tick, armed;
    u32 ipi;                    /* pending IPI reasons */
    struct rq rq;
    struct hartstat_raw st;
    struct zj_trace *trace;
    u64 trace_head;
    struct { bool armed, hit; u64 cause, stval; } probe;
    struct spinlock *held[MAX_HELD];
    int nheld;
} __attribute__((aligned(64)));
extern struct cpu cpus[NCPU];
/* Re-read tp every time: a thread can wake up on a different hart. */
static inline struct cpu *mycpu(void) { struct cpu *c; __asm__ volatile("mv %0, tp" : "=r"(c)); return c; }
static inline void set_mycpu(struct cpu *c) { __asm__ volatile("mv tp, %0" :: "r"(c)); }
#define IPI_RESCHED 1
#define IPI_TIMER   2
#define IPI_CALL    4
void smp_init(void);
void smp_start(void);
void ipi_send(int cpu, u32 reason);
void ipi_intr(void);
void isolate_init(void);

/* ---------- syscall.c, elf.c ---------- */
void syscall(struct trapframe *);
int  elf_load(struct mm *, const u8 *img, u64 size, u64 *entry);
const void *initfs_find(const char *name, u64 *size);
void initfs_list(void);

/* ---------- virtio_blk.c, blk.c, bcache.c, fs.c, olog.c ---------- */
#define SECTOR 512
bool virtio_blk_init(void);
int  virtio_blk_rw(u64 sector, void *buf, u32 nsect, bool write);
int  virtio_blk_flush(void);
u64  virtio_blk_sectors(void);
void virtio_blk_set_polled(bool);
void virtio_blk_intr(void);
u32  virtio_blk_irq(void);
void blk_init(void);
int  blk_read(u64 sector, void *buf, u32 nsect);
int  blk_write(u64 sector, const void *buf, u32 nsect);
int  blk_flush(void);

#define BSIZE 4096
struct buf { struct sleeplock lock; u32 blockno, ref; bool valid, dirty; u8 *data; struct list lru; };
void bcache_init(void);
struct buf *bread(u32 blockno);
void bwrite(struct buf *);
void brelse(struct buf *);
void bcache_sync(void);
void bcache_stats(u64 *hits, u64 *misses, u64 *writes);

struct disk_label {             /* sector 0, written by tools/mkdisk.py */
    char magic[8];              /* "ZJDISK1" */
    u64 fs_start, fs_sectors, log_start, log_sectors;
};
extern struct disk_label disk_label;
struct inode;
enum { FD_CONSOLE, FD_INODE };
struct file { int type, ref; bool readable, writable; struct inode *ip; u64 off; };
bool fs_init(void);
bool fs_mounted(void);
int  fs_open(const char *path, int flags, struct file **out);
i64  file_read(struct file *, u64 ubuf, u64 n);
i64  file_write(struct file *, u64 ubuf, u64 n);
void file_close(struct file *);
struct file *file_dup(struct file *);
int  file_readdir(struct file *, u64 udirent);
int  fs_unlink(const char *path);
int  fs_mkdir(const char *path);
void *fs_slurp(const char *path, u64 *size, int *order);   /* whole file, for exec */
void file_init(void);

bool olog_init(void);
int  olog_append(u32 type, u64 ubuf, const void *kbuf, u32 len);
int  olog_commit(void);
int  olog_read(u64 *cursor, struct zj_olog_rec *rec, u64 ubuf, u32 max);
void olog_info(struct zj_olog_info *);
void olog_recover(void);                         /* scan from the checkpoint, as at boot */

/* ---------- pmu.c ---------- */
void pmu_init(void);
void pmu_init_hart(void);
int  pmu_read(int event, u64 *value);

/* ---------- selftest.c ---------- */
int  selftest_run(void);        /* returns the number of failures */
void selftest_crash(const char *what);
#endif
