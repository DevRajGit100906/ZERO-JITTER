/* Where everything lives. Shared by C, assembly and linker.ld. */
#ifndef LAYOUT_H
#define LAYOUT_H

#define PGSIZE   4096
#define PGSHIFT  12
#define MEGAPAGE (1UL << 21)
#define GIGAPAGE (1UL << 30)

/* Sv39 is sign-extended from bit 38: low 256 GiB is the user's, high is ours. */
#define USER_TEXT   0x10000
#define USER_MMAP   0x1000000000
#define USER_TOP    0x3ffffff000

#define DIRECT_BASE 0xffffffc000000000  /* all of RAM and MMIO, at pa + DIRECT_BASE */
#define DIRECT_GIGS 64
#define KSTACK_BASE 0xffffffd000000000
#define PAGER_BASE  0xffffffe000000000  /* the page-replacement experiment's window */
#define KERNEL_BASE 0xffffffff80000000  /* the kernel image */

/* Each kernel stack fills the upper half of a naturally aligned slot; the lower
 * half is never mapped. So bit KSTACK_SHIFT of a valid stack pointer is 1, and
 * the trap entry can spot an overflow with one shift, before touching memory. */
#define KSTACK_SHIFT 14
#define KSTACK_SIZE  (1 << KSTACK_SHIFT)
#define KSTACK_SLOT  (2 << KSTACK_SHIFT)

#define NCPU  8
#define NPROC 128

/* Offsets used by assembly; _Static_asserts in trap.c keep them honest. */
#define TF_SIZE    288
#define TF_SEPC    256
#define TF_SSTATUS 264
#define TF_SCAUSE  272
#define TF_STVAL   280
#define CPU_OVSTACK 0
#define CPU_OVSP    8
#define CPU_SCHEDSP 16
#endif
