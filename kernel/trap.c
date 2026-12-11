/* What happens after trap.S has saved the registers. */
#include "kernel.h"

_Static_assert(sizeof(struct trapframe) == TF_SIZE, "TF_SIZE");
_Static_assert(offsetof(struct trapframe, sepc) == TF_SEPC, "TF_SEPC");
_Static_assert(offsetof(struct trapframe, sstatus) == TF_SSTATUS, "TF_SSTATUS");
_Static_assert(offsetof(struct trapframe, scause) == TF_SCAUSE, "TF_SCAUSE");
_Static_assert(offsetof(struct trapframe, stval) == TF_STVAL, "TF_STVAL");
_Static_assert(offsetof(struct cpu, ovstack) == CPU_OVSTACK, "CPU_OVSTACK");
_Static_assert(offsetof(struct cpu, ovsp) == CPU_OVSP, "CPU_OVSP");
_Static_assert(offsetof(struct cpu, schedsp) == CPU_SCHEDSP, "CPU_SCHEDSP");

extern char __ucopy_begin[], __ucopy_end[], __ucopy_fail[];     /* ucopy.S */

static const char *const cause_name[16] = {
    "instruction misaligned", "instruction access fault", "illegal instruction", "breakpoint",
    "load misaligned", "load access fault", "store misaligned", "store access fault",
    "ecall from user", "ecall from supervisor", "?", "ecall from machine",
    "instruction page fault", "load page fault", "?", "store page fault",
};
static const char *cause_str(u64 c) { return c < 16 ? cause_name[c] : "?"; }

void trap_init(void)
{
    csr_write(sscratch, 0);
    csr_write(stvec, (u64)trap_entry);          /* direct mode: one entry for everything */
    csr_write(sie, (1 << IRQ_S_SOFT) | (1 << IRQ_S_TIMER) | (1 << IRQ_S_EXT));
    csr_write(scounteren, 7);                   /* user mode may read cycle, time, instret */
}

void early_trap_report(u64 scause, u64 sepc, u64 stval)
{
    kprintf("\ntrap before trap_init: scause %lx (%s) sepc %lx stval %lx\n", scause, cause_str(scause), sepc, stval);
    sbi_shutdown(true);
}

void kstack_overflow(struct trapframe *tf)
{
    struct proc *p = mycpu()->proc;
    kprintf("\nkernel stack overflow: sp %016lx, fault address %016lx, thread %d \"%s\"\n",
            tf->x[2], tf->stval, p ? p->pid : 0, p ? p->name : "scheduler");
    panic("kernel stack overflow at %016lx", tf->sepc);
}

static void interrupt(u64 code)
{
    struct cpu *c = mycpu();
    switch (code) {
    case IRQ_S_SOFT:  c->st.ipi++; ipi_intr(); break;
    case IRQ_S_TIMER: c->st.timer++; timer_intr(); break;
    case IRQ_S_EXT:   c->st.external++; plic_intr(); break;
    default: panic("unexpected interrupt %lu", code);
    }
}

static void kernel_exception(struct trapframe *tf)
{
    struct cpu *c = mycpu();
    u64 cause = tf->scause;
    bool pf = cause == EXC_INSN_PF || cause == EXC_LOAD_PF || cause == EXC_STORE_PF;

    if (c->probe.armed) {                       /* a self-test faulted on purpose */
        c->probe.hit = true; c->probe.cause = cause; c->probe.stval = tf->stval;
        if (cause == EXC_INSN_PF || cause == 1) tf->sepc = tf->x[1];        /* a wild call: return */
        else tf->sepc += (*(u16 *)tf->sepc & 3) == 3 ? 4 : 2;               /* skip the instruction */
        return;
    }
    if (pf && pager_fault(tf->stval, cause) == 0) return;
    if (pf && tf->sepc >= (u64)__ucopy_begin && tf->sepc < (u64)__ucopy_end) {
        struct proc *p = c->proc;
        if (p && p->mm && vm_fault(p->mm, tf->stval, cause) == 0) return;
        tf->sepc = (u64)__ucopy_fail;           /* bad user pointer: the copy returns -1 */
        return;
    }
    kprintf("\nkernel trap: %s, sepc %016lx stval %016lx ra %016lx sp %016lx\n", cause_str(cause), tf->sepc, tf->stval, tf->x[1], tf->x[2]);
    backtrace(tf->x[8]);
    panic("unexpected %s in the kernel", cause_str(cause));
}

static void user_exception(struct proc *p, struct trapframe *tf)
{
    struct cpu *c = mycpu();
    u64 cause = tf->scause;
    if (cause == EXC_ECALL_U) {
        c->st.ecalls++;
        tf->sepc += 4;                          /* or the ecall would repeat forever */
        intr_on();
        syscall(tf);
        intr_off();
        return;
    }
    if (cause == EXC_INSN_PF || cause == EXC_LOAD_PF || cause == EXC_STORE_PF) {
        c->st.faults++;
        if (vm_fault(p->mm, tf->stval, cause) == 0) return;
    } else {
        c->st.other++;
    }
    kprintf("[%d %s] killed: %s at pc %lx, address %lx\n", p->pid, p->name, cause_str(cause), tf->sepc, tf->stval);
    p->kill_cause = (int)cause;
    p->killed = true;
}

/* Last stop before user mode: die if killed, switch if somebody else should run. */
static void user_return(struct proc *p)
{
    while (p->killed || mycpu()->need_resched) {
        if (p->killed) proc_exit(ZJ_STATUS_KILLED | p->kill_cause);
        yield();
    }
    u64 now = rdtime();
    p->stime += now - p->last;
    p->last = now;
}

void trap_handler(struct trapframe *tf)
{
    u64 start = rdcycle();
    struct cpu *c = mycpu();
    struct proc *p = c->proc;
    bool user = !(tf->sstatus & SR_SPP);
    u64 scause = tf->scause;

    c->st.traps++;
    if (user) {
        u64 now = rdtime();
        p->utime += now - p->last;              /* account at the boundary: there may be no tick */
        p->last = now;
    }
    u64 off0 = p ? p->offcpu : 0;

    if (scause & SCAUSE_INTR) interrupt(scause & ~SCAUSE_INTR);
    else if (user) user_exception(p, tf);
    else kernel_exception(tf);

    /* Time spent switched out inside a blocking system call is not handler time. */
    u64 away = p ? p->offcpu - off0 : 0;
    trace_record(start, tf->sepc, rdcycle() - start - away, scause, p ? p->pid : 0);

    if (user) user_return(p);
    else if ((scause & SCAUSE_INTR) && p && p->state == RUNNING) {
        c = mycpu();
        if (c->need_resched && c->noff == 0) yield();
    }
}

/* Run fn and return the exception it raises, or ~0 if it raises none. */
u64 trap_probe(void (*fn)(void), u64 *stval)
{
    push_off();
    struct cpu *c = mycpu();
    c->probe.hit = false;
    c->probe.armed = true;
    fn();
    c->probe.armed = false;
    u64 cause = c->probe.hit ? c->probe.cause : ~0UL;
    if (stval) *stval = c->probe.stval;
    pop_off();
    return cause;
}
