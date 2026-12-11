# The one place every trap arrives, from user or supervisor mode.
#
# sscratch tells them apart: while user code runs it holds the address of the
# thread's trap frame, at the top of its kernel stack; while the kernel runs it
# holds zero.
#include "layout.h"
#include "riscv.h"

.macro SAVE_REGS                        # everything except x0, sp and tp
    sd   ra,   8(sp)
    sd   gp,  24(sp)
    .irp r, 5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    sd   x\r, 8*\r(sp)
    .endr
.endm
.macro LOAD_REGS
    ld   ra,   8(sp)
    ld   gp,  24(sp)
    .irp r, 5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ld   x\r, 8*\r(sp)
    .endr
.endm
.macro SAVE_CSRS
    csrr t0, sepc
    sd   t0, TF_SEPC(sp)
    csrr t0, sstatus
    sd   t0, TF_SSTATUS(sp)
    csrr t0, scause
    sd   t0, TF_SCAUSE(sp)
    csrr t0, stval
    sd   t0, TF_STVAL(sp)
    li   t0, SR_SUM                     # if we interrupted copyin, close the window
    csrc sstatus, t0                    # onto user memory until we return to it
.endm

.section .text
.align 2
.globl trap_entry
trap_entry:
    csrrw sp, sscratch, sp
    bnez  sp, from_user

    csrrw sp, sscratch, sp              # swap back: sp is the kernel sp, sscratch 0
    addi  sp, sp, -TF_SIZE
    csrw  sscratch, t0                  # one free register, without touching memory
    slli  t0, sp, 63 - KSTACK_SHIFT
    bgez  t0, overflow                  # bit clear: sp is in the guard region
    csrr  t0, sscratch
    csrw  sscratch, zero
    SAVE_REGS
    addi  t0, sp, TF_SIZE
    sd    t0, 16(sp)
    sd    tp, 32(sp)
    SAVE_CSRS
    mv    a0, sp
    call  trap_handler
    j     trap_exit

from_user:                              # sp is the trap frame, sscratch the user sp
    SAVE_REGS
    csrrw t0, sscratch, zero
    sd    t0, 16(sp)
    sd    tp, 32(sp)
    ld    tp, 0(sp)                     # this hart's struct cpu, parked by trap_exit
    SAVE_CSRS
    mv    a0, sp
    call  trap_handler

.globl trap_exit
trap_exit:                              # sp is the frame to resume; interrupts are off
    ld    t0, TF_SSTATUS(sp)
    ld    t1, TF_SEPC(sp)
    csrw  sstatus, t0
    csrw  sepc, t1
    andi  t0, t0, SR_SPP
    bnez  t0, 1f
    sd    tp, 0(sp)                     # the thread may have migrated since it trapped
    csrw  sscratch, sp
    ld    tp, 32(sp)
1:  LOAD_REGS
    ld    sp, 16(sp)
    sret

# The kernel ran off the end of its stack. There is nowhere safe to push, so move
# to this hart's emergency stack and report from there.
overflow:
    csrr  t0, sscratch
    csrw  sscratch, zero
    sd    sp, CPU_OVSP(tp)
    ld    sp, CPU_OVSTACK(tp)
    addi  sp, sp, -TF_SIZE
    SAVE_REGS
    ld    t0, CPU_OVSP(tp)
    addi  t0, t0, TF_SIZE
    sd    t0, 16(sp)
    sd    tp, 32(sp)
    SAVE_CSRS
    mv    a0, sp
    call  kstack_overflow

# First return to user mode of a new thread: a0 is its trap frame.
.globl enter_user
enter_user:
    mv    sp, a0
    j     trap_exit
