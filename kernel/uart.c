/* 16550 UART. Transmit is polled for good: it is the panic path, so it must work
 * when nothing else does. Receive is interrupt-driven through the PLIC. */
#include "kernel.h"

enum { RBR = 0, THR = 0, IER = 1, FCR = 2, LSR = 5 };
#define LSR_DR   0x01
#define LSR_THRE 0x20

static bool ready;

static volatile void *reg(int r) { return (u8 *)pa2va(machine.uart.base) + ((u64)r << machine.uart.shift); }
static u8 rd(int r)         { return machine.uart.width == 4 ? (u8)*(volatile u32 *)reg(r) : *(volatile u8 *)reg(r); }
static void wr(int r, u8 v) { if (machine.uart.width == 4) *(volatile u32 *)reg(r) = v; else *(volatile u8 *)reg(r) = v; }

void uart_init(void)
{
    if (!machine.uart.base) return;         /* stay on the SBI console */
    wr(IER, 0);
    wr(FCR, 0x07);                          /* enable and clear the FIFOs; firmware set the baud */
    ready = true;
}

void uart_putc(char c)
{
    if (!ready) { sbi_putchar(c); return; }
    if (c == '\n') uart_putc('\r');
    while (!(rd(LSR) & LSR_THRE)) ;
    wr(THR, (u8)c);
}

/* ---------- line-edited console input ---------- */
#define LINEBUF 256
static struct {
    struct spinlock lock;
    struct waitq wq;
    char buf[LINEBUF];
    u32 r, w, e;                            /* read, committed and edit positions */
} cons;

void uart_enable_rx(void)
{
    spin_init(&cons.lock, "console");
    wq_init(&cons.wq, "console.wq");
    if (!ready || !machine.uart.irq) return;
    wr(IER, 1);
    plic_enable(machine.uart.irq);
}

void uart_intr(void)
{
    while (rd(LSR) & LSR_DR) {
        char c = (char)rd(RBR);
        if (c == 0x14) { for (int i = 0; i < machine.ncpu; i++) trace_dump(i); continue; }  /* Ctrl-T */
        if (c == 0x10) { proc_list(); continue; }                                           /* Ctrl-P */
        spin_lock(&cons.lock);
        if (c == '\r') c = '\n';
        if (c == 0x7f || c == '\b') {
            if (cons.e != cons.w) { cons.e--; kputs_n("\b \b", 3); }
        } else if (c && cons.e - cons.r < LINEBUF) {
            cons.buf[cons.e++ % LINEBUF] = c;
            if (c != 0x04) kputs_n(&c, 1);
            if (c == '\n' || c == 0x04 || cons.e - cons.r == LINEBUF) {
                cons.w = cons.e;
                wq_wake(&cons.wq, WAKE_ALL);
            }
        }
        spin_unlock(&cons.lock);
    }
}

int console_read(u64 ubuf, u64 n)
{
    char line[LINEBUF]; u64 got = 0;
    spin_lock(&cons.lock);
    while (cons.r == cons.w) {
        if (myproc()->killed) { spin_unlock(&cons.lock); return -1; }
        wq_sleep(&cons.wq, &cons.lock);
    }
    while (got < n && got < LINEBUF && cons.r != cons.w) {
        char c = cons.buf[cons.r++ % LINEBUF];
        if (c == 0x04) break;                                                               /* Ctrl-D */
        line[got++] = c;
        if (c == '\n') break;
    }
    spin_unlock(&cons.lock);                /* copyout may fault, so not under the lock */
    return copyout(ubuf, line, got) ? -ZJ_EFAULT : (int)got;
}
