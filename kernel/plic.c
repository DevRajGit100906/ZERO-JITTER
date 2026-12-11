/* Platform-level interrupt controller. Every hart has its own S-mode context with
 * its own enable bits; by default only hart 0's context ever has any set, which is
 * the whole of "irqaffinity". irqaff=all undoes that, for comparison runs. */
#include "kernel.h"

#define PRIORITY(irq)    (4UL * (irq))
#define ENABLE(ctx, irq) (0x2000UL + 0x80UL * (ctx) + 4UL * ((irq) / 32))
#define THRESHOLD(ctx)   (0x200000UL + 0x1000UL * (ctx))
#define CLAIM(ctx)       (THRESHOLD(ctx) + 4)

#define MAXIRQ 1024

static bool irq_everywhere;
static struct spinlock plic_lock;
static u32 wanted[MAXIRQ / 32];             /* the enable bits every listening context gets */

static volatile u32 *reg(u64 off) { return (volatile u32 *)((u8 *)pa2va(machine.plic.base) + off); }

static void program(int cpu)                /* holds plic_lock */
{
    int ctx = machine.plic.ctx[cpu];
    if (ctx < 0) return;
    for (u32 i = 0; i <= machine.plic.ndev && i < MAXIRQ; i += 32)
        *reg(ENABLE(ctx, i)) = cpu == 0 || irq_everywhere ? wanted[i / 32] : 0;
    *reg(THRESHOLD(ctx)) = 0;
}

void plic_init(void)
{
    char v[16];
    spin_init(&plic_lock, "plic");
    irq_everywhere = bootarg("irqaff", v, sizeof v) && !strcmp(v, "all");
    for (u32 i = 1; i <= machine.plic.ndev; i++) *reg(PRIORITY(i)) = 0;
    plic_init_hart();
}

/* OpenSBI masks a hart's S-mode context whenever it starts that hart. So each hart has
 * to program its own after it is up; anything set on its behalf earlier is lost. */
void plic_init_hart(void)
{
    spin_lock(&plic_lock);
    program(mycpu()->id);
    spin_unlock(&plic_lock);
}

void plic_enable(u32 irq)
{
    ASSERT(irq < MAXIRQ);
    spin_lock(&plic_lock);
    wanted[irq / 32] |= 1u << (irq % 32);
    *reg(PRIORITY(irq)) = 1;
    for (int c = 0; c < machine.ncpu; c++) if (cpus[c].online || c == mycpu()->id) program(c);
    spin_unlock(&plic_lock);
}

void plic_intr(void)
{
    int ctx = machine.plic.ctx[mycpu()->id];
    for (u32 irq; (irq = *reg(CLAIM(ctx))) != 0;) {     /* claim: which device? */
        if (irq == machine.uart.irq) uart_intr();
        else if (irq == virtio_blk_irq()) virtio_blk_intr();
        else kprintf("plic: unexpected irq %u\n", irq);
        *reg(CLAIM(ctx)) = irq;                         /* complete: it may fire again */
    }
}
