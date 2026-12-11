/* System-call and memory tests, from the outside. Each runs in its own process, so a
 * test that is killed fails by itself - or passes, if being killed was the point. */
#include "ulib.h"

#define CHECK(c) do { if (!(c)) die("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)

static int run(void (*fn)(void))                /* returns wait's status */
{
    int s, pid = fork();
    if (pid == 0) { fn(); exit(0); }
    while (wait(&s) != pid) ;
    return s;
}

/* ---------- things that must kill the process and nothing else ---------- */
static void read_kernel(void)   { (void)*(volatile long *)0xffffffff80000000; }
static void write_kernel(void)  { *(volatile long *)0xffffffc080200000 = 1; }
static void read_hole(void)     { (void)*(volatile long *)0x4000000000; }
static void read_null(void)     { volatile long *volatile p = 0; (void)p[1]; }
static void write_text(void)    { *(volatile int *)(uintptr_t)&write_text = 0; }
static void write_const(void)   { *(volatile char *)(uintptr_t)"constant" = 'x'; }
static void exec_data(void)     { static int code[] = { 0x8082 }; ((void (*)(void))(uintptr_t)code)(); }
static void illegal(void)       { __asm__ volatile(".4byte 0xffffffff"); }
static void privileged(void)    { __asm__ volatile("csrr t0, satp" ::: "t0"); }
static void breakpoint(void)    { __asm__ volatile("ebreak"); }
static int deep(volatile int *p) { volatile int a[512]; a[0] = *p; return a[0] ? deep(a) + a[1] : 0; }
static void overflow(void)      { volatile int one = 1; deep(&one); }
static void t_killed(void)
{
    static const struct { void (*fn)(void); int cause; } bad[] = {
        { read_kernel, 13 }, { write_kernel, 15 }, { read_hole, 13 }, { read_null, 13 }, { write_text, 15 },
        { write_const, 15 }, { exec_data, 12 }, { illegal, 2 }, { privileged, 2 }, { breakpoint, 3 }, { overflow, 15 },
    };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        int s = run(bad[i].fn);
        if (s != (ZJ_STATUS_KILLED | bad[i].cause)) die("    FAIL bad[%u]: status %x\n", i, s);
    }
}

static void t_bad_pointers(void)                /* errors, not deaths, and not kernel panics */
{
    const char *bad[] = { 0, (char *)0xffffffff80000000, (char *)0x3fffffffff, (char *)0x5000000000, (char *)-1 };
    for (int i = 0; i < 5; i++) {
        CHECK(write(1, bad[i], 10) == -ZJ_EFAULT);
        CHECK(open(bad[i], ZJ_O_READ) == -ZJ_EFAULT);
        CHECK(exec(bad[i], (char *const *)bad[i]) == -ZJ_EFAULT);
        CHECK(sysinfo((struct zj_sysinfo *)(uintptr_t)bad[i]) == -ZJ_EFAULT);
    }
    CHECK(__syscall(0, 0, 0, 0, 0, 0, 9999) == -ZJ_ENOSYS);
    CHECK(write(99, "x", 1) == -ZJ_EBADF);
    CHECK(exec("/no/such", (char *const[]){ "x", 0 }) == -ZJ_ENOENT);
}

/* ---------- fork, wait, exec ---------- */
static void t_fork_wait(void)
{
    int seen = 0, s;
    for (int i = 0; i < 20; i++) if (fork() == 0) exit(i);
    for (int i = 0; i < 20; i++) { CHECK(wait(&s) > 0); seen |= 1 << s; }
    CHECK(seen == (1 << 20) - 1);
    CHECK(wait(&s) == -ZJ_ECHILD);
}

static int global = 1;
static void t_cow(void)
{
    size_t n = 64 * 4096;
    struct zj_sysinfo a, b;
    int *p = sbrk((long)n), *sh = mmap(4096, ZJ_MAP_SHARED);
    CHECK(p && sh);
    for (size_t i = 0; i < n / 4; i++) p[i] = (int)i;
    sh[0] = 0;
    int pid = fork();
    if (pid == 0) {
        sysinfo(&a);
        for (size_t i = 0; i < n / 4; i++) CHECK(p[i] == (int)i);
        sysinfo(&b);
        CHECK(b.vm_faults - a.vm_faults < 16);  /* reading shared pages costs nothing */
        for (size_t i = 0; i < n / 4; i++) p[i] = -1;
        sysinfo(&a);
        CHECK(a.vm_faults - b.vm_faults >= 64); /* each first write is a fault and a copy */
        global = 2;
        sh[0] = 42;                             /* but a shared mapping stays shared */
        exit(0);
    }
    int s;
    CHECK(wait(&s) == pid && s == 0);
    for (size_t i = 0; i < n / 4; i++) CHECK(p[i] == (int)i);
    CHECK(global == 1 && sh[0] == 42);
}

static void t_fork_leak(void)                   /* every page comes back */
{
    struct zj_sysinfo a, b;
    for (int i = 0; i < 5; i++) { if (fork() == 0) exit(0); wait(0); }
    sysinfo(&a);
    for (int i = 0; i < 50; i++) {
        int pid = fork();
        if (pid == 0) {
            char *p = sbrk(100 * 4096);
            p[0] = p[99 * 4096] = 1;
            mmap(2 << 20, ZJ_MAP_HUGE | ZJ_MAP_POPULATE);
            exit(0);
        }
        CHECK(pid > 0 && wait(0) == pid);
    }
    sleep_ms(20);
    sysinfo(&b);
    if (b.free_bytes + 64 * 4096 < a.free_bytes) die("    FAIL leaked %lu KiB\n", (a.free_bytes - b.free_bytes) / 1024);
}

static void t_exec(void)
{
    int s, pid = fork();
    if (pid == 0) { exec("echo", (char *const[]){ "echo", "   ", "exec", "passes", "arguments", 0 }); exit(9); }
    CHECK(wait(&s) == pid && s == 0);
}

/* ---------- memory ---------- */
static void t_sbrk(void)
{
    char *a = sbrk(0), *b = sbrk(10000);
    CHECK(a == b);
    for (int i = 0; i < 10000; i++) { CHECK(b[i] == 0); b[i] = 1; }
    CHECK(sbrk(-10000) == b + 10000);
    CHECK(sbrk(0) == a);
    b = sbrk(10000);
    CHECK(b[5000] == 0);                        /* given back and taken again: zeroed, not recycled */
    CHECK(sbrk(1L << 40) == NULL);
    char *m[50];
    for (int r = 0; r < 20; r++) {
        for (int i = 0; i < 50; i++) { m[i] = malloc((size_t)(i * 37 + r)); memset(m[i], i, (size_t)(i * 37 + r)); }
        for (int i = 0; i < 50; i++) for (int k = 0; k < i * 37 + r; k++) CHECK(m[i][k] == i);
        for (int i = 0; i < 50; i++) free(m[(i * 7) % 50]);
    }
}
static char *gone;
static void touch_gone(void) { *(volatile char *)gone = 1; }
static void t_mmap(void)
{
    char *h = mmap(4 << 20, ZJ_MAP_HUGE), *s = mmap(8192, 0);
    CHECK(h && s && ((uintptr_t)h & 0x1fffff) == 0);
    h[0] = h[(4 << 20) - 1] = s[8191] = 7;
    CHECK(munmap(s, 4096) == -ZJ_EINVAL);
    gone = s;
    CHECK(munmap(s, 8192) == 0 && munmap(h, 4 << 20) == 0);
    CHECK(run(touch_gone) == (ZJ_STATUS_KILLED | 15));
}
static void t_pin(void)
{
    struct zj_sysinfo a, b;
    volatile char *p = mmap(4 << 20, ZJ_MAP_HUGE);
    CHECK(pin(0, 0) == 0);
    sysinfo(&a);
    for (int i = 0; i < 4 << 20; i += 4096) p[i] = 1;
    sysinfo(&b);
    CHECK(a.vm_faults == b.vm_faults);          /* everything was already there */
    CHECK(munmap((void *)p, 4 << 20) == -ZJ_EPERM);
    CHECK(fork() == -ZJ_EPERM);
}

/* ---------- floating point survives being switched out ---------- */
static void t_float(void)
{
    for (int k = 0; k < 3; k++)
        if (fork() == 0) {
            double x = 1.0 + k;
            for (int i = 0; i < 200; i++) { x = x * 1.5; yield(); x = x / 1.5; }
            CHECK(x > 0.999 + k && x < 1.001 + k);
            exit(0);
        }
    for (int k = 0, s; k < 3; k++) { wait(&s); CHECK(s == 0); }
}

/* ---------- threads ---------- */
static int shared, turns[4];
static void adder(void *a)
{
    for (int i = 0; i < 50000; i++) __atomic_fetch_add(&shared, 1, __ATOMIC_RELAXED);
    turns[(long)a] = 1;
}
static void t_threads(void)
{
    for (long i = 0; i < 4; i++) CHECK(thread(adder, (void *)i, 16384) > 0);
    for (int i = 0; i < 4; i++) CHECK(wait(0) > 0);
    CHECK(shared == 200000 && turns[0] + turns[1] + turns[2] + turns[3] == 4);
}

/* Unmapping on one hart must reach the others' TLBs: the victim has the page cached and
 * keeps reading it, so if the shootdown were missing it would never fault. */
static volatile char *volatile victim_page;
static volatile int reading;
static void victim(void *a) { (void)a; for (;;) reading += victim_page[0] + 1; }
static void shootdown_child(void)
{
    victim_page = mmap(4096, ZJ_MAP_POPULATE);
    CHECK(thread(victim, 0, 8192) > 0);
    while (reading < 1000) yield();
    CHECK(munmap((void *)victim_page, 4096) == 0);
    sleep_ms(2000);                             /* the victim's fault ends the whole process first */
}
static void t_shootdown(void)
{
    int s = run(shootdown_child);
    CHECK(s & ZJ_STATUS_KILLED);
}

/* Four busy processes should spread over as many harts as they are allowed to use. */
static void t_balance(void)
{
    struct zj_sysinfo s; struct zj_psinfo p; int kid[4]; unsigned used = 0, usable;
    sysinfo(&s);
    usable = (unsigned)__builtin_popcount(s.online_mask & ~s.isolated_mask);
    for (int i = 0; i < 4; i++) { kid[i] = fork(); if (!kid[i]) for (;;) cpu_relax(); }
    for (int round = 0; round < 50; round++) {              /* the balancer is allowed a moment */
        sleep_ms(10);
        used = 0;
        for (int i = 0; psinfo(i, &p) >= 0; i++) for (int k = 0; k < 4; k++) if (p.pid == kid[k]) used |= 1u << p.cpu;
        if ((unsigned)__builtin_popcount(used) >= (usable < 4 ? usable : 4)) break;
    }
    for (int i = 0; i < 4; i++) kill(kid[i]);
    for (int i = 0; i < 4; i++) wait(0);
    CHECK((unsigned)__builtin_popcount(used) >= (usable < 4 ? usable : 4) && !(used & s.isolated_mask));
}

static void t_kill(void)
{
    int s, spin = fork();
    if (spin == 0) for (;;) cpu_relax();
    int nap = fork();
    if (nap == 0) { sleep_ms(100000); exit(0); }
    sleep_ms(20);
    CHECK(kill(spin) == 0 && kill(nap) == 0 && kill(99999) == -ZJ_ENOENT);
    for (int i = 0; i < 2; i++) { CHECK(wait(&s) > 0); CHECK(s == ZJ_STATUS_KILLED); }
}

static void t_sleep(void)
{
    uint64_t t = now_us();
    sleep_ms(50);
    t = now_us() - t;
    CHECK(t >= 50000);
}

/* ---------- files ---------- */
static void t_files(void)
{
    struct zj_dirent d; char b[300];
    int fd = open("/", ZJ_O_READ);
    if (fd < 0) { printf("    (no disk, skipped)\n"); return; }
    close(fd);
    unlink("/t/big"); unlink("/t/a"); unlink("/t");
    CHECK(mkdir("/t") == 0 && mkdir("/t") == -ZJ_EEXIST);
    fd = open("/t/a", ZJ_O_WRITE | ZJ_O_CREATE);
    CHECK(fd >= 3 && write(fd, "hello file", 10) == 10 && read(fd, b, 5) == -ZJ_EBADF);
    close(fd);
    fd = open("/t/a", ZJ_O_READ);
    CHECK(read(fd, b, sizeof b) == 10 && !memcmp(b, "hello file", 10) && read(fd, b, 1) == 0);
    CHECK(unlink("/t/a") == -ZJ_EBUSY);
    close(fd);
    CHECK(unlink("/t") == -ZJ_EBUSY && open("/t/none", ZJ_O_READ) == -ZJ_ENOENT && open("/t", ZJ_O_WRITE) == -ZJ_EISDIR);

    fd = open("/t/big", ZJ_O_WRITE | ZJ_O_CREATE);      /* past the direct blocks */
    for (int i = 0; i < 1000; i++) { memset(b, i, sizeof b); CHECK(write(fd, b, sizeof b) == sizeof b); }
    close(fd);
    fd = open("/t/big", ZJ_O_READ);
    for (int i = 0; i < 1000; i++) {
        CHECK(read(fd, b, sizeof b) == sizeof b);
        for (int k = 0; k < 300; k++) CHECK(b[k] == (char)i);
    }
    close(fd);
    int n = 0;
    fd = open("/t", ZJ_O_READ);
    while (readdir(fd, &d) == 1) { n++; if (!strcmp(d.name, "big")) CHECK(d.size == 300000 && d.type == 1); }
    close(fd);
    CHECK(n == 2 && unlink("/t/big") == 0 && unlink("/t/a") == 0 && unlink("/t") == 0);
    CHECK(sync() == 0);
}

int main(void)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "bad accesses kill only the process", t_killed }, { "bad pointers are refused", t_bad_pointers },
        { "fork and wait", t_fork_wait }, { "copy-on-write", t_cow }, { "no leaked pages", t_fork_leak },
        { "exec", t_exec }, { "sbrk and malloc", t_sbrk }, { "mmap", t_mmap }, { "pin", t_pin },
        { "floating point", t_float }, { "threads", t_threads }, { "tlb shootdown", t_shootdown },
        { "load balancing", t_balance }, { "kill", t_kill }, { "sleep", t_sleep }, { "files", t_files },
    };
    int bad = 0;
    for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        int s = run(tests[i].fn);
        printf("  %s %s\n", s ? "FAIL" : "PASS", tests[i].name);
        bad += s != 0;
    }
    printf("USERTESTS %s\n", bad ? "FAIL" : "PASS");
    return bad;
}
