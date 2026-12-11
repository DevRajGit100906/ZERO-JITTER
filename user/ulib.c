#include "ulib.h"

int main(int argc, char **argv);
extern void (*__init_array_start[])(void), (*__init_array_end[])(void);

void __user_main(int argc, char **argv)
{
    for (void (**f)(void) = __init_array_start; f < __init_array_end; f++) (*f)();  /* C++ constructors */
    exit(main(argc, argv));
}

#define SC0(n) __syscall(0, 0, 0, 0, 0, 0, n)
#define SC1(n, a) __syscall((long)(a), 0, 0, 0, 0, 0, n)
#define SC2(n, a, b) __syscall((long)(a), (long)(b), 0, 0, 0, 0, n)
#define SC3(n, a, b, c) __syscall((long)(a), (long)(b), (long)(c), 0, 0, 0, n)
#define SC4(n, a, b, c, d) __syscall((long)(a), (long)(b), (long)(c), (long)(d), 0, 0, n)

void  exit(int s) { for (;;) SC1(SYS_exit, s); }
int   fork(void) { return (int)SC0(SYS_fork); }
int   exec(const char *p, char *const a[]) { return (int)SC2(SYS_exec, p, a); }
static void thread_reaped(int tid);
int   waitstat(int *s, struct zj_procstat *st) { int r = (int)SC2(SYS_wait, s, st); thread_reaped(r); return r; }
int   wait(int *s) { return waitstat(s, NULL); }
int   getpid(void) { return (int)SC0(SYS_getpid); }
void  yield(void) { SC0(SYS_yield); }
void  sleep_ms(unsigned ms) { SC1(SYS_sleep, ms); }
void *sbrk(long d) { long r = SC1(SYS_sbrk, d); return r < 0 ? NULL : (void *)r; }
long  write(int fd, const void *b, size_t n) { return SC3(SYS_write, fd, b, n); }
long  read(int fd, void *b, size_t n) { return SC3(SYS_read, fd, b, n); }
int   open(const char *p, int f) { return (int)SC2(SYS_open, p, f); }
int   close(int fd) { return (int)SC1(SYS_close, fd); }
int   unlink(const char *p) { return (int)SC1(SYS_unlink, p); }
int   mkdir(const char *p) { return (int)SC1(SYS_mkdir, p); }
int   readdir(int fd, struct zj_dirent *d) { return (int)SC2(SYS_readdir, fd, d); }
int   affinity(unsigned m) { return (int)SC1(SYS_affinity, m); }
void *mmap(size_t len, int flags) { long r = SC2(SYS_mmap, len, flags); return r < 0 ? NULL : (void *)r; }
int   munmap(void *p, size_t len) { return (int)SC2(SYS_munmap, p, len); }
int   pin(void *p, size_t len) { return (int)SC2(SYS_pin, p, len); }
int   hartstat(int c, struct zj_hartstat *s) { return (int)SC2(SYS_hartstat, c, s); }
int   trace_read(int c, struct zj_trace *t, size_t max) { return (int)SC3(SYS_trace_read, c, t, max); }
int   settickets(int n) { return (int)SC1(SYS_settickets, n); }
int   kill(int pid) { return (int)SC1(SYS_kill, pid); }
void  poweroff(int s) { for (;;) SC1(SYS_poweroff, s); }
int   olog_append(int t, const void *b, size_t n) { return (int)SC3(SYS_olog_append, t, b, n); }
int   olog_commit(void) { return (int)SC0(SYS_olog_commit); }
int   olog_read(uint64_t *c, struct zj_olog_rec *r, void *b, size_t max) { return (int)SC4(SYS_olog_read, c, r, b, max); }
int   olog_info(struct zj_olog_info *i) { return (int)SC1(SYS_olog_info, i); }
int   sysinfo(struct zj_sysinfo *s) { return (int)SC1(SYS_sysinfo, s); }
int   psinfo(int i, struct zj_psinfo *p) { return (int)SC2(SYS_ps, i, p); }
int   pmu(int e, uint64_t *v) { return (int)SC2(SYS_pmu, e, v); }
int   sync(void) { return (int)SC0(SYS_sync); }

/* A thread cannot unmap the stack it stands on, so whoever waits for it does. Only the
 * thread that creates threads may wait for them, so the table needs no lock. */
#define MAXTHREAD 32
static struct { int tid; void *stack; size_t size; } threads[MAXTHREAD];
static void thread_reaped(int tid)
{
    for (int i = 0; i < MAXTHREAD && tid > 0; i++)
        if (threads[i].tid == tid) { munmap(threads[i].stack, threads[i].size); threads[i].tid = 0; }
}
static void thread_main(void (*fn)(void *), void *arg) { fn(arg); exit(0); }
int thread(void (*fn)(void *), void *arg, size_t stack)
{
    int i = 0;
    while (i < MAXTHREAD && threads[i].tid) i++;
    char *s = i < MAXTHREAD ? mmap(stack, 0) : NULL;
    if (!s) return -ZJ_ENOMEM;
    int tid = (int)SC4(SYS_thread, thread_main, fn, arg, s + stack);
    if (tid < 0) { munmap(s, stack); return tid; }
    threads[i].tid = tid; threads[i].stack = s; threads[i].size = stack;
    return tid;
}
void join(int tid) { for (int r; (r = wait(NULL)) != tid && r > 0;) ; }

uint64_t timebase(void)
{
    static uint64_t tb;
    if (!tb) { struct zj_sysinfo s; sysinfo(&s); tb = s.timebase; }
    return tb;
}
uint64_t now_us(void) { return rdtime() * 1000000 / timebase(); }

/* ---------- strings and memory ---------- */
void *memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    uint64_t w = (unsigned char)c * 0x0101010101010101UL;
    while (n && ((uintptr_t)p & 7)) { *p++ = (unsigned char)c; n--; }
    for (; n >= 8; n -= 8, p += 8) *(uint64_t *)p = w;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, size_t n)
{
    unsigned char *p = d; const unsigned char *q = s;
    if ((((uintptr_t)p | (uintptr_t)q) & 7) == 0)
        for (; n >= 8; n -= 8, p += 8, q += 8) *(uint64_t *)p = *(const uint64_t *)q;
    while (n--) *p++ = *q++;
    return d;
}
void *memmove(void *d, const void *s, size_t n)
{
    unsigned char *p = d; const unsigned char *q = s;
    if (p <= q || p >= q + n) return memcpy(d, s, n);
    while (n--) p[n] = q[n];
    return d;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;
    for (; n--; p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (unsigned char)*a - (unsigned char)*b; }
int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) a++, b++, n--;
    return n ? (unsigned char)*a - (unsigned char)*b : 0;
}
long atoi(const char *s)
{
    long v = 0, sign = 1;
    if (*s == '-') sign = -1, s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + *s++ - '0';
    return v * sign;
}

/* ---------- a first-fit heap on sbrk (OSTEP 17) ---------- */
struct hdr { size_t size; struct hdr *next; };          /* 16 bytes, so payloads stay aligned */
static struct hdr *freelist;

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    for (struct hdr **pp = &freelist; *pp; pp = &(*pp)->next) {
        struct hdr *h = *pp;
        if (h->size < n) continue;
        if (h->size >= n + 64) {                        /* split off the rest */
            struct hdr *rest = (void *)((char *)(h + 1) + n);
            rest->size = h->size - n - sizeof *h;
            rest->next = h->next;
            *pp = rest;
            h->size = n;
        } else {
            *pp = h->next;
        }
        return h + 1;
    }
    size_t want = n + sizeof(struct hdr);
    size_t grow = want < 65536 ? 65536 : (want + 4095) & ~(size_t)4095;
    struct hdr *h = sbrk((long)grow);
    if (!h) return NULL;
    h->size = grow - sizeof *h;
    h->next = freelist;
    freelist = h;
    return malloc(n);
}
void free(void *p)                                      /* address-ordered, merging neighbours */
{
    if (!p) return;
    struct hdr *h = (struct hdr *)p - 1, **pp = &freelist, *prev = NULL;
    while (*pp && *pp < h) { prev = *pp; pp = &(*pp)->next; }
    h->next = *pp;
    *pp = h;
    if (h->next && (char *)(h + 1) + h->size == (char *)h->next) { h->size += h->next->size + sizeof *h; h->next = h->next->next; }
    if (prev && (char *)(prev + 1) + prev->size == (char *)h) { prev->size += h->size + sizeof *h; prev->next = h->next; }
}

#define SORT(name, T) void name(T *a, size_t n) { \
    size_t gap = 1; while (gap < n / 3) gap = gap * 3 + 1; \
    for (; gap; gap /= 3) for (size_t i = gap; i < n; i++) { \
        T v = a[i]; size_t j = i; for (; j >= gap && a[j - gap] > v; j -= gap) a[j] = a[j - gap]; a[j] = v; } }
SORT(sort_u32, uint32_t)
SORT(sort_u64, uint64_t)

/* ---------- printf: formatted into a buffer so one call is one write ---------- */
struct out { char *buf; size_t cap, len; int fd; };
static void put(struct out *o, char c)
{
    if (o->fd >= 0 && o->len == o->cap) { write(o->fd, o->buf, o->len); o->len = 0; }
    if (o->fd >= 0 || o->len + 1 < o->cap) o->buf[o->len] = c;
    o->len++;
}
static void num(struct out *o, uint64_t v, int base, int neg, int width, char pad, int left)
{
    char t[24]; int n = 0;
    do t[n++] = "0123456789abcdef"[v % base]; while (v /= base);
    if (neg && pad == '0') put(o, '-');
    if (!left) for (int i = n + neg; i < width; i++) put(o, pad);
    if (neg && pad != '0') put(o, '-');
    int total = n + neg;
    while (n) put(o, t[--n]);
    if (left) for (; total < width; total++) put(o, ' ');
}
static void fmt(struct out *o, const char *f, va_list ap)
{
    for (; *f; f++) {
        if (*f != '%') { put(o, *f); continue; }
        int left = 0, width = 0, lng = 0; char pad = ' ';
        for (f++; *f == '-' || *f == '0'; f++) { if (*f == '-') left = 1; else pad = '0'; }
        if (*f == '*') { width = va_arg(ap, int); f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
        while (*f == 'l' || *f == 'z') lng++, f++;
        switch (*f) {
        case 'd': { long v = lng ? va_arg(ap, long) : va_arg(ap, int);
                    num(o, v < 0 ? -(uint64_t)v : (uint64_t)v, 10, v < 0, width, pad, left); break; }
        case 'u': num(o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 10, 0, width, pad, left); break;
        case 'x': num(o, lng ? va_arg(ap, unsigned long) : va_arg(ap, unsigned), 16, 0, width, pad, left); break;
        case 'p': put(o, '0'); put(o, 'x'); num(o, va_arg(ap, uint64_t), 16, 0, 0, '0', 0); break;
        case 'c': put(o, (char)va_arg(ap, int)); break;
        case 's': { const char *s = va_arg(ap, const char *); if (!s) s = "(null)";
                    int n = (int)strlen(s);
                    if (!left) for (int i = n; i < width; i++) put(o, ' ');
                    while (*s) put(o, *s++);
                    if (left) for (int i = n; i < width; i++) put(o, ' ');
                    break; }
        case '%': put(o, '%'); break;
        case 0: return;
        default: put(o, '%'); put(o, *f);
        }
    }
}
void printf(const char *f, ...)
{
    char buf[256]; struct out o = { buf, sizeof buf, 0, 1 };
    va_list ap;
    va_start(ap, f); fmt(&o, f, ap); va_end(ap);
    if (o.len) write(1, buf, o.len);
}
int snprintf(char *b, size_t cap, const char *f, ...)
{
    struct out o = { b, cap, 0, -1 };
    va_list ap;
    va_start(ap, f); fmt(&o, f, ap); va_end(ap);
    if (cap) b[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}
