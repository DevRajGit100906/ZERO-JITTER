/* RISC-V supervisor-level CSRs, page-table bits and barriers. */
#ifndef RISCV_H
#define RISCV_H

#ifdef __ASSEMBLER__
#define UL(x) x
#else
#define UL(x) x##UL
#endif

#define SR_SIE   (UL(1) << 1)
#define SR_SPIE  (UL(1) << 5)
#define SR_SPP   (UL(1) << 8)
#define SR_FS         (UL(3) << 13)
#define SR_FS_INITIAL (UL(1) << 13)
#define SR_FS_CLEAN   (UL(2) << 13)
#define SR_FS_DIRTY   (UL(3) << 13)
#define SR_SUM   (UL(1) << 18)

#define IRQ_S_SOFT  1
#define IRQ_S_TIMER 5
#define IRQ_S_EXT   9

#define EXC_INSN_ILLEGAL 2
#define EXC_BREAKPOINT   3
#define EXC_LOAD_ACCESS  5
#define EXC_STORE_ACCESS 7
#define EXC_ECALL_U      8
#define EXC_INSN_PF      12
#define EXC_LOAD_PF      13
#define EXC_STORE_PF     15
#define SCAUSE_INTR (UL(1) << 63)

#define PTE_V (UL(1) << 0)
#define PTE_R (UL(1) << 1)
#define PTE_W (UL(1) << 2)
#define PTE_X (UL(1) << 3)
#define PTE_U (UL(1) << 4)
#define PTE_G (UL(1) << 5)
#define PTE_A (UL(1) << 6)
#define PTE_D (UL(1) << 7)
#define PTE_COW    (UL(1) << 8)   /* RSW bit 0: the hardware ignores it, fork uses it */
#define PTE_SHARED (UL(1) << 9)   /* RSW bit 1: never turn this page copy-on-write */
#define PTE_LEAF(p) ((p) & (PTE_R | PTE_W | PTE_X))
#define PTE_PA(p)   ((((p) >> 10) & ((UL(1) << 44) - 1)) << 12)
#define PA_PTE(pa)  (((pa) >> 12) << 10)
#define SATP_SV39   (UL(8) << 60)

#ifndef __ASSEMBLER__
#define csr_read(csr) ({ unsigned long __v; \
    __asm__ volatile("csrr %0, " #csr : "=r"(__v) :: "memory"); __v; })
#define csr_write(csr, v) ({ unsigned long __v = (unsigned long)(v); \
    __asm__ volatile("csrw " #csr ", %0" :: "r"(__v) : "memory"); })
#define csr_set(csr, v) ({ unsigned long __v = (unsigned long)(v); \
    __asm__ volatile("csrs " #csr ", %0" :: "r"(__v) : "memory"); })
#define csr_clear(csr, v) ({ unsigned long __v = (unsigned long)(v); \
    __asm__ volatile("csrc " #csr ", %0" :: "r"(__v) : "memory"); })

static inline unsigned long rdtime(void)  { unsigned long v; __asm__ volatile("rdtime %0" : "=r"(v)); return v; }
static inline unsigned long rdcycle(void) { unsigned long v; __asm__ volatile("rdcycle %0" : "=r"(v)); return v; }

static inline void wfi(void)      { __asm__ volatile("wfi"); }
static inline void mb(void)       { __asm__ volatile("fence rw, rw" ::: "memory"); }
static inline void wmb(void)      { __asm__ volatile("fence w, w" ::: "memory"); }
static inline void rmb(void)      { __asm__ volatile("fence r, r" ::: "memory"); }
static inline void iomb(void)     { __asm__ volatile("fence iorw, iorw" ::: "memory"); }
static inline void fence_i(void)  { __asm__ volatile("fence.i" ::: "memory"); }
static inline void cpu_relax(void){ __asm__ volatile("nop" ::: "memory"); }

/* The sfence.vma rule (see docs/DESIGN.md):
 *   one PTE changed      -> sfence_va on that address
 *   satp changed         -> sfence_user: everything except global kernel entries
 *   kernel table changed -> sfence_all */
static inline void sfence_va(unsigned long va) { __asm__ volatile("sfence.vma %0, zero" :: "r"(va) : "memory"); }
static inline void sfence_user(void) { __asm__ volatile("sfence.vma zero, %0" :: "r"(0UL) : "memory"); }
static inline void sfence_all(void)  { __asm__ volatile("sfence.vma zero, zero" ::: "memory"); }

static inline int  intr_get(void) { return (csr_read(sstatus) & SR_SIE) != 0; }
static inline void intr_on(void)  { csr_set(sstatus, SR_SIE); }
static inline void intr_off(void) { csr_clear(sstatus, SR_SIE); }
#endif
#endif
