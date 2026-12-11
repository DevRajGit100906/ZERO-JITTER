# Power-on to C. OpenSBI enters here in S-mode, paging off, with the hart id in
# a0 and the physical address of the device tree in a1.
#include "layout.h"
#include "riscv.h"

.section .head.text, "ax"
.globl _start
_start:
    .option push
    .option norvc
    j     _boot                         # RISC-V Linux Image header, so that U-Boot's
    .word 0                             # booti can load build/kernel.bin on a board
    .dword 0x200000                     # offset from the start of RAM
    .dword _kernel_end - _start
    .dword 0
    .word 2
    .word 0
    .dword 0
    .ascii "RISCV\0\0\0"
    .ascii "RSC\x05"
    .word 0
    .option pop

_boot:
    csrw  sie, zero
    csrw  satp, zero
    mv    s3, a0                        # not s0: that is the frame pointer
    mv    s1, a1
    la    s2, _start                    # auipc, so this is the *physical* address

    la    t0, _bss_start                # the image does not store BSS's zeroes
    la    t1, _bss_end
1:  sd    zero, 0(t0)
    addi  t0, t0, 8
    bltu  t0, t1, 1b

    la    sp, boot_stack_top
    mv    a0, s2
    call  early_map                     # returns satp for the boot page table
    la    t0, boot_satp
    sd    a0, 0(t0)

    li    t1, KERNEL_BASE               # distance from physical to virtual
    sub   t1, t1, s2
    la    t0, 2f
    add   t0, t0, t1
    sfence.vma
    csrw  satp, a0                      # the identity map keeps the next fetch valid
    sfence.vma
    jr    t0
.align 2
2:  la    t0, early_trap                # from here on, la yields high addresses
    csrw  stvec, t0
    csrw  sscratch, zero
    la    sp, boot_stack_top
    li    fp, 0
    mv    a0, s3
    mv    a1, s1
    mv    a2, s2
    call  kmain
3:  wfi
    j     3b

# Other harts, started with SBI hart_start: hart id in a0, struct cpu * in a1.
.globl _secondary
_secondary:
    csrw  sie, zero
    csrw  satp, zero
    mv    tp, a1
    la    s2, _start
    li    t1, KERNEL_BASE
    sub   t1, t1, s2
    la    t0, boot_satp
    ld    t2, 0(t0)
    la    t0, 4f
    add   t0, t0, t1
    sfence.vma
    csrw  satp, t2
    sfence.vma
    jr    t0
.align 2
4:  la    t0, early_trap
    csrw  stvec, t0
    csrw  sscratch, zero
    la    t0, kernel_satp               # the boot table has no stacks mapped, so
    ld    t0, 0(t0)                     # move to the real one before using sp
    csrw  satp, t0
    sfence.vma
    ld    sp, CPU_SCHEDSP(tp)
    li    fp, 0
    call  secondary_main
5:  wfi
    j     5b

.align 2
early_trap:                             # a trap before trap_init: report and stop
    csrr  a0, scause
    csrr  a1, sepc
    csrr  a2, stval
    la    sp, boot_stack_top
    call  early_trap_report
6:  wfi
    j     6b

.section .bss
.balign KSTACK_SLOT                     # same alignment rule as every other stack
    .skip KSTACK_SIZE
    .skip KSTACK_SIZE
.globl boot_stack_top
boot_stack_top:
.globl boot_satp
boot_satp: .skip 8
