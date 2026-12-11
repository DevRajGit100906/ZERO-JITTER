/* kprintf and panic. Output goes to the UART once it is known, SBI before that. */
#include "kernel.h"

static struct spinlock print_lock = { .name = "print" };
static u32 panicked;            /* 1 + id of the hart that panicked */

struct sink { char *buf; size_t cap, len; };

static void emit(struct sink *s, char c)
{
    if (!s->buf) { uart_putc(c); s->len++; return; }
    if (s->len + 1 < s->cap) s->buf[s->len] = c;
    s->len++;
}

static void emit_num(struct sink *s, u64 v, int base, bool neg, int width, char pad, bool left)
{
    char t[24]; int n = 0;
    do t[n++] = "0123456789abcdef"[v % base]; while (v /= base);
    int total = n + neg;
    if (neg && pad == '0') emit(s, '-');
    if (!left) for (int i = total; i < width; i++) emit(s, pad);
    if (neg && pad != '0') emit(s, '-');
    while (n) emit(s, t[--n]);
    if (left) for (int i = total; i < width; i++) emit(s, ' ');
}

static void vformat(struct sink *s, const char *f, va_list ap)
{
    for (; *f; f++) {
        if (*f != '%') { emit(s, *f); continue; }
        bool left = false; char pad = ' '; int width = 0, lng = 0;
        for (f++; *f == '-' || *f == '0'; f++) { if (*f == '-') left = true; else pad = '0'; }
        if (*f == '*') { width = va_arg(ap, int); f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
        while (*f == 'l' || *f == 'z') lng++, f++;
        switch (*f) {
        case 'd': { i64 v = lng ? va_arg(ap, i64) : va_arg(ap, int);
                    emit_num(s, v < 0 ? -(u64)v : (u64)v, 10, v < 0, width, pad, left); break; }
        case 'u': emit_num(s, lng ? va_arg(ap, u64) : va_arg(ap, u32), 10, false, width, pad, left); break;
        case 'x': emit_num(s, lng ? va_arg(ap, u64) : va_arg(ap, u32), 16, false, width, pad, left); break;
        case 'p': emit(s, '0'); emit(s, 'x'); emit_num(s, va_arg(ap, u64), 16, false, 16, '0', false); break;
        case 'c': emit(s, (char)va_arg(ap, int)); break;
        case 's': {
            const char *p = va_arg(ap, const char *);
            if (!p) p = "(null)";
            int n = (int)strlen(p);
            if (!left) for (int i = n; i < width; i++) emit(s, ' ');
            while (*p) emit(s, *p++);
            if (left) for (int i = n; i < width; i++) emit(s, ' ');
            break; }
        case '%': emit(s, '%'); break;
        case 0: return;
        default: emit(s, '%'); emit(s, *f);
        }
    }
}

void kprintf(const char *fmt, ...)
{
    va_list ap; struct sink s = { 0 };
    bool lock = !READ_ONCE(panicked);       /* after a panic, output beats tidiness */
    if (lock) spin_lock(&print_lock);
    va_start(ap, fmt); vformat(&s, fmt, ap); va_end(ap);
    if (lock) spin_unlock(&print_lock);
}

void kputs_n(const char *p, size_t n)       /* one user write() is never interleaved */
{
    bool lock = !READ_ONCE(panicked);
    if (lock) spin_lock(&print_lock);
    while (n--) uart_putc(*p++);
    if (lock) spin_unlock(&print_lock);
}

int ksnprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap; struct sink s = { buf, cap, 0 };
    va_start(ap, fmt); vformat(&s, fmt, ap); va_end(ap);
    if (cap) buf[MIN(s.len, cap - 1)] = 0;
    return (int)s.len;
}

/* -fno-omit-frame-pointer puts the return address at fp-8 and the caller's frame
 * pointer at fp-16. Frames only ever move up within one stack. */
void backtrace(u64 fp)
{
    kprintf("backtrace (addr2line -e build/kernel.elf ...):\n");
    for (int i = 0; i < 24 && fp > DIRECT_BASE && (fp & 7) == 0; i++) {
        u64 ra = ((u64 *)fp)[-1], next = ((u64 *)fp)[-2];
        if (ra < KERNEL_BASE) break;
        kprintf("  %016lx\n", ra - 4);
        if (next <= fp || next - fp > KSTACK_SIZE) break;
        fp = next;
    }
}

void halt_if_panicked(void)
{
    u32 who = READ_ONCE(panicked);
    if (who && who != (u32)mycpu()->id + 1)
        for (intr_off();;) wfi();
}

void panic(const char *fmt, ...)
{
    va_list ap; struct sink s = { 0 };
    intr_off();
    if (__atomic_exchange_n(&panicked, mycpu()->id + 1, __ATOMIC_ACQ_REL))
        for (;;) wfi();                     /* someone else is already reporting */
    for (int i = 0; i < NCPU; i++)          /* stop the others before they make it worse */
        if (cpus[i].online && &cpus[i] != mycpu()) sbi_send_ipi(cpus[i].hartid);
    kprintf("\nPANIC on cpu %d (hart %u): ", mycpu()->id, mycpu()->hartid);
    va_start(ap, fmt); vformat(&s, fmt, ap); va_end(ap);
    kprintf("\nscause %lx sepc %016lx stval %016lx\n", csr_read(scause), csr_read(sepc), csr_read(stval));
    struct proc *p = mycpu()->proc;
    if (p) kprintf("thread %d \"%s\"\n", p->pid, p->name);
    backtrace((u64)__builtin_frame_address(0));
    sbi_shutdown(true);
}
