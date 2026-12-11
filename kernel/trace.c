/* The trap tracer: every entry into the kernel, per hart, in a ring. Each hart writes
 * only its own ring with interrupts off, so recording needs no lock. */
#include "kernel.h"

void trace_init(void)
{
    for (int i = 0; i < machine.ncpu; i++) {
        cpus[i].trace = page_zalloc(MAX_ORDER);         /* 65536 entries of 24 bytes */
        if (!cpus[i].trace) panic("no memory for the trap tracer");
    }
    _Static_assert(TRACE_LEN * sizeof(struct zj_trace) <= ((u64)PGSIZE << MAX_ORDER), "trace ring too big");
}

void trace_record(u64 cycle, u64 epc, u64 duration, u64 scause, int pid)
{
    struct cpu *c = mycpu();
    if (!c->trace) return;
    u64 h = c->trace_head;
    c->trace[h % TRACE_LEN] = (struct zj_trace){
        .cycle = cycle, .epc = epc, .duration = duration > 0xffffffffUL ? 0xffffffffu : (u32)duration,
        .cause = (u16)((scause & 0xff) | (scause & SCAUSE_INTR ? ZJ_TRACE_INTR : 0)), .pid = (u16)pid };
    __atomic_store_n(&c->trace_head, h + 1, __ATOMIC_RELEASE);
}

/* Newest entries, oldest first. Returns how many were copied. */
int trace_copy(int cpu, u64 ubuf, u64 max)
{
    struct cpu *c = &cpus[cpu];
    u64 head = __atomic_load_n(&c->trace_head, __ATOMIC_ACQUIRE);
    u64 n = MIN(MIN(head, (u64)TRACE_LEN), max);
    for (u64 i = 0; i < n; i++)
        if (copyout(ubuf + i * sizeof(struct zj_trace), &c->trace[(head - n + i) % TRACE_LEN], sizeof(struct zj_trace)))
            return -ZJ_EFAULT;
    return (int)n;
}

void hartstat_get(int cpu, struct zj_hartstat *s)
{
    struct cpu *c = &cpus[cpu];
    struct hartstat_raw *r = &c->st;
    *s = (struct zj_hartstat){
        .traps = r->traps, .timer = r->timer, .ipi = r->ipi, .external = r->external, .ecalls = r->ecalls,
        .faults = r->faults, .other = r->other, .ticks = r->ticks, .switches = r->switches,
        .shootdowns = __atomic_load_n(&r->shootdowns, __ATOMIC_RELAXED), .idle_time = r->idle_time,
        .hartid = c->hartid, .online = c->online, .isolated = c->isolated, .tick_on = c->tick_on };
}

void trace_dump(int cpu)
{
    struct zj_hartstat s;
    struct cpu *c = &cpus[cpu];
    hartstat_get(cpu, &s);
    kprintf("cpu %d%s: %lu traps (timer %lu, ipi %lu, device %lu, ecall %lu, fault %lu), %lu ticks, %lu shootdowns\n",
            cpu, s.isolated ? " (isolated)" : "", s.traps, s.timer, s.ipi, s.external, s.ecalls, s.faults, s.ticks, s.shootdowns);

    u64 hist[32] = { 0 }, total = 0, head = READ_ONCE(c->trace_head);
    for (u64 i = head > TRACE_LEN ? head - TRACE_LEN : 0; i < head; i++) {
        struct zj_trace *t = &c->trace[i % TRACE_LEN];
        if (t->cause != (ZJ_TRACE_INTR | IRQ_S_TIMER)) continue;
        hist[t->duration ? 31 - __builtin_clz(t->duration) : 0]++;
        total++;
    }
    if (!total) return;
    kprintf("  timer handler duration, cycles:\n");
    for (int b = 0; b < 32; b++) {
        if (!hist[b]) continue;
        char bar[41]; int n = (int)(hist[b] * 40 / total);
        for (int i = 0; i < 40; i++) bar[i] = i < n ? '#' : ' ';
        bar[40] = 0;
        kprintf("  %10lu+ %8lu |%s|\n", 1UL << b, hist[b], bar);
    }
}
