/* Calls into the machine-mode firmware: extension id in a7, function id in a6. */
#include "kernel.h"

struct sbiret sbi_call(u64 ext, u64 fid, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5)
{
    register u64 r0 __asm__("a0") = a0;
    register u64 r1 __asm__("a1") = a1;
    register u64 r2 __asm__("a2") = a2;
    register u64 r3 __asm__("a3") = a3;
    register u64 r4 __asm__("a4") = a4;
    register u64 r5 __asm__("a5") = a5;
    register u64 r6 __asm__("a6") = fid;
    register u64 r7 __asm__("a7") = ext;
    __asm__ volatile("ecall" : "+r"(r0), "+r"(r1) : "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r6), "r"(r7) : "memory");
    return (struct sbiret){ (long)r0, (long)r1 };
}

bool sbi_probe(u64 ext) { return sbi_call(SBI_EXT_BASE, 3, ext, 0, 0, 0, 0, 0).value != 0; }

void sbi_putchar(char c)
{
    static int have;                                        /* 0 unknown, 1 DBCN, 2 legacy */
    if (!have) have = sbi_probe(SBI_EXT_DBCN) ? 1 : 2;
    if (have == 1) sbi_call(SBI_EXT_DBCN, 2, (u8)c, 0, 0, 0, 0, 0);
    else sbi_call(1, 0, (u8)c, 0, 0, 0, 0, 0);
}

void sbi_set_timer(u64 when) { sbi_call(SBI_EXT_TIME, 0, when, 0, 0, 0, 0, 0); }
void sbi_send_ipi(u32 hartid) { sbi_call(SBI_EXT_IPI, 0, 1, hartid, 0, 0, 0, 0); }
void sbi_remote_sfence(u64 hartmask, u64 va, u64 size)
{
    struct sbiret r = sbi_call(SBI_EXT_RFNC, 1, hartmask, 0, va, size, 0, 0);
    if (r.error) panic("sbi remote sfence: error %ld", r.error);
}
long sbi_hart_start(u32 hartid, u64 pa, u64 opaque) { return sbi_call(SBI_EXT_HSM, 0, hartid, pa, opaque, 0, 0, 0).error; }

void sbi_shutdown(bool failure)
{
    sbi_call(SBI_EXT_SRST, 0, 0, failure, 0, 0, 0, 0);
    for (;;) wfi();
}
