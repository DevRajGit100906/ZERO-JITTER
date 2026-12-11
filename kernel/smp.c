/* Bringing up the other harts, and talking to them. */
#include "kernel.h"

struct cpu cpus[NCPU];

/* Per-hart state, filled in by the boot hart before anyone else is awake. Cpu numbers
 * follow device-tree order: cpu 0 is the housekeeper even if another hart booted. */
void smp_init(void)
{
    for (int i = 0; i < machine.ncpu; i++) {
        struct cpu *c = &cpus[i];
        c->id = i;
        c->hartid = machine.cpu[i].hartid;
        void *ov = page_alloc(2);
        if (!ov) panic("no memory for emergency stacks");
        c->ovstack = (u64)ov + 4 * PGSIZE;
        c->schedsp = KSTACK_BASE + (u64)(NPROC + i + 1) * KSTACK_SLOT;
        spin_init(&c->rq.lock, "rq");
        list_init(&c->rq.all);
        for (size_t q = 0; q < ARRAY_LEN(c->rq.q); q++) list_init(&c->rq.q[q]);
    }
}

void secondary_main(void)
{
    struct cpu *c = mycpu();
    trap_init();
    plic_init_hart();
    pmu_init_hart();
    __atomic_fetch_or(&online_mask, 1u << c->id, __ATOMIC_SEQ_CST);
    __atomic_store_n(&c->online, true, __ATOMIC_RELEASE);
    scheduler();
}

void smp_start(void)
{
    extern char _secondary[];
    u64 entry = (u64)_secondary - kernel_pa_offset;         /* paging is off over there */
    struct cpu *me = mycpu();
    __atomic_fetch_or(&online_mask, 1u << me->id, __ATOMIC_SEQ_CST);
    me->online = true;
    for (int i = 0; i < machine.ncpu; i++) {
        struct cpu *c = &cpus[i];
        if (c == me) continue;
        long e = sbi_hart_start(c->hartid, entry, (u64)c);
        if (e) { kprintf("hart %u did not start: sbi error %ld\n", c->hartid, e); continue; }
        while (!__atomic_load_n(&c->online, __ATOMIC_ACQUIRE)) cpu_relax();
    }
}

void ipi_send(int cpu, u32 reason)
{
    __atomic_fetch_or(&cpus[cpu].ipi, reason, __ATOMIC_SEQ_CST);
    sbi_send_ipi(cpus[cpu].hartid);
}

void ipi_intr(void)
{
    csr_clear(sip, 1 << IRQ_S_SOFT);                        /* clear first: a new one may be behind it */
    __atomic_exchange_n(&mycpu()->ipi, 0, __ATOMIC_SEQ_CST);
    halt_if_panicked();
    /* Whatever the reason, the sender changed something that decides when this hart
     * next needs a timer interrupt. This is where a stopped tick comes back. */
    timer_update();
}
